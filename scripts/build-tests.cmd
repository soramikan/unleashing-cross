@echo off
rem Build and run the core tests. They use no audio hardware.
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%" -B "%ROOT%\build\tests" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\tests" || exit /b 1
"%ROOT%\build\tests\test_core.exe"
endlocal
