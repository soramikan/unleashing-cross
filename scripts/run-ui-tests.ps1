# Runs the screen tests and renders each screen state to build\snap. Uses no audio hardware and never moves the mouse.
param([string]$OutFile = "")
$root = Split-Path -Parent $PSScriptRoot
$app = Join-Path $root 'build\app\Unleashing_artefacts\Release\Unleashing.exe'
$test = Join-Path $root 'build\app\test_ui_artefacts\Release\test_ui.exe'
$out = Join-Path $root 'build\app\ui-out.txt'
$p = Start-Process $test -PassThru -NoNewWindow -WorkingDirectory $root -RedirectStandardOutput $out
$handle = $p.Handle  # keep the handle so ExitCode stays readable
if (-not $p.WaitForExit(120000)) { $p.Kill(); 'TIMEOUT' }
$p.WaitForExit()
$lines = Get-Content $out -Encoding utf8
$lines | Where-Object { $_ -match 'FAIL' }
$lines | Select-Object -Last 1
# A crash in the middle leaves no FAIL lines, so show the exit code too
"test_ui exit: $('{0:X8}' -f $p.ExitCode)"
if ($p.ExitCode -ne 0) { 'TEST_UI DID NOT PASS' }
if ($OutFile) { Copy-Item $out $OutFile -Force }
$snap = Join-Path $root 'build\snap'
New-Item -ItemType Directory -Force $snap | Out-Null
foreach ($s in 'approved', 'split', 'four-sends', 'six-sends', 'six-mixed', 'folded', 'extra-output', 'filter-moved', 'alerts', 'settings', 'settings-keys', 'settings-vst', 'settings-about', 'setup', 'setup-measure', 'setup-guide', 'setup-welcome', 'details', 'picker', 'crash', 'crash-asio', 'mic-caution', 'mic-low-rate', 'wasapi', 'colours', 'stereo') {
    $q = Start-Process $app -ArgumentList '--snapshot', "$snap\$s.png", '--state', $s -PassThru -WorkingDirectory $root
    if (-not $q.WaitForExit(30000)) { $q.Kill(); "$s TIMEOUT" }
}
foreach ($scale in 1, 1.5, 2) {
    $q = Start-Process $app -ArgumentList '--snapshot', "$snap\scale-$scale.png", '--state', 'approved', '--scale', $scale -PassThru -WorkingDirectory $root
    if (-not $q.WaitForExit(30000)) { $q.Kill(); "scale $scale TIMEOUT" }
}
"snapshots: $snap"
