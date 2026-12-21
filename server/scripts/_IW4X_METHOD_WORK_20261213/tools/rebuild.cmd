@echo off
setlocal
set ROOT=%~dp0..
call "E:\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build "%ROOT%\build" --config Release
if errorlevel 1 goto fail
python -X utf8 "%ROOT%\tools\merge_host.py" --engine "%ROOT%\engine_319_clean.bin" --host "%ROOT%\build\Release\codol_dedi.exe" --out "%ROOT%\build\bin\codol_dedi.exe"
if errorlevel 1 goto fail
echo BUILD_AND_MERGE_OK
exit /b 0
:fail
echo BUILD_AND_MERGE_FAILED
exit /b 1
