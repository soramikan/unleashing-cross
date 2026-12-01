@echo off
rem Build and run the core tests with AddressSanitizer.
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%" -B "%ROOT%\build\asan" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUNL_ASAN=ON || exit /b 1
cmake --build "%ROOT%\build\asan" || exit /b 1
for /f "delims=" %%i in ('where cl') do set "CLDIR=%%~dpi"
set "PATH=%CLDIR%;%PATH%"
"%ROOT%\build\asan\test_core.exe"
endlocal
