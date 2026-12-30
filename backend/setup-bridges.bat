@echo off
setlocal EnableExtensions EnableDelayedExpansion

echo ============================================================================
echo  TriadLink Core - USB ADB Reverse/Forward Bridge Setup
echo ============================================================================

set "ADB_BIN=adb"
where adb >nul 2>&1
if errorlevel 1 (
    if exist "%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe" (
        set "ADB_BIN=%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe"
    ) else (
        echo [ERROR] adb.exe not found in PATH or %LOCALAPPDATA%\Android\Sdk\platform-tools.
        exit /b 1
    )
)

echo [INFO] Using ADB: %ADB_BIN%
"%ADB_BIN%" start-server >nul 2>&1

set /a COUNT=0
for /f "skip=1 tokens=1,2" %%A in ('"%ADB_BIN%" devices') do (
    if "%%B"=="device" (
        set /a COUNT+=1
        echo.
        echo [DEVICE !COUNT!] Configuring bridges for %%A...
        "%ADB_BIN%" -s "%%A" reverse tcp:8080 tcp:8080
        if errorlevel 1 (
            echo   [WARN] Failed to set adb reverse tcp:8080 for %%A
        ) else (
            echo   [OK] Reverse tether active: phone:8080 -^> laptop:8080
        )
        "%ADB_BIN%" -s "%%A" forward tcp:9090 tcp:9090 >nul 2>&1
        if not errorlevel 1 (
            echo   [OK] Forward bridge active: laptop:9090 -^> phone:9090
        )
    )
)

echo.
if %COUNT%==0 (
    echo [INFO] No authorized ADB devices currently connected.
    echo        Connect your Android phone(s) via USB with USB Debugging enabled and re-run.
) else (
    echo [DONE] Configured USB bridges for %COUNT% device(s).
)

exit /b 0
