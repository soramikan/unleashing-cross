@echo off
rem Build the JUCE + ASIO probe
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%\probes\asio" -B "%ROOT%\build\asio-probe" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\asio-probe" --target asio_probe || exit /b 1
endlocal
