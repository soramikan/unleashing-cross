@echo off
rem Build the mic relay DLL, the setup exe (with the verified DLL embedded) and the tests, then run the tests.
rem They use no audio hardware and need no administrator.
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%\src\micrelay" -B "%ROOT%\build\micrelay" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\micrelay" || exit /b 1
"%ROOT%\build\micrelay\micrelay-test.exe"
endlocal
