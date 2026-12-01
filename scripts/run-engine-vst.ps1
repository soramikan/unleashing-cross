# Runs the engine on the real device with the four own plugins inserted.
# Uses Babyface (ASIO) and the ADAT 3/4 playback endpoint. Run only when other audio apps are closed.
param(
    [int]$Seconds = 300,
    [string]$OutFile,
    [switch]$NoEdits
)
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\engine-runner\engine_runner_artefacts\Release\engine_runner.exe"
if (-not $OutFile) { $OutFile = Join-Path $root "docs\evidence\phase2-engine-runner.txt" }
$errLog = Join-Path $root "build\engine-runner\err.txt"
$v = "C:\Program Files\Common Files\VST3"
$voice = "$v\StreamExpander.vst3;$v\StreamDeEsser.vst3;$v\StreamDenoiser.vst3"
$master = "$v\Awakening.vst3"
$arguments = "--driver `"ASIO Fireface USB`" --endpoint `"ADAT (3+4)`" --out 10 --seconds $Seconds --rate 48000 --signal --voice-vst `"$voice`" --master-vst `"$master`""
if (-not $NoEdits) { $arguments += " --live-edits" }
$p = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $root -NoNewWindow -PassThru -RedirectStandardOutput $OutFile -RedirectStandardError $errLog
$handle = $p.Handle  # keep the handle so ExitCode stays readable
if (-not $p.WaitForExit(($Seconds + 60) * 1000)) {
    $p.Kill()
    Write-Output "TIMEOUT"
}
$p.WaitForExit()
Get-Content $OutFile -Encoding utf8
Get-Content $errLog -Encoding utf8 | Select-Object -First 20
Write-Output "exit: $($p.ExitCode)"
