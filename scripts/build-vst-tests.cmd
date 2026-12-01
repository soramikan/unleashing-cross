@echo off
rem Build the VST hosting tests and the test plugins. Uses no audio hardware.
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%\tests\vst" -B "%ROOT%\build\vst-tests" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\vst-tests" --target test_vst || exit /b 1
endlocal
