# Runs the libobs test harness. It does not open OBS itself, your OBS settings or any audio device.
param([Parameter(ValueFromRemainingArguments = $true)][string[]]$HarnessArgs)
$bin = 'C:\Program Files\obs-studio\bin\64bit'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'build\probes\obs_harness.exe'
$dll = Join-Path $root 'build\probes\unleashing-obs.dll'
$env:PATH = "$bin;$env:PATH"
Push-Location $bin
try {
    $errFile = [IO.Path]::GetTempFileName()
    $proc = Start-Process -FilePath $exe -ArgumentList (@("`"$dll`"") + $HarnessArgs) -WorkingDirectory $bin -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$errFile.out" -RedirectStandardError $errFile
    Get-Content "$errFile.out" -Raw
    Get-Content $errFile | Select-Object -Last 12
    "exit=$($proc.ExitCode)"
    Remove-Item $errFile, "$errFile.out" -ErrorAction SilentlyContinue
} finally {
    Pop-Location
}
