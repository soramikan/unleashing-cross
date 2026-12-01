@echo off
rem Build the engine runner (uses ASIO and WASAPI when it runs)
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%\tools\engine_runner" -B "%ROOT%\build\engine-runner" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\engine-runner" --target engine_runner direct_check || exit /b 1
endlocal
