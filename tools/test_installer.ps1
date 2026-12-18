#Requires -RunAsAdministrator
# Silent install -> files, registry, ACL checks -> speech from 64-bit and 32-bit PowerShell -> the same setup again
# (a repair) while a host from the install folder runs -> silent uninstall -> cleanup checks.
# Run from an elevated 64-bit PowerShell after `python build.py stage` and `python build.py installer`:
#     powershell -ExecutionPolicy Bypass -File tools\test_installer.ps1 [-Setup <path to KokoroTTS-Setup-x.y.z.exe>] [-Force]
# A dev registration (python build.py register-dev) is removed for the test and put back at the end. Programs are
# never closed: a file in use (by NVDA, say) stays where it is, and the checks below fail on it. An installed
# Kokoro TTS stops the test (exit code 3): it would be installed over and then uninstalled, unless -Force is given.
param([string]$Setup = "", [switch]$Force)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$version = (Get-Content "$root\VERSION" -Raw).Trim()
if (-not $Setup) { $Setup = "$root\dist\KokoroTTS-Setup-$version.exe" }
if (-not (Test-Path $Setup)) { throw "installer not found: $Setup" }
if (-not [Environment]::Is64BitProcess) { throw "run this from 64-bit PowerShell" }
$uninstKey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{82E4320C-B4C3-4CB9-A5AC-0279F69BB498}_is1'
if ((Test-Path $uninstKey) -and -not $Force) { Write-Host "Kokoro TTS is installed; uninstall it first or pass -Force"; exit 3 }
$fail = 0
function Check($ok, $what) { if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what"; $script:fail++ } }
function Reg([string]$path, [string]$name) { try { (Get-ItemProperty -LiteralPath $path -Name $name -ErrorAction Stop).$name } catch { $null } }
function Snapshot([string]$path) {   # a registry tree as text: key names, value names, kinds and data
    if (-not (Test-Path -LiteralPath $path)) { return "(absent)" }
    $keys = @(Get-Item -LiteralPath $path) + @(Get-ChildItem -LiteralPath $path -Recurse)
    ($keys | ForEach-Object { $k = $_; $k.Name; $k.GetValueNames() | ForEach-Object { "  $_ = $($k.GetValueKind($_)): $($k.GetValue($_, $null, 'DoNotExpandEnvironmentNames') -join ',')" } }) -join "`n"
}
function OurHosts { @(Get-Process KokoroSapiHost -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$app\*" }) }
function PendingForApp {   # entries under the install folder that Windows renames or deletes at the next restart
    @(Reg 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager' 'PendingFileRenameOperations' | Where-Object { $_ -and $_.IndexOf($app, [StringComparison]::OrdinalIgnoreCase) -ge 0 })
}
function CheckStage {   # the stage, file by file, and nothing else
    if (-not (Test-Path $stage)) { Write-Host "  (no ${stage}: the file-by-file comparison is skipped)"; return }
    $staged = @(Get-ChildItem $stage -Recurse -File | Where-Object { $_.Name -notlike '*.old' })
    $differ = @($staged | Where-Object {
        $rel = $_.FullName.Substring($stage.Length + 1)
        $dest = Join-Path $app $rel
        -not (Test-Path -LiteralPath $dest) -or (Get-Item -LiteralPath $dest).Length -ne $_.Length
    } | ForEach-Object { $_.FullName.Substring($stage.Length + 1) })
    Check ($differ.Count -eq 0) "all $($staged.Count) staged files installed, same sizes$(if ($differ) { ': not so for ' + ($differ -join ', ') })"
    $extra = @(Get-ChildItem $app -Recurse -File | Where-Object { $_.Name -notlike 'unins*' -and -not (Test-Path -LiteralPath (Join-Path $stage $_.FullName.Substring($app.Length + 1))) } | ForEach-Object { $_.FullName.Substring($app.Length + 1) })
    Check ($extra.Count -eq 0) "nothing installed that the stage lacks$(if ($extra) { ': ' + ($extra -join ', ') })"
    # the source zip is a package of its own beside the setup
    Check (-not (Test-Path "$app\source")) "no source folder in the install folder"
}
function Install([string]$log) {
    # /NOCLOSEAPPLICATIONS: Setup must never close a program holding one of its files (NVDA holding KokoroSapi.dll)
    $p = Start-Process -FilePath $Setup -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/NOCLOSEAPPLICATIONS', "/LOG=`"$log`"" -Wait -PassThru
    $p.ExitCode
}
function Uninstall([string]$log) {
    $unins = Get-ChildItem "$app\unins*.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $unins) { return "no uninstaller in $app" }
    # the uninstaller never closes programs: a file in use is left behind (KokoroSapi.dll: deleted at the next restart)
    $p = Start-Process -FilePath $unins.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$log`"" -Wait -PassThru
    # the exit code comes from the uninstaller's copy in TEMP, which then deletes unins000.exe and the empty folder
    $deadline = (Get-Date).AddSeconds(60)
    while ((Test-Path $unins.FullName) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
    Start-Sleep -Seconds 2
    $p.ExitCode
}

$token64 = 'HKLM:\SOFTWARE\Microsoft\Speech\Voices\Tokens\KokoroTTS'
$token32 = 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Speech\Voices\Tokens\KokoroTTS'
$clsid = '{CBC5DA50-4E49-489D-B376-E9887EDE667A}'
$com64 = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid"
$com32 = "Registry::HKEY_CLASSES_ROOT\WOW6432Node\CLSID\$clsid"
$app = Join-Path $env:ProgramFiles 'Kokoro TTS'          # the default; the Apps & Features entry says where it went
$startMenu = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Kokoro TTS'
$stage = "$root\dist\stage"
$userKey = 'HKCU:\Software\Kokoro TTS'
$ps32 = "$env:WINDIR\SysWOW64\WindowsPowerShell\v1.0\powershell.exe"
$ps64 = "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe"
$logs = "$env:TEMP\kokoro-install.log", "$env:TEMP\kokoro-uninstall.log", "$env:TEMP\kokoro-repair.log"
$speak = { param($wav) Add-Type -AssemblyName System.Speech; $s = New-Object System.Speech.Synthesis.SpeechSynthesizer; $names = $s.GetInstalledVoices() | % { $_.VoiceInfo.Name }; if ($names -notcontains 'Kokoro TTS') { Write-Output 'MISSING'; exit 0 }; $s.SelectVoice('Kokoro TTS'); $s.SetOutputToWaveFile($wav); $s.Speak('The installer test is speaking through Kokoro TTS.'); $s.Dispose(); Write-Output 'SPOKE' }
$speakSrc = $speak.ToString()
$devRemoved = $false
$markerKey = 'Software\Kokoro TTS\InstallerTest'
$userKeyCreated = -not (Test-Path $userKey)

try {
    # a dev registration would shadow the installer's token: remove it first. Its host (NVDA's, say) is asked to exit,
    # or it would answer the installed engine on the same pipe; NVDA's engine starts it again when it next speaks.
    $devInstall = Reg $token64 'InstallDir'
    if ((Test-Path $token64) -and ($devInstall -like "*dist\stage*")) {
        $stopper = Join-Path $devInstall 'bin\KokoroSapiHost.exe'
        if (Test-Path $stopper) { & $stopper --shutdown-all }
        Write-Host "removing the dev registration"; & python "$root\build.py" unregister-dev | Out-Null
        if ($LASTEXITCODE) { throw "python build.py unregister-dev failed ($LASTEXITCODE)" }
        $devRemoved = $true
    }
    # the user's own settings (and a marker beside them) must come through install and uninstall untouched
    $marker = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($markerKey)
    $marker.SetValue('Marker', [guid]::NewGuid().ToString()); $marker.Close()
    $userBefore = Snapshot $userKey

    Write-Host "1. silent install"
    $code = Install $logs[0]
    Check ($code -eq 0) "setup exit code 0 (got $code)"
    $location = Reg $uninstKey 'InstallLocation'
    if ($location) { $app = $location.TrimEnd('\') }
    foreach ($f in 'bin\x64\KokoroSapi.dll','bin\x86\KokoroSapi.dll','bin\KokoroSapiHost.exe','bin\KokoroVoiceSettings.exe','bin\onnxruntime.dll','bin\msvcp140.dll','bin\vcruntime140_1.dll','model\voices.json','LICENSES\GPL-3.0.txt','bias\common.json') { Check (Test-Path "$app\$f") "installed $f" }
    CheckStage
    Check (@(Get-ChildItem $app -Recurse -File -Filter '*.old' -ErrorAction SilentlyContinue).Count -eq 0) "no retired *.old file installed"
    Check ((Reg $token64 'CLSID') -eq $clsid) "64-bit token"
    Check ((Reg $token32 'CLSID') -eq $clsid) "32-bit token"
    Check ((Reg $token64 'InstallDir') -eq $app -and (Reg $token32 'InstallDir') -eq $app) "token InstallDir is $app (both views)"
    Check ((Reg $token64 'DefaultVoice') -eq 'af_heart' -and (Reg $token32 'DefaultVoice') -eq 'af_heart') "token DefaultVoice is af_heart (both views)"
    Check ($null -eq (Reg $token64 'VoicesDir') -and $null -eq (Reg $token32 'VoicesDir')) "no VoicesDir value in the token"
    Check ((Reg "$token64\UI\EngineProperties" 'CLSID') -eq $clsid) "Settings button key (64)"
    Check ((Reg "$token32\UI\EngineProperties" 'CLSID') -eq $clsid) "Settings button key (32)"
    Check ((Reg "$token64\Attributes" 'Language') -eq '409;809;C0A;40C;410;416;439') "Language attribute"
    Check ((Reg "$com64\InprocServer32" '(default)') -eq "$app\bin\x64\KokoroSapi.dll") "COM class (64) is bin\x64\KokoroSapi.dll"
    Check ((Reg "$com32\InprocServer32" '(default)') -eq "$app\bin\x86\KokoroSapi.dll") "COM class (32) is bin\x86\KokoroSapi.dll"
    Check ((Reg "$token64\Attributes" 'Vendor') -eq 'Kokoro (hexgrad)') "Vendor attribute"
    Check (-not (Test-Path (Join-Path $env:ProgramData 'Kokoro TTS'))) "nothing in ProgramData"
    Check ((Reg $uninstKey 'DisplayName') -eq 'Kokoro TTS' -and (Reg $uninstKey 'DisplayVersion') -eq $version) "Apps & Features entry: Kokoro TTS $version"
    Check ((Test-Path "$startMenu\Kokoro TTS Voice Settings.lnk") -and (Test-Path "$startMenu\Uninstall Kokoro TTS.lnk")) "Start menu shortcuts"

    Write-Host "2. speak from 64-bit and 32-bit hosts"
    $w64 = "$env:TEMP\kokoro-install-64.wav"; $w32 = "$env:TEMP\kokoro-install-32.wav"
    Remove-Item $w64, $w32 -ErrorAction SilentlyContinue
    $r64 = & $ps64 -NoProfile -Command "& { $speakSrc } '$w64'"
    $r32 = & $ps32 -NoProfile -Command "& { $speakSrc } '$w32'"
    Check (($r64 -join '') -match 'SPOKE' -and (Test-Path $w64) -and (Get-Item $w64).Length -gt 100000) "64-bit host spoke ($r64)"
    Check (($r32 -join '') -match 'SPOKE' -and (Test-Path $w32) -and (Get-Item $w32).Length -gt 100000) "32-bit host spoke ($r32)"
    $running = @(Get-Process KokoroSapiHost -ErrorAction SilentlyContinue | ForEach-Object { $_.Path })
    Check ((OurHosts).Count -gt 0) "a host process from $app\bin is running (running: $(if ($running) { $running -join ', ' } else { 'none' }))"

    Write-Host "3. repair: the same setup again while that host runs"
    $pendingBefore = PendingForApp
    $code = Install $logs[2]
    Check ($code -eq 0) "setup exit code 0 (got $code)"
    CheckStage
    Check ((OurHosts).Count -eq 0) "Setup stopped the host before replacing its files"
    $pendingNew = @(PendingForApp | Where-Object { $pendingBefore -notcontains $_ })
    Check ($pendingNew.Count -eq 0) "nothing left to replace at the next restart$(if ($pendingNew) { ': ' + ($pendingNew -join ', ') })"
    Remove-Item $w64 -ErrorAction SilentlyContinue   # speech again, which also leaves a host for the uninstall to stop
    $r64 = & $ps64 -NoProfile -Command "& { $speakSrc } '$w64'"
    Check (($r64 -join '') -match 'SPOKE' -and (Test-Path $w64) -and (Get-Item $w64).Length -gt 100000) "64-bit host spoke after the repair ($r64)"
    Check ((OurHosts).Count -gt 0) "a host process from $app\bin is running again"

    Write-Host "4. silent uninstall"
    $code = Uninstall $logs[1]
    Check ($code -eq 0) "uninstaller exit code 0 (got $code)"
    Check (-not (Test-Path $token64)) "64-bit token removed"
    Check (-not (Test-Path $token32)) "32-bit token removed"
    Check (-not (Test-Path $com64)) "COM class (64) removed"
    Check (-not (Test-Path $com32)) "COM class (32) removed"
    Check (-not (Test-Path "$app\bin\KokoroSapiHost.exe")) "program files removed"
    Check (-not (Test-Path $app)) "install folder removed"
    Check (-not (Test-Path $uninstKey)) "Apps & Features entry removed"
    Check (-not (Test-Path $startMenu)) "Start menu folder removed"
    Check ((OurHosts).Count -eq 0) "no host process left"
    Check ((Snapshot $userKey) -eq $userBefore) "HKCU\Software\Kokoro TTS unchanged (the user's settings stay)"
} catch {
    Write-Host "  FAIL $($_.Exception.Message) (line $($_.InvocationInfo.ScriptLineNumber))"; $fail++
} finally {
    # leave the machine as it was found: no marker, the dev registration back in place
    [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($markerKey, $false)
    $parent = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Kokoro TTS')
    if ($parent) {
        $empty = $parent.SubKeyCount -eq 0 -and $parent.ValueCount -eq 0; $parent.Close()
        if ($userKeyCreated -and $empty) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey('Software\Kokoro TTS', $false) }
    }
    if ($devRemoved) {
        if (Test-Path $token64) { Write-Host "  note: Kokoro TTS is still installed, so the dev registration was not put back" }
        else {
            Write-Host "restoring the dev registration"; & python "$root\build.py" register-dev | Out-Null
            if ($LASTEXITCODE) { Write-Host "  FAIL python build.py register-dev exited $LASTEXITCODE"; $fail++ }
        }
    }
}
Write-Host "logs: $($logs -join ', ')"
Write-Host ($(if ($fail) { "INSTALLER TEST FAIL ($fail)" } else { "INSTALLER TEST PASS" }))
exit $(if ($fail) { 1 } else { 0 })
