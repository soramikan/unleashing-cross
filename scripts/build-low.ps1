# Runs a build script at low priority, so other audio apps keep running smoothly while it builds.
param([Parameter(Mandatory = $true)][string]$Script)
# The temp files go to UNLEASHING_WORK_TEMP when it is set (for a PC whose C: is short of room). Otherwise nothing changes.
$work = $env:UNLEASHING_WORK_TEMP
if (-not [string]::IsNullOrEmpty($work) -and (Test-Path -LiteralPath $work)) {
    $env:TEMP = $work
    $env:TMP = $work
    & (Join-Path $PSScriptRoot 'clean-temp.ps1')
}
$out = Join-Path $env:TEMP ('unl-build-' + [guid]::NewGuid().ToString('N') + '.txt')
$p = Start-Process cmd.exe -ArgumentList "/c `"`"$Script`" > `"$out`" 2>&1`"" -PassThru -NoNewWindow
$handle = $p.Handle  # keep the handle so ExitCode stays readable
$p.PriorityClass = 'BelowNormal'  # child processes inherit it
$p.WaitForExit()
Get-Content $out -Encoding utf8
Remove-Item $out -ErrorAction SilentlyContinue
"build exit: $($p.ExitCode)"
