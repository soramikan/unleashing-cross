# Starts the real app without opening the audio device, using a test data folder, then closes it normally.
# Checks that it starts, finds VSTs, saves and exits cleanly. The window appears for the given time. It never moves the mouse.
param([int]$Seconds = 20)
$root = Split-Path -Parent $PSScriptRoot
$app = Join-Path $root 'build\app\Unleashing_artefacts\Release\Unleashing.exe'
$data = Join-Path $root 'build\app\smoke-data'
$p = Start-Process $app -ArgumentList '--no-asio', '--data', "`"$data`"" -PassThru -WorkingDirectory $root
$handle = $p.Handle
Start-Sleep -Seconds $Seconds
$p.Refresh()
"window: $($p.MainWindowTitle) responding: $($p.Responding) exited: $($p.HasExited)"
[void]$p.CloseMainWindow()
if (-not $p.WaitForExit(15000)) { "did not exit"; $p.Kill() } else { "exit code: $($p.ExitCode)" }
"files:"
Get-ChildItem $data -ErrorAction SilentlyContinue | Select-Object Name, Length | Format-Table -AutoSize | Out-String
"running flag left: $(Test-Path (Join-Path $data 'running.flag'))"
