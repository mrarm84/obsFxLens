@echo off
rem usage: tests\run.cmd <image> <out prefix> "<settings json>" [seconds] [snapshots]
set ROOT=%~dp0..
set OBSBIN=C:\Program Files\obs-studio\bin\64bit
set PATH=%OBSBIN%;%ROOT%\build;%PATH%
set IN=%~f1
set OUT=%~f2
pushd "%OBSBIN%"
"%ROOT%\build\lens-harness.exe" "%IN%" "%OUT%" "%ROOT%\build\beat-lens.dll" "%ROOT%\data" %3 %4 %5
set RC=%ERRORLEVEL%
popd
exit /b %RC%
