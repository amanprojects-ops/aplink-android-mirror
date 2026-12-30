# TriadLink Core

Production-ready **Multi-Device Android Remote Control & Automation System** (`com.amanprojects.triadlink.agent`) for controlling 3 Android phones persistently from a single Windows laptop via **USB, Wi-Fi, Hotspot, Bluetooth, and Internet/Tailscale**.

## Components

| Directory | Stack | Purpose |
|---|---|---|
| [`/desktop-c-app`](./desktop-c-app) | C11, Win32 API, WinSock2, `ws2bth.h` | Lightweight zero-dependency Windows GUI with ADB pipe bridge, TCP `:9090`, Bluetooth RFCOMM, Broadcast mode, and `scrcpy` live screen launcher |
| [`/backend`](./backend) | PHP 8.2+, `PDO` SQLite, RFC 6455 WS | Zero-dependency REST API, persistent agent WebSocket hub (`/ws/agent`), JPEG frame relay (`/ws/stream/:id`), SQLite state/log store |
| [`/web-ui`](./web-ui) | HTML5, Tailwind CSS, Vanilla JS | Dark-mode mission-control dashboard with 3-phone grid, mini previews, and interactive tap/swipe/keyboard modal |
| [`/android-agent`](./android-agent) | Kotlin, Android SDK 26+ | Persistent no-root agent with `ForegroundService`, `BOOT_COMPLETED`, `AccessibilityService`, `MediaProjection`, OkHttp WS auto-reconnect, TCP `:9090`, Bluetooth SPP |

## Quick Start

1. **Start Backend + Web UI**
   ```bat
   cd backend
   start-server.bat
   ```
   Open `http://localhost:8080`.

2. **Configure USB Bridges**
   ```bat
   cd backend
   setup-bridges.bat
   ```

3. **Build & Run Windows C Desktop App**
   ```bat
   cd desktop-c-app
   build.bat
   TriadLinkDesktop.exe
   ```

4. **Build Android Agent**
   Open `android-agent/` in Android Studio and install on each of the 3 phones, then grant Battery Optimization exemption, Accessibility Service, and Screen Capture permission on the one-time setup screen.

5. **Auto Per-File Commit & Tag Script**
   ```bat
   auto-commit-tag.bat v1.0.1 feat feat/my-feature
   ```
   Automatically creates **one separate git commit per changed/untracked file** and attaches an annotated git tag.

## Feature Branches & Tags

- `main` — `v0.1.0-foundation`
- `feat/auto-commit-script` — `v0.2.0-auto-commit-script`
- `feat/desktop-c-app` — `v0.3.0-desktop-c-app`
- `feat/backend` — `v0.4.0-backend`
- `feat/web-ui` — `v0.5.0-web-ui`
- `feat/android-agent` — `v0.6.0-android-agent`
- Release — `v1.0.0`
