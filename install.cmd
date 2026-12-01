@echo off
rem Installs beat-lens into the OBS per-machine plugin folder (OBS 28+). Close OBS first.
set ROOT=%~dp0
set DEST=%ProgramData%\obs-studio\plugins\beat-lens
if not exist "%ROOT%build\beat-lens.dll" (echo Build first: build.cmd & exit /b 1)
mkdir "%DEST%\bin\64bit" 2>nul
mkdir "%DEST%\data" 2>nul
copy /y "%ROOT%build\beat-lens.dll" "%DEST%\bin\64bit\" >nul || exit /b 1
xcopy /e /i /y /q "%ROOT%data" "%DEST%\data" >nul || exit /b 1
echo Installed to %DEST%
