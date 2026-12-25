@powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0check.ps1" %*
@exit /b %errorlevel%
