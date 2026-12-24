#Requires -RunAsAdministrator
# The installer, end to end: silent install -> files, both registry views, the voice token and the COM class of both
# bitnesses -> speech through SAPI from a 64-bit and a 32-bit process into WAV files (24 kHz, not silent, of a
# plausible length) -> the active voice switched (HKCU) to a Spanish and a Hindi voice, speech again -> the same
# setup again (a repair) while a host from the install folder runs and a 64-bit and a 32-bit program hold the engine DLL:
# they keep it, moved aside, and the new one is in its place -> silent uninstall -> files, keys and hosts gone,
# the user's HKCU settings kept. An installed Piper TTS (its token, COM class and Apps entry) must come through all of
# it unchanged.
# Run from an elevated 64-bit PowerShell after `python build.py stage` and `python build.py installer`:
#     powershell -ExecutionPolicy Bypass -File tools\test_installer.ps1 [-Setup <path to KokoroTTS-Setup-x.y.z.exe>] [-Force]
# The machine is left as it was found: the user's default voice (HKCU DefaultTokenId), the values of
# HKCU\Software\Kokoro TTS\SAPI that the test sets (ActiveVoice, Speed, VolumeBoost) and a dev registration
# (python build.py register-dev), which is removed for the test and put back at the end. Programs are never closed:
# a file in use (by NVDA, say) stays where it is, and the checks below fail on it. An installed Kokoro TTS stops the
# test (exit code 3): it would be installed over and then uninstalled, unless -Force is given.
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
$checks = 0
function Check($ok, $what) { $script:checks++; if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what"; $script:fail++ } }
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
function CheckStage {   # the stage, file by file, and nothing else (but an engine moved aside in step 4)
    if (-not (Test-Path $stage)) { Write-Host "  (no ${stage}: the file-by-file comparison is skipped)"; return }
    $staged = @(Get-ChildItem $stage -Recurse -File | Where-Object { $_.Name -notlike '*.old' })
    $differ = @($staged | Where-Object {
        $rel = $_.FullName.Substring($stage.Length + 1)
        $dest = Join-Path $app $rel
        -not (Test-Path -LiteralPath $dest) -or (Get-Item -LiteralPath $dest).Length -ne $_.Length
    } | ForEach-Object { $_.FullName.Substring($stage.Length + 1) })
    Check ($differ.Count -eq 0) "all $($staged.Count) staged files installed, same sizes$(if ($differ) { ': not so for ' + ($differ -join ', ') })"
    $extra = @(Get-ChildItem $app -Recurse -File | Where-Object { $_.Name -notlike 'unins*' -and $_.Name -notlike 'KokoroSapi.dll*.old' -and -not (Test-Path -LiteralPath (Join-Path $stage $_.FullName.Substring($app.Length + 1))) } | ForEach-Object { $_.FullName.Substring($app.Length + 1) })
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
    # the uninstaller never closes programs: a file in use is left behind (KokoroSapi.dll: deleted at the next restart,
    # and then its folders)
    $p = Start-Process -FilePath $unins.FullName -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$log`"" -Wait -PassThru
    # the exit code comes from the uninstaller's copy in TEMP, which then deletes unins000.exe and the empty folder
    $deadline = (Get-Date).AddSeconds(60)
    while ((Test-Path $unins.FullName) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
    Start-Sleep -Seconds 2
    $p.ExitCode
}
# A program of one bitness that has loaded `dll` and keeps it until it is stopped (ten minutes at most).
function StartHolder([string]$powershell, [string]$dll) {
    $cmd = "`$k = Add-Type -PassThru -Namespace InstallerTest -Name Kernel32 -MemberDefinition '[DllImport(`"kernel32`", CharSet = CharSet.Unicode)] public static extern IntPtr LoadLibraryW(string path);'; " +
           "[void]`$k::LoadLibraryW('$($dll.Replace("'", "''"))'); Start-Sleep 600"
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($cmd))
    Start-Process -FilePath $powershell -ArgumentList '-NoProfile', '-NonInteractive', '-EncodedCommand', $encoded -WindowStyle Hidden -PassThru
}
function IsHeld([string]$path) {   # a DLL that a program has loaded cannot be opened for writing
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    try { [IO.File]::Open($path, 'Open', 'ReadWrite', 'ReadWrite').Close(); $false } catch { $true }
}
function StopHolders { foreach ($p in $script:holders) { if (-not $p.HasExited) { $p.Kill() }; $p.WaitForExit() }; $script:holders = @() }
# A WAV file's format and content: rate, bits, channels, seconds, peak and RMS of its 16-bit samples ($null when it
# is not a PCM WAV file).
function WavInfo([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    $b = [IO.File]::ReadAllBytes($path)
    if ($b.Length -lt 44 -or [Text.Encoding]::ASCII.GetString($b, 0, 4) -ne 'RIFF' -or [Text.Encoding]::ASCII.GetString($b, 8, 4) -ne 'WAVE') { return $null }
    $pos = 12; $rate = 0; $bits = 0; $channels = 0; $dataOff = 0; $dataLen = 0
    while ($pos + 8 -le $b.Length) {
        $id = [Text.Encoding]::ASCII.GetString($b, $pos, 4); $len = [BitConverter]::ToUInt32($b, $pos + 4)
        if ($id -eq 'fmt ') { $channels = [BitConverter]::ToInt16($b, $pos + 10); $rate = [BitConverter]::ToInt32($b, $pos + 12); $bits = [BitConverter]::ToInt16($b, $pos + 22) }
        if ($id -eq 'data') { $dataOff = $pos + 8; $dataLen = [Math]::Min([int64]$len, [int64]($b.Length - $dataOff)); break }
        $pos += 8 + $len + ($len % 2)
    }
    if (-not $dataOff -or $bits -ne 16 -or $channels -lt 1 -or $rate -le 0) { return $null }
    $n = [int]($dataLen / 2); $peak = 0; [double]$acc = 0
    for ($i = 0; $i -lt $n; $i++) { $s = [BitConverter]::ToInt16($b, $dataOff + 2 * $i); $a = [Math]::Abs([int]$s); if ($a -gt $peak) { $peak = $a }; $acc += [double]$s * $s }
    [pscustomobject]@{ Rate = $rate; Bits = $bits; Channels = $channels; Seconds = $n / $channels / $rate; Peak = $peak; Rms = $(if ($n) { [Math]::Sqrt($acc / $n) } else { 0 }) }
}
# Speaks `text` with the Kokoro TTS voice through System.Speech in the PowerShell of one bitness, into `wav`. With
# -Native the WAV takes the format System.Speech chooses itself; otherwise it is asked for 24 kHz, 16-bit mono, the
# engine's own format, so that SAPI converts nothing. Returns what the child printed: SPOKE, MISSING or an error.
function SpeakWith([string]$powershell, [string]$wav, [string]$text, [switch]$Native) {
    Remove-Item -LiteralPath $wav -ErrorAction SilentlyContinue
    $q = { param($s) "'" + $s.Replace("'", "''") + "'" }
    $output = if ($Native) { "`$s.SetOutputToWaveFile($(& $q $wav))" } else {
        "`$f = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(24000, [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono); `$s.SetOutputToWaveFile($(& $q $wav), `$f)" }
    $cmd = "try { Add-Type -AssemblyName System.Speech; `$s = New-Object System.Speech.Synthesis.SpeechSynthesizer; " +
           "if (@(`$s.GetInstalledVoices() | ForEach-Object { `$_.VoiceInfo.Name }) -notcontains 'Kokoro TTS') { 'MISSING'; exit 0 }; " +
           "`$s.SelectVoice('Kokoro TTS'); $output; `$s.Speak($(& $q $text)); `$s.Dispose(); 'SPOKE' } catch { 'ERROR ' + `$_.Exception.Message }"
    # -EncodedCommand: the text (Devanagari for the Hindi voice) reaches the child whole, whatever the code page
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($cmd))
    # stderr (Windows PowerShell's "Preparing modules for first use" progress record, as CLIXML) is dropped, locally
    # without Stop, which would turn its lines into a terminating error
    $said = & { $ErrorActionPreference = 'Continue'; & $powershell -NoProfile -NonInteractive -EncodedCommand $encoded 2>$null }
    (@($said) -join ' ').Trim()
}
# One spoken WAV checked: the child said SPOKE, the file is 24 kHz 16-bit mono, not silent, and between minSec and
# maxSec long.
function CheckSpeech([string]$what, [string]$said, [string]$wav, [double]$minSec, [double]$maxSec) {
    $w = WavInfo $wav
    $detail = if ($w) { "{0} Hz, {1}-bit, {2} ch, {3:N2} s, peak {4}, RMS {5:N0}" -f $w.Rate, $w.Bits, $w.Channels, $w.Seconds, $w.Peak, $w.Rms } else { "no readable WAV" }
    Check ($said -match 'SPOKE' -and $w -and $w.Rate -eq 24000 -and $w.Channels -eq 1 -and $w.Seconds -ge $minSec -and $w.Seconds -le $maxSec -and $w.Peak -ge 2000 -and $w.Rms -ge 150) "$what ($said; $detail; wanted 24000 Hz mono, $minSec-$maxSec s, peak >= 2000, RMS >= 150)"
}
function SetUserValue([string]$name, $value, [Microsoft.Win32.RegistryValueKind]$kind) {
    $k = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($sapiKey); $k.SetValue($name, $value, $kind); $k.Close()
}

$token64 = 'HKLM:\SOFTWARE\Microsoft\Speech\Voices\Tokens\KokoroTTS'
$token32 = 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Speech\Voices\Tokens\KokoroTTS'
$clsid = '{CBC5DA50-4E49-489D-B376-E9887EDE667A}'
$com64 = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid"
$com32 = "Registry::HKEY_CLASSES_ROOT\WOW6432Node\CLSID\$clsid"
# Piper TTS, SAPI 5 edition: its token, COM class and Apps entry must not change (its identities, from its installer)
$piperClsid = '{D845E8A9-1AB1-43D1-911B-81B81F7BCD0F}'
$piperKeys = 'HKLM:\SOFTWARE\Microsoft\Speech\Voices\Tokens\PiperTTS', 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Speech\Voices\Tokens\PiperTTS',
             "Registry::HKEY_CLASSES_ROOT\CLSID\$piperClsid", "Registry::HKEY_CLASSES_ROOT\WOW6432Node\CLSID\$piperClsid",
             'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{44A89756-09F7-42AD-8D7F-9EB08FBB32F2}_is1'
function PiperState { ($piperKeys | ForEach-Object { Snapshot $_ }) -join "`n" }
$app = Join-Path $env:ProgramFiles 'Kokoro TTS'          # the default; the Apps & Features entry says where it went
$startMenu = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Kokoro TTS'
$stage = "$root\dist\stage"
$userKey = 'HKCU:\Software\Kokoro TTS'
$sapiKey = 'Software\Kokoro TTS\SAPI'
$ps32 = "$env:WINDIR\SysWOW64\WindowsPowerShell\v1.0\powershell.exe"
$ps64 = "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe"
$logs = "$env:TEMP\kokoro-install.log", "$env:TEMP\kokoro-uninstall.log", "$env:TEMP\kokoro-repair.log"
$wavDir = "$env:TEMP\kokoro-installer-test"
$english = 'The installer test is speaking through Kokoro TTS.'
$spanish = 'Esta es una prueba del instalador con una voz de Kokoro.'
# "yah ek pareekshan hai." in Devanagari, from its code points: this file stays ASCII (Windows PowerShell reads a
# file without a byte order mark in the ANSI code page)
$hindi = -join [char[]]@(0x092F, 0x0939, 0x20, 0x090F, 0x0915, 0x20, 0x092A, 0x0930, 0x0940, 0x0915, 0x094D, 0x0937, 0x0923, 0x20, 0x0939, 0x0948, 0x0964)
$devRemoved = $false
$holders = @()
$userOriginal = $null
$markerKey = 'Software\Kokoro TTS\InstallerTest'
$userKeyCreated = -not (Test-Path $userKey)
# What the test changes in HKCU, read before anything else so that the finally block can put it back
$speechKey = 'Software\Microsoft\Speech\Voices'
$k = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($speechKey)
$defaultTokenBefore = if ($k) { $k.GetValue('DefaultTokenId', $null) } else { $null }
if ($k) { $k.Close() }
$touched = 'ActiveVoice', 'Speed', 'VolumeBoost'
$sapiKeyExisted = $null -ne [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($sapiKey)
$savedValues = @{}
if ($sapiKeyExisted) {
    $k = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($sapiKey)
    foreach ($n in $touched) { if ($k.GetValueNames() -contains $n) { $savedValues[$n] = @($k.GetValue($n, $null, 'DoNotExpandEnvironmentNames'), $k.GetValueKind($n)) } }
    $k.Close()
}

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
    New-Item -ItemType Directory -Force $wavDir | Out-Null
    $piperBefore = PiperState
    Write-Host "(Piper TTS: $(if ($piperBefore -match 'PiperTTS') { 'installed, its keys are compared before and after' } else { 'not installed' }))"
    # the user's own settings (and a marker beside them) must come through install and uninstall untouched
    $userOriginal = Snapshot $userKey   # before the marker: what the finally block must leave
    $marker = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($markerKey)
    $marker.SetValue('Marker', [guid]::NewGuid().ToString()); $marker.Close()

    Write-Host "1. silent install"
    $code = Install $logs[0]
    Check ($code -eq 0) "setup exit code 0 (got $code)"
    $location = Reg $uninstKey 'InstallLocation'
    if ($location) { $app = $location.TrimEnd('\') }
    foreach ($f in 'bin\x64\KokoroSapi.dll', 'bin\x86\KokoroSapi.dll', 'bin\KokoroSapiHost.exe', 'bin\KokoroVoiceSettings.exe',
                   'bin\onnxruntime.dll', 'bin\msvcp140.dll', 'bin\msvcp140_1.dll', 'bin\vcruntime140.dll', 'bin\vcruntime140_1.dll',
                   'model\kokoro-v1.0.onnx', 'model\voices.json', 'model\voices\af_heart.bin', 'model\lexicon\us_gold.json',
                   'model\lexicon\gb_silver.json', 'espeak-ng-data\phondata', 'espeak-ng-data\en_dict', 'espeak-ng-data\hi_dict',
                   'LICENSES\GPL-3.0.txt', 'LICENSES\README.txt', 'bias\common.json') { Check (Test-Path "$app\$f") "installed $f" }
    $voiceFiles = @(Get-ChildItem "$app\model\voices\*.bin" -ErrorAction SilentlyContinue).Count
    Check ($voiceFiles -eq 41) "41 voice files in model\voices (found $voiceFiles)"
    Check ((Get-Item "$app\model\kokoro-v1.0.onnx" -ErrorAction SilentlyContinue).Length -eq 325505369) "model\kokoro-v1.0.onnx is 325,505,369 bytes"
    Check (-not (Test-Path "$app\bin\onnxruntime_providers_shared.dll")) "no onnxruntime_providers_shared.dll (CPU only)"
    CheckStage
    Check (@(Get-ChildItem $app -Recurse -File -Filter '*.old' -ErrorAction SilentlyContinue).Count -eq 0) "no retired *.old file installed"
    foreach ($view in @(@('64', $token64), @('32', $token32))) {
        $t = $view[1]; $v = $view[0]
        Check ((Reg $t 'CLSID') -eq $clsid) "$v-bit token: CLSID"
        Check ((Reg $t '(default)') -eq 'Kokoro TTS' -and (Reg $t '409') -eq 'Kokoro TTS') "$v-bit token: names"
        Check ((Reg $t 'InstallDir') -eq $app) "$v-bit token: InstallDir is $app"
        Check ((Reg $t 'DefaultVoice') -eq 'af_heart') "$v-bit token: DefaultVoice is af_heart"
        Check ($null -eq (Reg $t 'VoicesDir')) "$v-bit token: no VoicesDir value"
        Check ((Reg "$t\UI\EngineProperties" 'CLSID') -eq $clsid) "$v-bit token: Settings button key"
        $a = "$t\Attributes"
        Check ((Reg $a 'Name') -eq 'Kokoro TTS' -and (Reg $a 'Vendor') -eq 'Kokoro (hexgrad)' -and (Reg $a 'Language') -eq '409;809;C0A;40C;410;416;439' -and
               (Reg $a 'Gender') -eq 'Female' -and (Reg $a 'Age') -eq 'Adult' -and (Reg $a 'Version') -eq $version) "$v-bit token: attributes"
    }
    Check ((Snapshot $token64).Replace('WOW6432Node\', '') -eq (Snapshot $token32).Replace('WOW6432Node\', '')) "the two token views are the same"
    Check ((Reg "$com64\InprocServer32" '(default)') -eq "$app\bin\x64\KokoroSapi.dll") "COM class (64) is bin\x64\KokoroSapi.dll"
    Check ((Reg "$com32\InprocServer32" '(default)') -eq "$app\bin\x86\KokoroSapi.dll") "COM class (32) is bin\x86\KokoroSapi.dll"
    Check ((Reg "$com64\InprocServer32" 'ThreadingModel') -eq 'Both' -and (Reg "$com32\InprocServer32" 'ThreadingModel') -eq 'Both') "COM classes: ThreadingModel Both"
    Check (-not (Test-Path (Join-Path $env:ProgramData 'Kokoro TTS'))) "nothing in ProgramData"
    Check ((Reg $uninstKey 'DisplayName') -eq 'Kokoro TTS' -and (Reg $uninstKey 'DisplayVersion') -eq $version) "Apps & Features entry: Kokoro TTS $version"
    Check ((Test-Path "$startMenu\Kokoro TTS Voice Settings.lnk") -and (Test-Path "$startMenu\Uninstall Kokoro TTS.lnk")) "Start menu shortcuts"
    $k = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($speechKey)
    $defaultNow = if ($k) { $k.GetValue('DefaultTokenId', $null) } else { $null }
    if ($k) { $k.Close() }
    Check ($defaultNow -eq $defaultTokenBefore) "the default Windows voice is unchanged (the task is off in a silent install)"
    Check ((PiperState) -eq $piperBefore) "Piper TTS keys unchanged by the install"

    Write-Host "2. speak from 64-bit and 32-bit programs"
    # known values for the test (the finally block puts the user's back): the default voice, normal speed and volume
    SetUserValue 'ActiveVoice' 'af_heart' String
    SetUserValue 'Speed' 0 DWord
    SetUserValue 'VolumeBoost' 100 DWord
    $w64 = "$wavDir\en-64.wav"; $w32 = "$wavDir\en-32.wav"
    CheckSpeech "64-bit program, af_heart" (SpeakWith $ps64 $w64 $english) $w64 1.5 10
    CheckSpeech "32-bit program, af_heart" (SpeakWith $ps32 $w32 $english) $w32 1.5 10
    $wn = "$wavDir\en-native.wav"
    $said = SpeakWith $ps64 $wn $english -Native
    $n = WavInfo $wn
    Write-Host "  info System.Speech's own choice of format for a WAV file: $(if ($n) { '{0} Hz, {1:N2} s' -f $n.Rate, $n.Seconds } else { "none ($said)" })"
    $running = @(Get-Process KokoroSapiHost -ErrorAction SilentlyContinue | ForEach-Object { $_.Path })
    Check ((OurHosts).Count -eq 1) "one host process from $app\bin serves both programs (running: $(if ($running) { $running -join ', ' } else { 'none' }))"

    Write-Host "3. other languages: the active voice switched in HKCU"
    SetUserValue 'ActiveVoice' 'ef_dora' String
    $wes = "$wavDir\es-64.wav"
    CheckSpeech "64-bit program, ef_dora (Spanish)" (SpeakWith $ps64 $wes $spanish) $wes 1.5 12
    SetUserValue 'ActiveVoice' 'hf_alpha' String
    $whi = "$wavDir\hi-64.wav"; $whi32 = "$wavDir\hi-32.wav"
    CheckSpeech "64-bit program, hf_alpha (Hindi)" (SpeakWith $ps64 $whi $hindi) $whi 0.8 10
    CheckSpeech "32-bit program, hf_alpha (Hindi)" (SpeakWith $ps32 $whi32 $hindi) $whi32 0.8 10
    $en = WavInfo $w64; $es = WavInfo $wes
    Check ($en -and $es -and [Math]::Abs($en.Seconds - $es.Seconds) -gt 0.05) "the Spanish voice said something else than the English one ($(if ($en -and $es) { '{0:N2} s and {1:N2} s' -f $en.Seconds, $es.Seconds }))"
    SetUserValue 'ActiveVoice' 'af_heart' String

    Write-Host "4. repair: the same setup again while that host runs and two programs hold the engine DLL"
    Check ((OurHosts).Count -gt 0) "a host from $app\bin runs before the repair"
    $engines = "$app\bin\x64\KokoroSapi.dll", "$app\bin\x86\KokoroSapi.dll"
    $holders = @((StartHolder $ps64 $engines[0]), (StartHolder $ps32 $engines[1]))
    $deadline = (Get-Date).AddSeconds(30)
    while (@($engines | Where-Object { -not (IsHeld $_) }).Count -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
    Check (@($engines | Where-Object { -not (IsHeld $_) }).Count -eq 0) "a 64-bit and a 32-bit program hold the engine DLL before the repair"
    $pendingBefore = PendingForApp
    $code = Install $logs[2]
    Check ($code -eq 0) "setup exit code 0 (got $code)"
    CheckStage
    Check ((OurHosts).Count -eq 0) "Setup stopped the host before replacing its files"
    foreach ($dll in $engines) {
        $rel = $dll.Substring($app.Length + 1)
        Check ((IsHeld "$dll.old") -and -not (IsHeld $dll)) "$rel is a new file; the programs hold the old one, now $rel.old"
        Check (@(PendingForApp | Where-Object { $_.EndsWith("$dll.old") }).Count -gt 0) "$rel.old is deleted at the next restart"
    }
    Check (@($holders | Where-Object { $_.HasExited }).Count -eq 0) "the two programs still run"
    $pendingNew = @(PendingForApp | Where-Object { $pendingBefore -notcontains $_ -and $_ -notlike '*\KokoroSapi.dll*.old' })
    Check ($pendingNew.Count -eq 0) "nothing left to replace at the next restart$(if ($pendingNew) { ': ' + ($pendingNew -join ', ') })"
    Check (@(Select-String -LiteralPath $logs[2] -SimpleMatch 'Need to restart Windows? No').Count -eq 1) "Setup asks for no restart"
    Check ((Reg $token64 'InstallDir') -eq $app -and (Reg $token32 'CLSID') -eq $clsid) "the tokens are still in place"
    # speech again, which also leaves a host for the uninstall to stop
    $w64r = "$wavDir\en-64-repaired.wav"
    CheckSpeech "64-bit program after the repair" (SpeakWith $ps64 $w64r $english) $w64r 1.5 10
    Check ((OurHosts).Count -gt 0) "a host process from $app\bin is running again"
    Check ((PiperState) -eq $piperBefore) "Piper TTS keys unchanged by the repair"
    StopHolders   # the uninstaller then deletes the moved engines as well (below: install folder removed)

    Write-Host "5. silent uninstall"
    $userBeforeUninstall = Snapshot $userKey   # with the values this test set
    $code = Uninstall $logs[1]
    Check ($code -eq 0) "uninstaller exit code 0 (got $code)"
    Check (-not (Test-Path $token64)) "64-bit token removed"
    Check (-not (Test-Path $token32)) "32-bit token removed"
    Check (-not (Test-Path $com64)) "COM class (64) removed"
    Check (-not (Test-Path $com32)) "COM class (32) removed"
    Check (-not (Test-Path "$app\bin\KokoroSapiHost.exe")) "program files removed"
    Check (-not (Test-Path "$app\model")) "model folder removed"
    Check (-not (Test-Path $app)) "install folder removed"
    $pendingNew = @(PendingForApp | Where-Object { $pendingBefore -notcontains $_ -and $_ -notlike '*\KokoroSapi.dll*.old' })
    Check ($pendingNew.Count -eq 0) "so no folder is left to delete at the next restart$(if ($pendingNew) { ': ' + ($pendingNew -join ', ') })"
    Check (-not (Test-Path $uninstKey)) "Apps & Features entry removed"
    Check (-not (Test-Path $startMenu)) "Start menu folder removed"
    Check ((OurHosts).Count -eq 0) "no host process left"
    Check ((Snapshot $userKey) -eq $userBeforeUninstall) "HKCU\Software\Kokoro TTS unchanged by the uninstall (the user's settings stay)"
    Check ((PiperState) -eq $piperBefore) "Piper TTS keys unchanged by the uninstall"
} catch {
    Write-Host "  FAIL $($_.Exception.Message) (line $($_.InvocationInfo.ScriptLineNumber))"; $fail++
} finally {
    # leave the machine as it was found: the values this test set, no marker, the default voice, the dev registration
    # (Windows keeps the note to delete the two moved engines at the next restart; the files are gone by then)
    StopHolders
    try {
        if ($sapiKeyExisted) {
            $k = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($sapiKey)
            foreach ($n in $touched) {
                if ($savedValues.ContainsKey($n)) { $k.SetValue($n, $savedValues[$n][0], $savedValues[$n][1]) } else { $k.DeleteValue($n, $false) }
            }
            $k.Close()
        } else {
            [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($sapiKey, $false)
        }
        [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($markerKey, $false)
        $parent = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Kokoro TTS')
        if ($parent) {
            $empty = $parent.SubKeyCount -eq 0 -and $parent.ValueCount -eq 0; $parent.Close()
            if ($userKeyCreated -and $empty) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKey('Software\Kokoro TTS', $false) }
        }
        $k = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($speechKey)
        $defaultAfter = $k.GetValue('DefaultTokenId', $null)
        if ($defaultAfter -ne $defaultTokenBefore) {
            if ($null -eq $defaultTokenBefore) { $k.DeleteValue('DefaultTokenId', $false) } else { $k.SetValue('DefaultTokenId', $defaultTokenBefore, 'String') }
            Write-Host "  note: the default Windows voice was put back to $(if ($defaultTokenBefore) { $defaultTokenBefore } else { '(none)' })"
        }
        $k.Close()
        if ($null -ne $userOriginal) { Check ((Snapshot $userKey) -eq $userOriginal) "HKCU\Software\Kokoro TTS as it was before the test" }
    } catch {
        Write-Host "  FAIL restoring the user's settings: $($_.Exception.Message)"; $fail++
    }
    if ($devRemoved) {
        if (Test-Path $token64) { Write-Host "  note: Kokoro TTS is still installed, so the dev registration was not put back" }
        else {
            Write-Host "restoring the dev registration"; & python "$root\build.py" register-dev | Out-Null
            if ($LASTEXITCODE) { Write-Host "  FAIL python build.py register-dev exited $LASTEXITCODE"; $fail++ }
        }
    }
}
Write-Host "logs: $($logs -join ', '); WAV files: $wavDir"
Write-Host ($(if ($fail) { "INSTALLER TEST FAIL ($fail of $checks checks failed)" } else { "INSTALLER TEST PASS ($checks checks)" }))
exit $(if ($fail) { 1 } else { 0 })
