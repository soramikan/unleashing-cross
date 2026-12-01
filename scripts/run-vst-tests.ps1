# Runs the VST hosting tests. Uses no audio hardware.
#   run-vst-tests.ps1                run the test plugin suite
#   run-vst-tests.ps1 -Compat a b c  check real plugins and write a JSON report
param(
    [string[]]$Compat,
    [string]$OutFile,
    [int]$TimeoutSeconds = 240
)
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\vst-tests\test_vst_artefacts\Release\test_vst.exe"
$outLog = Join-Path $root "build\vst-tests\out.txt"
$errLog = Join-Path $root "build\vst-tests\err.txt"
$argList = @()
if ($Compat) {
    $argList += "--compat"
    $argList += "`"$OutFile`""
    foreach ($c in $Compat) { $argList += "`"$c`"" }
}
$start = @{
    FilePath = $exe
    WorkingDirectory = $root
    NoNewWindow = $true
    PassThru = $true
    RedirectStandardOutput = $outLog
    RedirectStandardError = $errLog
}
if ($argList.Count -gt 0) { $start.ArgumentList = $argList }
$p = Start-Process @start
$handle = $p.Handle  # keep the handle so ExitCode stays readable
if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
    $p.Kill()
    Write-Output "TIMEOUT"
}
$p.WaitForExit()
Get-Content $outLog -Encoding utf8
Get-Content $errLog -Encoding utf8 | Select-Object -First 20
Write-Output "exit: $($p.ExitCode)"
