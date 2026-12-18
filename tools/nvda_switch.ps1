# Moves NVDA off Kokoro TTS for a release and back again, without changing NVDA's saved settings.
#
#     powershell -ExecutionPolicy Bypass -File tools\nvda_switch.ps1 -To temp      NVDA on Windows OneCore
#     powershell -ExecutionPolicy Bypass -File tools\nvda_switch.ps1 -To normal    NVDA on its saved settings again
#
# Why: a running NVDA keeps KokoroSapi.dll loaded until NVDA itself exits, whatever synthesizer it is switched
# to, so the installer test and an install over the product need NVDA restarted on another synthesizer first.
# Asking the user to do that failed twice (the switch was not saved, and NVDA's own restart did not bring it
# back), so the releasing session does it, and checks every step:
#   -To temp    asks the running NVDA to quit (nvda -q: it saves and exits by itself), copies the saved
#               nvda.ini into a temporary folder with its "synth =" line set to -Synth, and starts NVDA with
#               -c <that folder>. The saved settings are only read. Add-ons live in the settings folder, so
#               the temporary NVDA runs without them.
#   -To normal  asks the running NVDA to quit and starts NVDA normally: it loads its saved settings.
# NVDA is started through the shell (explorer.exe), not from this process's token: the script usually runs
# elevated, and NVDA should not.
# Ask the user before -To temp: their screen reader changes its voice until -To normal.
#
# It prints the new NVDA's "Config dir", "Loaded synthDriver" and "NVDA initialized" log lines and who holds
# KokoroSapi.dll (run it elevated: without elevation tasklist does not see into NVDA), then one RESULT line.
# Exit code: 0 done; 1 the running NVDA did not quit (nothing else was done); 2 NVDA was started normally
# because the temporary start was not possible; 3 no NVDA is running at the end.
param(
    [Parameter(Mandatory = $true)][ValidateSet('temp', 'normal')][string]$To,
    [string]$Synth = 'oneCore',
    [string]$ConfigDir = (Join-Path $env:TEMP 'kokoro-nvda-temp-config')
)
$nvda = Join-Path $env:ProgramFiles 'NVDA\nvda.exe'
$saved = Join-Path $env:APPDATA 'nvda\nvda.ini'
if (-not (Test-Path $nvda)) { Write-Output "RESULT: $nvda not found; nothing was done"; exit 3 }

function Running { @(Get-Process | Where-Object { $_.ProcessName -like 'nvda*' -and $_.ProcessName -ne 'nvda_slave' }) }
function WaitFor([scriptblock]$test, [int]$seconds) {
    $deadline = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $deadline) { if (& $test) { return $true }; Start-Sleep -Milliseconds 250 }
    return [bool](& $test)
}
function StartNormal {
    explorer.exe $nvda
    if (-not (WaitFor { (Get-Process nvda -ErrorAction SilentlyContinue) } 30)) {   # the shell did not start it: directly
        Start-Process -FilePath $nvda
        [void](WaitFor { (Get-Process nvda -ErrorAction SilentlyContinue) } 30)
    }
}
function Report {
    Start-Sleep -Seconds 7   # NVDA needs a few seconds to load its synthesizer and write these log lines
    $p = Get-Process nvda -ErrorAction SilentlyContinue
    $script:up = [bool]$p
    if (-not $p) { return }
    Write-Output ("NVDA pid {0}, started {1:HH:mm:ss}" -f $p.Id, $p.StartTime)
    Select-String -Path (Join-Path $env:TEMP 'nvda.log') -Pattern 'Config dir|Loaded synthDriver|NVDA initialized|ERROR|CRITICAL' |
        ForEach-Object { '  log {0}: {1}' -f $_.LineNumber, $(if ($_.Line.Length -gt 160) { $_.Line.Substring(0, 160) } else { $_.Line }) }
    $holders = (tasklist /m KokoroSapi.dll 2>&1 | Out-String).Trim()
    Write-Output "KokoroSapi.dll held by: $(if ($holders -match 'No tasks') { 'nobody' } else { "`n" + $holders })"
}
function Finish([string]$what, [int]$code) {
    Report
    if (-not $script:up) { Write-Output 'RESULT: NO NVDA IS RUNNING'; exit 3 }
    Write-Output ("RESULT: {0}, {1:N1} s after the start of this script" -f $what, ((Get-Date) - $t0).TotalSeconds)
    exit $code
}

$t0 = Get-Date
$old = Running
Write-Output "running before: $(if ($old) { ($old | ForEach-Object { "$($_.ProcessName) $($_.Id)" }) -join ', ' } else { 'no NVDA' })"
if ($old) {
    Start-Process -FilePath $nvda -ArgumentList '-q' -Wait   # asks the running copy to quit and waits for it
    if (-not (WaitFor { (Running).Count -eq 0 } 15)) {
        Write-Output "RESULT: the running NVDA did not quit ($(((Running) | ForEach-Object Id) -join ', ')); nothing else was done"
        exit 1
    }
    Write-Output ("the old NVDA has gone after {0:N1} s" -f ((Get-Date) - $t0).TotalSeconds)
}

if ($To -eq 'normal') {
    StartNormal
    Finish 'NVDA restarted on its saved settings' 0
}

# -To temp: after the old copy's exit, so the copy holds what NVDA saved last
$text = if (Test-Path $saved) { [IO.File]::ReadAllText($saved) } else { '' }
$pattern = '(?m)^(\s*)synth = \S+(\s*)$'
if (([regex]::Matches($text, $pattern)).Count -ne 1) {
    Write-Output "$saved has no single `"synth =`" line: starting NVDA normally instead"
    StartNormal
    Finish 'NVDA started NORMALLY (not on the temporary settings)' 2
}
New-Item -ItemType Directory -Force $ConfigDir | Out-Null
$patched = [regex]::Replace($text, $pattern, ('${1}synth = ' + $Synth + '${2}'))
[IO.File]::WriteAllText((Join-Path $ConfigDir 'nvda.ini'), $patched, (New-Object Text.UTF8Encoding($false)))
$link = "$ConfigDir.lnk"   # a shortcut carries the arguments; explorer.exe alone cannot pass any
$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($link)
$shortcut.TargetPath = $nvda
$shortcut.Arguments = "-c `"$ConfigDir`""
$shortcut.WorkingDirectory = Split-Path -Parent $nvda
$shortcut.Save()
explorer.exe $link
if (-not (WaitFor { (Get-Process nvda -ErrorAction SilentlyContinue) } 30)) {
    Write-Output 'no NVDA came up on the temporary settings within 30 s: starting it normally'
    StartNormal
    Finish 'NVDA started NORMALLY (not on the temporary settings)' 2
}
Finish "NVDA restarted on the temporary settings ($Synth, $ConfigDir)" 0
