# The final check gate. Builds every target, runs every test and writes one summary.
#   final-gate.ps1 -OutDir <folder> [-Part free|closed|all] [-SkipBuild] [-NoZip] [-SoakName <name>] [-RealInput]
# "free" steps can run while the mixer is in use (they never open AppCore, devices or hotkeys).
# "closed" steps wait until the mixer (Unleashing) and OBS have been closed for 30 seconds, before each step.
# Run it at low priority, for example: Start-Process powershell ... then set PriorityClass to BelowNormal.
# It never installs the mic relay, never writes the registry and never starts Unleashing.exe without --snapshot.
param(
    [Parameter(Mandatory = $true)][string]$OutDir,
    [ValidateSet('free', 'closed', 'all')][string]$Part = 'all',
    [switch]$SkipBuild,
    [switch]$NoZip,
    [string]$SoakName = '',
    [string]$HashBaseline = '216107f7bc76f462',
    [int]$SkinFuzzRounds = 1500,
    [int]$SaveFuzzRounds = 400,
    [string]$TraceScan = '',
    [switch]$RealInput
)
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
# Temp files go to UNLEASHING_WORK_TEMP when it is set (for a PC whose C: is short of room), as in build-low.ps1
$work = $env:UNLEASHING_WORK_TEMP
if (-not [string]::IsNullOrEmpty($work) -and (Test-Path -LiteralPath $work)) { $env:TEMP = $work; $env:TMP = $work }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$summary = Join-Path $OutDir 'gate-summary.txt'
"final gate $(Get-Date)  part $Part" | Out-File $summary -Encoding utf8
$script:failed = 0

function Note($name, $ok, $detail) {
    $line = '{0} {1}  {2}' -f $(if ($ok) { 'PASS' } else { 'FAIL' }), $name, $detail
    if (-not $ok) { $script:failed += 1 }
    $line
    $line | Out-File $summary -Append -Encoding utf8
}
function Say($text, $file) {
    $text
    $text | Out-File $file -Append -Encoding utf8
}
function Busy { @(Get-Process Unleashing, obs64 -ErrorAction SilentlyContinue).Count -gt 0 }
function Wait-Closed($what) {
    $still = 0
    $waited = $false
    while ($still -lt 30) {
        if (Busy) { $still = 0; $waited = $true } else { $still += 15 }
        if ($still -lt 30) { Start-Sleep -Seconds 15 }
    }
    if ($waited) { "waited for the mixer and OBS to close before $what, $(Get-Date)" }
}
function Run-Exe($exe, $argList, $name, $seconds) {
    $out = Join-Path $OutDir "$name.txt"
    $err = Join-Path $OutDir "$name-err.txt"
    $start = @{ FilePath = $exe; PassThru = $true; NoNewWindow = $true; WorkingDirectory = $root; RedirectStandardOutput = $out; RedirectStandardError = $err }
    if ($argList -and $argList.Count -gt 0) { $start.ArgumentList = $argList }
    $p = Start-Process @start
    $null = $p.Handle
    try { $p.PriorityClass = 'BelowNormal' } catch {}
    $timedOut = $false
    if (-not $p.WaitForExit($seconds * 1000)) { $p.Kill(); $timedOut = $true }
    $p.WaitForExit()
    $last = Get-Content $out -Encoding utf8 -ErrorAction SilentlyContinue | Where-Object { $_.Trim() } | Select-Object -Last 1
    $fails = @(Get-Content $out -Encoding utf8 -ErrorAction SilentlyContinue | Where-Object { $_ -match '^\s+FAIL' }).Count
    return @{ code = $p.ExitCode; timedOut = $timedOut; last = $last; fails = $fails; out = $out }
}
function Env-Cmd($command, $log) {
    & cmd /c "call `"$root\scripts\env.cmd`" > nul 2>&1 && $command > `"$log`" 2>&1"
    return $LASTEXITCODE
}

# --- free: build -------------------------------------------------------------------------------
if ($Part -ne 'closed' -and -not $SkipBuild) {
    "== build $(Get-Date)"
    # ninja cannot read the dependency output of a Japanese MSVC, so a changed header alone does not rebuild. Touch the test and app sources.
    foreach ($f in 'src\app\Main.cpp', 'tests\ui\test_ui.cpp', 'tests\ui\test_app.cpp', 'tests\ui\test_soak.cpp', 'tests\vst\test_vst.cpp', 'tests\test_core.cpp', 'tests\obs\test_obs.cpp') {
        $p = Join-Path $root $f
        if (Test-Path $p) { (Get-Item $p).LastWriteTime = Get-Date }
    }
    $builds = @(
        @('core', "cmake --build `"$root\build\tests`" -j 2"),
        @('app', "cmake --build `"$root\build\app`" --target Unleashing test_ui test_app test_soak -j 2"),
        @('vst', "cmake --build `"$root\build\vst-tests`" --target test_vst -j 2"),
        @('obs', "`"$root\scripts\build-obs.cmd`""),
        @('micrelay', "cmake --build `"$root\build\micrelay`" -j 2"),
        @('asan', "`"$root\scripts\build-asan-all.cmd`" `"$OutDir\build-asan-steps.log`"")
    )
    foreach ($b in $builds) {
        $log = Join-Path $OutDir "build-$($b[0]).log"
        $code = Env-Cmd $b[1] $log
        Note "build $($b[0])" ($code -eq 0) "exit $code"
    }
    $exe = "$root\build\app\Unleashing_artefacts\Release\Unleashing.exe"
    if (Test-Path $exe) { Say "Unleashing.exe sha256 $((Get-FileHash $exe -Algorithm SHA256).Hash)  $((Get-Item $exe).LastWriteTime)" $summary }
}

# --- free: tests -------------------------------------------------------------------------------
if ($Part -ne 'closed') {
    "== tests that never open AppCore $(Get-Date)"
    $r = Run-Exe "$root\build\tests\test_core.exe" @() 'test_core' 1800
    Note 'test_core' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  fails $($r.fails)  $($r.last)"
    $r = Run-Exe "$root\build\app\test_ui_artefacts\Release\test_ui.exe" @() 'test_ui' 1800
    Note 'test_ui' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  fails $($r.fails)  $($r.last)"
    $r = Run-Exe "$root\build\vst-tests\test_vst_artefacts\Release\test_vst.exe" @() 'test_vst' 1800
    Note 'test_vst' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  fails $($r.fails)  $($r.last)"
    $r = Run-Exe "$root\build\app\test_app_artefacts\Release\test_app.exe" @('--ids2146') 'test_app-ids2146' 600
    Note 'test_app --ids2146' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"

    "== language table and side effects $(Get-Date)"
    & py -3 -I -X utf8 "$root\tools\i18n_extract.py" > (Join-Path $OutDir 'i18n_extract.txt') 2>&1
    Note 'i18n_extract' ($LASTEXITCODE -eq 0) "exit $LASTEXITCODE"
    & py -3 -I -X utf8 "$root\tools\id_repro_i18n.py" > (Join-Path $OutDir 'id_repro_i18n.txt') 2>&1
    Note 'id_repro_i18n' ($LASTEXITCODE -eq 0) "exit $LASTEXITCODE"
    & py -3 -I -X utf8 "$root\tools\side_effects.py" > (Join-Path $OutDir 'side_effects.txt') 2>&1
    $counts = (Get-Content (Join-Path $OutDir 'side_effects.txt') -Encoding utf8 | Where-Object { $_ -match '^\S.* \d+$' }) -join ' / '
    Note 'side_effects (count only, compare with the last gate)' $true $counts

    "== audio fingerprint $(Get-Date)"
    $hashExe = Join-Path $OutDir 'hashwide3.exe'
    $code = Env-Cmd "cl /nologo /std:c++20 /O2 /Ob2 /DNDEBUG /EHsc /utf-8 /W3 /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DWIN32 /D_WINDOWS /MT /I `"$root\src`" `"$root\tools\hashwide3.cpp`" /Fe:`"$hashExe`" /Fo:`"$OutDir\hashwide3.obj`"" (Join-Path $OutDir 'build-hash.log')
    if ($code -eq 0) {
        $hash = & $hashExe
        $hash | Out-File (Join-Path $OutDir 'hashwide3.txt') -Encoding utf8
        $first = ($hash | Select-Object -First 1)
        Note 'audio fingerprint (44.1 kHz 128)' ($first -match $HashBaseline) "$first  baseline $HashBaseline (when src\core changed on purpose, write why in the audit)"
    } else { Note 'audio fingerprint' $false "build exit $code" }

    "== MSVC /analyze on the app (Main.cpp holds every header) $(Get-Date)"
    $cmdFile = Join-Path $OutDir 'analyze-command.txt'
    $null = Env-Cmd "ninja -C `"$root\build\app`" -t commands CMakeFiles/Unleashing.dir/Main.cpp.obj" $cmdFile
    $compile = Get-Content $cmdFile -Encoding utf8 | Where-Object { $_ -match 'cl(\.exe)?\s' -and $_ -match 'Main\.cpp' } | Select-Object -Last 1
    if ($compile) {
        $compile = $compile -replace '/showIncludes', ''
        $analyzeLog = Join-Path $OutDir 'analyze.txt'
        $null = Env-Cmd "cd /d `"$root\build\app`" && $compile /analyze /analyze:WX- /Fo`"$OutDir\analyze-main.obj`"" $analyzeLog
        $own = @(Get-Content $analyzeLog -Encoding utf8 -ErrorAction SilentlyContinue | Where-Object { $_ -match 'warning C(6|28)\d{3}' -and $_ -match '\\src\\' } | Sort-Object -Unique)
        $own | Out-File (Join-Path $OutDir 'analyze-own.txt') -Encoding utf8
        Note 'MSVC /analyze (own sources, compare with the last gate)' $true "$($own.Count) warnings in src\ (list in analyze-own.txt)"
    } else { Note 'MSVC /analyze' $false 'could not get the compile command from ninja' }

    "== AddressSanitizer (core, ui, vst) $(Get-Date)"
    $asanOut = & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\scripts\run-asan-tests.ps1" -OutDir $OutDir -Only 'core,ui,vst'
    $asanOut
    $asanOut | Out-File (Join-Path $OutDir 'asan-free.txt') -Encoding utf8
    foreach ($n in 'core', 'ui', 'vst') {
        $line = Get-Content (Join-Path $OutDir 'asan-free.txt') -Encoding utf8 | Where-Object { $_ -match "^$n :" } | Select-Object -First 1
        Note "asan test_$n" ($line -match 'exit 00000000' -and $line -match 'asan errors 0') "$line"
    }

    "== broken skins $(Get-Date)"
    $r = Run-Exe "$root\build\app\test_ui_artefacts\Release\test_ui.exe" @('--fuzz-skins', "$SkinFuzzRounds", '7') 'fuzz-skins' 7200
    Note "broken skins ($SkinFuzzRounds rounds)" ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"
}

# --- closed: tests that open AppCore, devices or hotkeys -----------------------------------------
if ($Part -ne 'free') {
    # test_obs writes to the same shared memory as the real mixer and OBS plugin, so it runs only while both are closed
    Wait-Closed 'test_obs'
    $obsOut = Join-Path $OutDir 'test_obs.txt'
    & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\scripts\run-obs-tests.ps1" -OutFile $obsOut | Out-Null
    $obsLast = Get-Content $obsOut -Encoding utf8 -ErrorAction SilentlyContinue | Where-Object { $_.Trim() } | Select-Object -Last 1
    Note 'test_obs' ($obsLast -match 'fail 0$') "$obsLast"
    Wait-Closed 'test_app'
    "== test_app (all) $(Get-Date)"
    Get-Process test_app -ErrorAction SilentlyContinue | Stop-Process -Force
    $r = Run-Exe "$root\build\app\test_app_artefacts\Release\test_app.exe" @() 'test_app' 5400
    Note 'test_app (all)' ($r.code -eq 0 -and -not $r.timedOut) "exit $('{0:X8}' -f $r.code)  fails $($r.fails)  $($r.last)"
    Wait-Closed 'the device test'
    $r = Run-Exe "$root\build\app\test_app_artefacts\Release\test_app.exe" @('--ids2146-device') 'test_app-ids2146-device' 600
    Note 'test_app --ids2146-device' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"
    # [REAL INPUT DEVICE] This step opens a real Windows input device of this PC (the first one that is not CABLE Output).
    # test_app (all) switches only to virtual inputs; the switch to a real one runs here alone, with the mixer and OBS closed
    # The guard rules say tests do not open real devices, so it runs only when -RealInput is given
    if ($RealInput) {
        Wait-Closed 'the real input device test'
        $r = Run-Exe "$root\build\app\test_app_artefacts\Release\test_app.exe" @('--windows-input-real') 'test_app-windows-input-real' 600
        Note 'test_app --windows-input-real [REAL INPUT DEVICE]' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"
    } else {
        Say 'SKIP test_app --windows-input-real [REAL INPUT DEVICE]  (give -RealInput to run it)' $summary
    }
    Wait-Closed 'MicRelayTest'
    $r = Run-Exe "$root\build\micrelay\micrelay-test.exe" @() 'micrelay-test' 600
    Note 'MicRelayTest' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"
    Wait-Closed 'asan test_app'
    $asanOut = & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\scripts\run-asan-tests.ps1" -OutDir $OutDir -Only 'app'
    $asanOut
    $asanOut | Out-File (Join-Path $OutDir 'asan-closed.txt') -Encoding utf8
    $line = Get-Content (Join-Path $OutDir 'asan-closed.txt') -Encoding utf8 | Where-Object { $_ -match '^app :' } | Select-Object -First 1
    Note 'asan test_app' ($line -match 'exit 00000000' -and $line -match 'asan errors 0') "$line"
    Wait-Closed 'broken saves'
    $r = Run-Exe "$root\build\app\test_app_artefacts\Release\test_app.exe" @('--fuzz-saves', "$SaveFuzzRounds", '5') 'fuzz-saves' 7200
    Note "broken saves ($SaveFuzzRounds rounds)" ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"
    Wait-Closed 'the app column check'
    $data = "$root\build\soak-appcol"
    Remove-Item $data -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $data | Out-Null
    $r = Run-Exe "$root\build\app\test_soak_artefacts\Release\test_soak.exe" @('--app-column-check', '--data', "`"$data`"") 'app-column' 600
    Note 'app column through the real callback' ($r.code -eq 0 -and -not $r.timedOut) "exit $($r.code)  $($r.last)"
    if ($SoakName) {
        Wait-Closed 'the soak'
        "== soak (20 min) $(Get-Date)"
        Get-Process test_app -ErrorAction SilentlyContinue | Stop-Process -Force
        & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\scripts\run-soak.ps1" -Seconds 1200 -Seed 83 -Vst 'OTT;ValhallaSupermassive;ValhallaFreqEcho' -Name $SoakName | Out-Null
        $log = "$root\build\$SoakName\soak.log"
        Copy-Item $log (Join-Path $OutDir 'soak.txt') -ErrorAction SilentlyContinue
        $total = Get-Content $log -Encoding utf8 -ErrorAction SilentlyContinue | Where-Object { $_ -match '^\S+ \d+ \S+ / \S+ \d+' } | Select-Object -Last 1
        $anomalies = if ($total -match '/ \D+(\d+) /') { [int]$Matches[1] } else { -1 }
        Note 'soak 20 min (seed 83, 3 VSTs)' ($anomalies -eq 0 -and -not (Busy)) "$total"
    }
    if (-not $NoZip -and $script:failed -gt 0) {
        # do not replace the previous zip when a step before failed
        Note 'zip' $false "not made: $($script:failed) step(s) failed before the zip"
    } elseif (-not $NoZip) {
        Wait-Closed 'the zip'
        "== zip $(Get-Date)"
        $dist = "$root\build\dist"
        $zip = "$dist\Unleashing-1.00.zip"
        if (Test-Path $zip) {
            $tag = (Get-FileHash $zip -Algorithm SHA256).Hash.Substring(0, 8)
            foreach ($pair in @(@("$dist\Unleashing-1.00", "$dist\old\Unleashing-1.00-$tag"), @("$dist\Unleashing-1.00-source", "$dist\old\Unleashing-1.00-$tag-source"), @($zip, "$dist\old\Unleashing-1.00-$tag.zip"))) {
                if ((Test-Path $pair[0]) -and -not (Test-Path $pair[1])) { Move-Item $pair[0] $pair[1] }
            }
            Say "previous zip moved to old as $tag" $summary
        }
        & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\scripts\make-dist.ps1" -Version 1.00 *> (Join-Path $OutDir 'make-dist.txt')
        if (Test-Path $zip) {
            $zh = (Get-FileHash $zip -Algorithm SHA256).Hash
            $eh = (Get-FileHash "$dist\Unleashing-1.00\Unleashing.exe" -Algorithm SHA256).Hash
            Note 'zip' $true "zip $zh  exe $eh"
            $d1 = & "$env:ProgramFiles\Windows Defender\MpCmdRun.exe" -Scan -ScanType 3 -File $zip -DisableRemediation 2>&1 | Select-Object -Last 1
            $d2 = & "$env:ProgramFiles\Windows Defender\MpCmdRun.exe" -Scan -ScanType 3 -File "$dist\Unleashing-1.00" -DisableRemediation 2>&1 | Select-Object -Last 1
            Note 'Defender (zip and folder)' (("$d1" -match 'found no threats') -and ("$d2" -match 'found no threats')) "$d1 / $d2"
            # The words to look for are kept outside the project (they would be traces themselves). Pass the tool with -TraceScan
            $traceScan = $TraceScan
            if ($traceScan -and (Test-Path $traceScan)) {
                $hits = & powershell -NoProfile -ExecutionPolicy Bypass -File $traceScan -Folder "$dist\Unleashing-1.00" -Folder2 "$dist\Unleashing-1.00-source"
                $hits | Out-File (Join-Path $OutDir 'trace-scan.txt') -Encoding utf8
                $count = @($hits | Where-Object { $_ -match '^HIT ' }).Count
                Note 'traces in the zip folders' ($count -eq 0) "$count hits (trace-scan.txt)"
            } else { Note 'traces in the zip folders' $false 'the scan tool was not found' }
        } else { Note 'zip' $false 'make-dist did not make the zip (see make-dist.txt)' }
    }
}
Say "failed steps $script:failed" $summary
"== done $(Get-Date)"
exit $(if ($script:failed -eq 0) { 0 } else { 1 })
