# Runs the libobs timing test over several settings and prints one line per run.
$script = Join-Path $PSScriptRoot 'run-obs-harness.ps1'
$runs = @(
    @('0', '5'), @('0', '5'), @('0', '5'),
    @('20', '5'), @('50', '5'), @('100', '5'), @('200', '5'), @('500', '5'),
    @('0', '8', 'step=100'), @('100', '8', 'step=0'),
    @('0', '8', 'restart'),
    @('0', '5', 'low'), @('50', '5', 'low'), @('200', '5', 'low')
)
foreach ($r in $runs) {
    $out = & powershell -NoProfile -ExecutionPolicy Bypass -File $script @r
    $json = ($out | Where-Object { $_ -match '^\{' } | Select-Object -First 1)
    $label = $r -join ' '
    if (-not $json) { "[$label] no result: $($out | Select-Object -Last 3)"; continue }
    $d = $json | ConvertFrom-Json
    $stamps = ($d.clicks | ForEach-Object { '{0:n2}' -f $_.mixMinusFrameTimeMs }) -join ' '
    $buf = ($out | Where-Object { $_ -match 'total audio buffering is now' } | ForEach-Object { if ($_ -match 'now (\d+) milli') { $Matches[1] } }) -join ','
    "[$label] cap=$($d.capMs)ms seen=$($d.seen)/$($d.written) lag=$($d.lagWarnings) max=$($d.maxWarnings) buffering=[$buf]"
    "    mix minus frame time (ms): $stamps"
}
