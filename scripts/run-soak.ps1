# Operation soak test. Presses the real screen parts without moving the mouse, and opens VST windows off screen.
# Sound goes to neither the headphones nor OBS. Saves go to a folder of its own under build\.
#   run-soak.ps1 -Seconds 300              uses a stand-in for the audio device
#   run-soak.ps1 -Seconds 3600 -Asio       opens the real ASIO device. Close other ASIO apps first
#   -Show draws a real window. -RealRate also changes the sample rate of the real device, and goes back to 48 kHz at the end.
#   -Ops "add send;add vst" repeats only those operations (names as in the summary)
#   -Mouse moves the real mouse over a real window. Only when nobody is using the PC. It only lists the plugins in -MouseVstFolder
param(
    [double]$Seconds = 300,
    [switch]$Asio,
    [switch]$Show,
    [switch]$Mouse,
    [switch]$RealRate,
    [string]$MouseVstFolder = "",
    [int]$Seed = 1,
    [string]$Name = "",
    [string]$Ops = "",
    [string]$Vst = "Stream Expander;Stream De-Esser;Stream Denoiser;Awakening;ZeroEQ;RX 11 Voice De-noise;LALA;NaturalPitch;UADx 1176 FET Compressor;ValhallaVintageVerb;ValhallaSupermassive;TDR Nova;Supercharger;VoxDucker;Driver;Solid Dynamics;Solid Bus Comp;f0lock"
)
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'build\app\test_soak_artefacts\Release\test_soak.exe'
if (-not $Name) { $Name = if ($Asio) { 'soak-asio' } else { 'soak-fake' } }
$data = Join-Path $root "build\$Name"
Remove-Item $data -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $data | Out-Null
$catalog = Join-Path $env:USERPROFILE 'AppData\Roaming\Unleashing\catalog.xml'
if ((Test-Path $catalog) -and -not $Mouse) { Copy-Item $catalog (Join-Path $data 'catalog.xml') }
$folder = if ($Mouse -and $MouseVstFolder) { $MouseVstFolder } else { 'C:\Program Files\Common Files\VST3' }
if ($Asio) {
    # Open the same device as the real app, with no headphone output. The microphone is replaced by a test signal
    $settings = '<?xml version="1.0" encoding="UTF-8"?><UNLEASHING_SETTINGS driver="ASIO Fireface USB" rate="48000" voiceChannel="2" voiceStereo="0" outChannel="-1" okeModeChosen="1" okeDirect="1"><FOLDERS><F path="FOLDER_HERE"/></FOLDERS></UNLEASHING_SETTINGS>'.Replace('FOLDER_HERE', $folder)
    Set-Content -Path (Join-Path $data 'settings.xml') -Value $settings -Encoding utf8
}
$argsList = @('--seconds', "$Seconds", '--data', "`"$data`"", '--seed', "$Seed", '--vst', "`"$Vst`"")
if ($Asio) { $argsList += '--asio' }
if ($Show) { $argsList += '--show' }
if ($Mouse) { $argsList += '--mouse' }
if ($RealRate) { $argsList += '--real-rate' }
if ($Ops) { $argsList += '--ops'; $argsList += "`"$Ops`"" }
$out = Join-Path $data 'stdout.txt'
$p = Start-Process -FilePath $exe -ArgumentList $argsList -PassThru -NoNewWindow -WorkingDirectory $root -RedirectStandardOutput $out -RedirectStandardError (Join-Path $data 'stderr.txt')
$handle = $p.Handle
if (-not $Asio) { $p.PriorityClass = 'BelowNormal' }
$p.WaitForExit()
Get-Content $out -Encoding utf8 | Select-Object -Last 3
$log = Join-Path $data 'soak.log'
if (Test-Path $log) { Get-Content $log -Encoding utf8 | Select-Object -Last 45 }
$crash = Join-Path $data 'soak-crash.txt'
if (Test-Path $crash) { Get-Content $crash }
"exit: $($p.ExitCode)"
