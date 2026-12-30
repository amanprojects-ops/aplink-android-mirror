@echo off
setlocal EnableExtensions

echo [TriadLink Core] Starting pure PHP backend server...

set "PHP_BIN=php"
where php >nul 2>&1
if errorlevel 1 (
    if exist "C:\xampp\php\php.exe" (
        set "PHP_BIN=C:\xampp\php\php.exe"
    ) else (
        echo [ERROR] PHP CLI not found in PATH or C:\xampp\php\php.exe.
        exit /b 1
    )
)

pushd "%~dp0" >nul
"%PHP_BIN%" -d memory_limit=256M server.php
set "RC=%ERRORLEVEL%"
popd >nul
exit /b %RC%
