@echo off
setlocal EnableExtensions

echo [TriadLink Core] Building native C Desktop App...

set "GCC_BIN=gcc"
where gcc >nul 2>&1
if errorlevel 1 (
    if exist "C:\msys64\ucrt64\bin\gcc.exe" (
        set "GCC_BIN=C:\msys64\ucrt64\bin\gcc.exe"
        set "PATH=C:\msys64\ucrt64\bin;%PATH%"
    ) else if exist "C:\msys64\mingw64\bin\gcc.exe" (
        set "GCC_BIN=C:\msys64\mingw64\bin\gcc.exe"
        set "PATH=C:\msys64\mingw64\bin;%PATH%"
    ) else if exist "C:\MinGW\bin\gcc.exe" (
        set "GCC_BIN=C:\MinGW\bin\gcc.exe"
        set "PATH=C:\MinGW\bin;%PATH%"
    ) else (
        echo [ERROR] MinGW GCC not found in PATH or standard MSYS2/MinGW directories.
        exit /b 1
    )
)

pushd "%~dp0" >nul
"%GCC_BIN%" -std=c11 -Wall -Wextra triadlink_desktop.c -o TriadLinkDesktop.exe -lws2_32 -lole32 -lwindowscodecs -luuid -lgdi32 -mwindows
if errorlevel 1 (
    echo [ERROR] Compilation failed.
    popd >nul
    exit /b 1
)

echo [OK] Build succeeded: TriadLinkDesktop.exe
popd >nul
exit /b 0
