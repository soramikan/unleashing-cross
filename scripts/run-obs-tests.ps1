# Runs the mixer engine through the OBS plugin into libobs, one scenario per process.
# It does not open the OBS window, your OBS settings or any audio device.
#   -Only "timing;multi"   run only the scenarios whose name starts with one of these
#   -ObsBin <folder>       the libobs to run against: the bin\64bit folder of another OBS, such as a portable 32.0.4
param(
    [string]$Only = "",
    [string]$OutFile = "",
    [string]$ObsBin = 'C:\Program Files\obs-studio\bin\64bit'
)
$bin = $ObsBin
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'build\obs\test_obs.exe'
$package = Join-Path $root 'build\obs\package\unleashing-obs'
$dll = Join-Path $package 'bin\64bit\unleashing-obs.dll'
$data = Join-Path $package 'data'
$env:PATH = "$bin;$env:PATH"

$scenarios = @(
    @('timing', '256', '0', '0'),
    @('timing', '128', '0', '0'),
    @('timing', '1024', '0', '0'),
    @('timing', '256', '480', '0'),
    @('timing', '256', '0', '960'),
    @('timing', '256', '0', '4800'),
    @('clock', '32'),
    @('clock', '-100'),
    @('rates', '48000', '48000'),
    @('rates', '48000', '44100'),
    @('rates', '44100', '48000'),
    @('rates', '96000', '48000'),
    @('stall', '0.02'),
    @('stall', '0.06'),
    @('stall', '0.15'),
    @('stall', '1.0'),
    @('stall', '3.0'),
    @('overflow'),
    @('restart'),
    @('largeblock'),
    @('xchange'),
    @('ratechange'),
    @('multi'),
    @('longhide'),
    @('syncoffset'),
    @('recreate'),
    @('version'),
    @('low')
)

$tmp = Join-Path $root 'build\obs\out.txt'
$tmpErr = Join-Path $root 'build\obs\err.txt'
$pass = 0
$fail = 0
$lines = New-Object System.Collections.ArrayList
$selected = $Only -split ';' | Where-Object { $_ }
foreach ($s in $scenarios) {
    if ($selected -and -not ($selected | Where-Object { $s[0].StartsWith($_) })) { continue }
    $label = $s -join ' '
    $argList = @($s[0], "`"$dll`"", "`"$data`"") + ($s | Select-Object -Skip 1)
    $p = Start-Process -FilePath $exe -ArgumentList $argList -WorkingDirectory $bin -NoNewWindow -PassThru -RedirectStandardOutput $tmp -RedirectStandardError $tmpErr
    $handle = $p.Handle  # keep the handle so ExitCode stays readable
    if (-not $p.WaitForExit(120000)) {
        $p.Kill()
        [void]$lines.Add("[$label] TIMEOUT")
        $fail += 1
        continue
    }
    $output = Get-Content $tmp -Encoding utf8
    [void]$lines.Add("[$label]")
    foreach ($line in $output) {
        if ($line -match '^RESULT (\d+) (\d+)') {
            $pass += [int]$Matches[1]
            $fail += [int]$Matches[2]
        } else {
            [void]$lines.Add($line)
        }
    }
    if (-not ($output | Where-Object { $_ -match '^RESULT' })) {
        [void]$lines.Add("  FAIL no result (exit $($p.ExitCode))")
        $fail += 1
        Get-Content $tmpErr -Encoding utf8 | Select-Object -Last 8 | ForEach-Object { [void]$lines.Add("  $_") }
    }
}
[void]$lines.Add("")
[void]$lines.Add("pass $pass / fail $fail")
$lines
if ($OutFile) { $lines | Out-File $OutFile -Encoding utf8 }
