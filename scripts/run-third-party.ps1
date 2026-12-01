# Checks every third-party VST3 in the standard folder. Uses no audio hardware.
# A plugin that opens its own window (activation and so on) is closed without touching the window.
#   -Skip "a;b"       leave out files whose name contains one of these
param(
    [int]$Workers = 4,
    [string]$Skip = "",
    [string]$Only = "",
    [switch]$StateAfterPrepare,
    [string]$OutName = "phase2-third-party.jsonl",
    [string]$Folder = "C:\Program Files\Common Files\VST3"
)
if ($Only) { $env:UNL_ONLY_NAMES = $Only }
if ($StateAfterPrepare) { $env:UNL_STATE_AFTER_PREPARE = "1" }
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\vst-tests\test_vst_artefacts\Release\test_vst.exe"
$outFile = Join-Path $root "docs\evidence\$OutName"
$log = Join-Path $root "build\vst-tests\third-party.txt"
$errLog = Join-Path $root "build\vst-tests\third-party-err.txt"
$arguments = "--third-party `"$Folder`" `"$outFile`" $Workers `"$Skip`""
$p = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $root -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError $errLog
$handle = $p.Handle  # keep the handle so ExitCode stays readable
$p.PriorityClass = 'BelowNormal'  # child processes inherit it, so other audio apps keep running smoothly
$p.WaitForExit()
Get-Content $log -Encoding utf8 | Select-Object -Last 5
Write-Output "exit: $($p.ExitCode)"
