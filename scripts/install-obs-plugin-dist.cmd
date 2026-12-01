@echo off
rem Copies the OBS plugin to the folder OBS reads. Needs no administrator rights.
setlocal
tasklist /FI "IMAGENAME eq obs64.exe" 2>nul | find /I "obs64.exe" >nul
if not errorlevel 1 (
  echo OBS is running. Close OBS, then run this again.
  pause
  exit /b 1
)
set "TARGET=%ProgramData%\obs-studio\plugins\unleashing-obs"
xcopy "%~dp0obs-plugin\unleashing-obs" "%TARGET%\" /E /I /Y /Q >nul
if errorlevel 1 (
  echo Could not copy the plugin to %TARGET%
  echo Right-click this file and choose "Run as administrator".
  pause
  exit /b 1
)
echo The OBS plugin is installed: %TARGET%
echo In OBS, add the source named Unleashing.
pause
endlocal
