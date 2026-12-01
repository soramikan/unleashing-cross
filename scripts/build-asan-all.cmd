@echo off
rem Builds every test with AddressSanitizer in folders of their own, so the usual build folders stay as they are:
rem   build\asan      test_core
rem   build\asan-app  test_ui and test_app
rem   build\asan-vst  test_vst (and its test plugins)
rem It only builds. scripts\run-asan-tests.ps1 runs the tests.
rem Usage: build-asan-all.cmd <log file>   (run it at low priority, for example through Start-Process with BelowNormal)
setlocal
set "LOG=%~1"
if "%LOG%"=="" set "LOG=%~dp0..\build\asan-build.log"
rem env.cmd starts a helper (vctip) that keeps its output handle open, so its output must not go to the log
call "%~dp0env.cmd" > nul 2>&1
set "ROOT=%~dp0.."
set "CXXF=/DWIN32 /D_WINDOWS /GR /EHsc /fsanitize=address"
set "CF=/DWIN32 /D_WINDOWS /fsanitize=address"
echo == test_core > "%LOG%"
if not exist "%ROOT%\build\asan\build.ninja" cmake -S "%ROOT%" -B "%ROOT%\build\asan" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUNL_ASAN=ON >> "%LOG%" 2>&1 || exit /b 1
cmake --build "%ROOT%\build\asan" -j 2 >> "%LOG%" 2>&1 || exit /b 1
echo == test_ui and test_app >> "%LOG%"
if not exist "%ROOT%\build\asan-app\build.ninja" cmake -S "%ROOT%\src\app" -B "%ROOT%\build\asan-app" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_CXX_FLAGS=%CXXF%" "-DCMAKE_C_FLAGS=%CF%" >> "%LOG%" 2>&1 || exit /b 2
cmake --build "%ROOT%\build\asan-app" --target test_ui test_app -j 2 >> "%LOG%" 2>&1 || exit /b 2
echo == test_vst >> "%LOG%"
if not exist "%ROOT%\build\asan-vst\build.ninja" cmake -S "%ROOT%\tests\vst" -B "%ROOT%\build\asan-vst" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo "-DCMAKE_CXX_FLAGS=%CXXF%" "-DCMAKE_C_FLAGS=%CF%" >> "%LOG%" 2>&1 || exit /b 3
cmake --build "%ROOT%\build\asan-vst" --target test_vst -j 2 >> "%LOG%" 2>&1 || exit /b 3
echo == done >> "%LOG%"
endlocal
