@echo off
rem Build the mixer application and its screen tests
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
cmake -S "%ROOT%\src\app" -B "%ROOT%\build\app" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\app" --target Unleashing test_ui test_app test_soak || exit /b 1
endlocal
