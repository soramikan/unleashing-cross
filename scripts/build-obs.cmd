@echo off
rem Build the OBS plugin against the libobs 32.0.0 headers (the oldest OBS it supports, spec 8.3), and its tests. Uses no audio hardware.
setlocal
call "%~dp0env.cmd"
set "ROOT=%~dp0.."
set "IMP=%ROOT%\build\obs-import"
if not exist "%IMP%\obs.lib" (
  mkdir "%IMP%" 2>nul
  dumpbin /nologo /exports "C:\Program Files\obs-studio\bin\64bit\obs.dll" > "%IMP%\exports.txt" || exit /b 1
  powershell -NoProfile -Command "$l = Get-Content '%IMP%\exports.txt'; $o = @('LIBRARY obs','EXPORTS'); foreach ($x in $l) { if ($x -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)') { $o += '  ' + $Matches[1] } }; Set-Content -Path '%IMP%\obs.def' -Value $o -Encoding ascii" || exit /b 1
  lib /nologo /def:"%IMP%\obs.def" /machine:x64 /out:"%IMP%\obs.lib" || exit /b 1
)
cmake -S "%ROOT%\tests\obs" -B "%ROOT%\build\obs" -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build "%ROOT%\build\obs" || exit /b 1
endlocal
