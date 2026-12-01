@echo off
rem mu on Windows: runs ./mu with the py launcher, or the python on PATH
where py >nul 2>nul
if %errorlevel%==0 (py -3 "%~dp0mu" %*) else (python "%~dp0mu" %*)
exit /b %errorlevel%
