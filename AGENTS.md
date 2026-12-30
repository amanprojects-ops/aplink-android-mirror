# AGENTS.md — TriadLink Core Build & Architecture Guide

TriadLink Core (`com.amanprojects.triadlink.agent`) is a multi-device Android remote control & automation monorepo controlling 3 Android phones from a single Windows laptop over USB, Wi-Fi, Hotspot, Bluetooth, and Internet/Tailscale.

## Monorepo Layout

- `/desktop-c-app` — Native C11 Win32 desktop controller (Win32 GUI, ADB hidden pipe bridge, WinSock2 TCP client, Bluetooth RFCOMM client, `scrcpy` launcher).
- `/backend` — Pure PHP 8.2+ (zero Composer deps) HTTP + RFC 6455 WebSocket + `PDO` SQLite central relay & REST API server (`http://localhost:8080`).
- `/web-ui` — Dark-mode mission-control SPA (HTML5, Tailwind CSS CDN, Vanilla JS) served by `/backend`.
- `/android-agent` — Native Kotlin Android agent (SDK 26+, `ForegroundService`, `BOOT_COMPLETED`, `AccessibilityService`, `MediaProjection`, OkHttp WebSocket, direct TCP `:9090`, Bluetooth SPP RFCOMM).
- `auto-commit-tag.bat` — Windows script that creates **one separate git commit per file** and creates an annotated git tag.

## Build & Run Commands

### 1. Native C Desktop App (`/desktop-c-app`)
Requires MinGW-w64 GCC (`gcc` in PATH or MSYS2 at `C:\msys64\ucrt64\bin\gcc.exe`).

```bat
cd desktop-c-app
build.bat
```

Direct compile command:
```bat
gcc triadlink_desktop.c -o TriadLinkDesktop.exe -lws2_32 -mwindows
```

### 2. Backend Server (`/backend`)
Requires PHP 8.2+ CLI with `pdo_sqlite` (built into XAMPP at `C:\xampp\php\php.exe`). Zero Composer dependencies required.

```bat
cd backend
start-server.bat
```

Or run directly:
```bat
C:\xampp\php\php.exe backend\server.php
```

USB reverse tether bridge (auto-configures `adb reverse tcp:8080 tcp:8080` and `tcp:9090` forwarding):
```bat
cd backend
setup-bridges.bat
```

### 3. Web UI (`/web-ui`)
Automatically served by the backend at `http://localhost:8080` (no separate bundler step required).

### 4. Android Agent (`/android-agent`)
Open `/android-agent` in Android Studio (AGP 8.5+, Kotlin 1.9.24+, Compile SDK 34, Min SDK 26) or build via Gradle:

```bat
cd android-agent
gradle assembleDebug
```

## Git Workflow Conventions

- **One commit per file**: Never batch multiple files in a single commit. Even if a folder has 4 files, create 4 separate commits.
- **Feature-wise branches**: Each module lives on its own `feat/<module>` branch merged into `main` with `--no-ff`.
- **Feature-wise tags**: Every completed feature branch is tagged with an annotated tag (e.g. `v0.3.0-desktop-c-app`).
- **Auto commit & tag helper**: Run `auto-commit-tag.bat [tag-name] [commit-prefix] [branch-name]`.
