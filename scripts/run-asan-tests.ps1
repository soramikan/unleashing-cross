# Runs the tests built by build-asan-all.cmd (AddressSanitizer) at low priority and writes one output file per test.
#   run-asan-tests.ps1 -OutDir <folder> [-Only core,ui,app,vst]
# test_app opens AppCore, so it is skipped while the mixer (Unleashing) or OBS is running.
param(
    [Parameter(Mandatory = $true)][string]$OutDir,
    [string[]]$Only = @('core', 'ui', 'app', 'vst')
)
[Console]::OutputEncoding = [Text.Encoding]::UTF8
# powershell -File passes "core,ui" as one string
$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$root = Split-Path -Parent $PSScriptRoot
New-Item -ItemType Directory -Force $OutDir | Out-Null
# the AddressSanitizer runtime DLL lives next to the compiler
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$asanDll = Get-ChildItem "$vs\VC\Tools\MSVC\*\bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll" | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $asanDll) { throw 'clang_rt.asan_dynamic-x86_64.dll was not found' }
$env:PATH = "$($asanDll.DirectoryName);$env:PATH"
$env:ASAN_OPTIONS = 'halt_on_error=1'
$tests = @{
    core = @("$root\build\asan\test_core.exe", 1800)
    ui   = @("$root\build\asan-app\test_ui_artefacts\RelWithDebInfo\test_ui.exe", 1800)
    app  = @("$root\build\asan-app\test_app_artefacts\RelWithDebInfo\test_app.exe", 5400)
    vst  = @("$root\build\asan-vst\test_vst_artefacts\RelWithDebInfo\test_vst.exe", 1800)
}
foreach ($name in $Only) {
    $exe = $tests[$name][0]
    $limit = $tests[$name][1]
    $out = Join-Path $OutDir "asan-test_$name.txt"
    $err = Join-Path $OutDir "asan-test_$name-err.txt"
    if (-not (Test-Path $exe)) { "$name : not built ($exe)"; continue }
    if ($name -eq 'app' -and @(Get-Process Unleashing, obs64 -ErrorAction SilentlyContinue).Count -gt 0) { "$name : skipped, the mixer or OBS is running"; continue }
    $start = Get-Date
    $p = Start-Process $exe -PassThru -NoNewWindow -WorkingDirectory $root -RedirectStandardOutput $out -RedirectStandardError $err
    $null = $p.Handle
    try { $p.PriorityClass = 'BelowNormal' } catch {}
    if (-not $p.WaitForExit($limit * 1000)) { $p.Kill(); "$name : TIMEOUT after $limit s" }
    $p.WaitForExit()
    $secs = [math]::Round(((Get-Date) - $start).TotalSeconds)
    $asan = @(Select-String -Path $err, $out -Pattern 'ERROR: AddressSanitizer' -ErrorAction SilentlyContinue).Count
    $last = Get-Content $out -Encoding utf8 -ErrorAction SilentlyContinue | Select-Object -Last 1
    "$name : exit $('{0:X8}' -f $p.ExitCode)  asan errors $asan  $secs s  last: $last"
    Get-Content $out -Encoding utf8 -ErrorAction SilentlyContinue | Where-Object { $_ -match '^\s+FAIL' } | Select-Object -First 10
    if ($asan -gt 0) { Get-Content $err -Encoding utf8 -ErrorAction SilentlyContinue | Select-Object -First 40 }
}
