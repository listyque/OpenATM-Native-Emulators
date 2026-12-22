@echo off
setlocal
cd /d "%~dp0" || exit /b 1
where python.exe >nul 2>nul || goto failed
python -B build-windows.py %*
if errorlevel 1 goto failed
echo Ready in downloads
if not defined OPENATM_BATCH pause
exit /b 0
:failed
echo Build failed. See BUILD.md for WSL, Zig and Python requirements.
if not defined OPENATM_BATCH pause
exit /b 1
