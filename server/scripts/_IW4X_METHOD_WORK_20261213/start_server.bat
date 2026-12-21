@echo off
rem Double-click entry point: start the CODOL dedicated server with dedicated.cfg.
rem Any arguments are forwarded to tools\run_server.ps1, e.g.
rem   start_server.bat -Map mp_killhouse_sh
rem   start_server.bat -Map mp_highrise -IipsCache -Live
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\run_server.ps1" %*
echo.
echo server stopped (exit code %errorlevel%)
pause
