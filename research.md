/plan Build a complete, production-ready "Multi-Device Android Remote Control & Automation System" named **TriadLink Core** (`com.amanprojects.triadlink.agent`) designed for long-term persistence (set-and-forget until uninstalled) across 3 Android phones controlled from a single Windows laptop via USB, Wi-Fi, Hotspot, Bluetooth, and Internet.

### 1. Project Architecture & Monorepo Structure
Create a clean repository named `triadlink-core` with four main directories:
- `/desktop-c-app`: Native, lightweight Windows Desktop Application written in **C (C11)** using Win32 API (`windows.h`), WinSock2 (`winsock2.h`), Windows Bluetooth API (`ws2bth.h`), and ADB pipe execution (`CreateProcess` / `_popen`).
- `/backend`: Node.js (Express + `ws` WebSocket server + SQLite for device state & logs) acting as the central API & relay bridge.
- `/web-ui`: Modern, dark-mode mission-control Single Page Application (HTML5, Tailwind CSS, Vanilla JS) served by the backend.
- `/android-agent`: Native Android application (Kotlin, Android SDK 26+) designed to run permanently in the background without root.

### 2. Core Functional Requirements

#### A. Native C Desktop Application (`/desktop-c-app`)
- **Zero-Dependency Windows GUI (`triadlink_desktop.c`):**
  - Build a clean native Win32 GUI window with a device list box (showing all connected phones across USB, Wi-Fi, Hotspot, Bluetooth, and Tailscale/Internet IPs), transport status indicators, and quick-action buttons (Home, Back, Recents, Power/Lock, Volume Up/Down, Refresh).
  - Include a custom command input box and a **"Broadcast to All 3 Phones"** checkbox mode.
  - Add a **"Launch Live Screen"** button per device that spawns `scrcpy -s <DEVICE_ID> --window-title "TriadLink - <ID>"` seamlessly.
- **Multi-Transport C Engine:**
  - **ADB Bridge:** Execute hidden `adb` commands without flashing console windows (`CreateProcess` with `CREATE_NO_WINDOW`).
  - **Direct TCP/WebSocket Client (`winsock2.h`):** Connect directly to the `/backend` API or Android TCP socket (port `9090`) over Wi-Fi, Hotspot, or Internet.
  - **Bluetooth RFCOMM Client (`ws2bth.h`):** Implement Windows Bluetooth socket communication to send lightweight JSON/shell commands to the Android agent when Wi-Fi/Internet is unavailable.
- **Build Setup:** Include a `build.bat` script using MinGW (`gcc triadlink_desktop.c -o TriadLinkDesktop.exe -lws2_32 -mwindows`) and a `Makefile`.

#### B. Backend Server (`/backend`)
- **Hybrid REST API & WebSocket Engine:**
  - `GET /api/devices`: Return live list of connected devices (Device ID, Name, Battery %, Active Transport [USB/Wi-Fi/Hotspot/Bluetooth/Internet], IP, Last Seen).
  - `POST /api/device/:id/action`: Send touch/gesture/keyevent JSON payloads (`tap`, `swipe`, `text`, `keyevent`) to a specific phone via WebSocket.
  - `POST /api/device/:id/shell`: Execute ADB/Shizuku shell commands remotely and return stdout/stderr.
  - `POST /api/devices/broadcast`: Send a single command or action to all 3 devices simultaneously.
  - `WS /ws/agent`: Persistent WebSocket endpoint for Android clients with heartbeat ping/pong and auto-state recovery.
  - `WS /ws/stream/:id`: Binary relay for live screen JPEG frames from Android to Web UI.
- **Windows Bridge Script:** Include `setup-bridges.bat` to auto-configure `adb reverse tcp:8080 tcp:8080` for USB devices.

#### C. Web Dashboard UI (`/web-ui`)
- **UI/UX Design:** Dark-mode, mission-control dashboard for **TriadLink Core**.
- **Device Grid:** Cards for all 3 Android phones showing live status badge, battery level, active transport mode, and live mini-screen preview.
- **Interactive Control Modal:** Clicking a phone opens a large live screen view where mouse clicks map to `tap(x,y)`, mouse drags map to `swipe`, and keyboard strokes send text/keyevents in real time.

#### D. Permanent Android Client App (`/android-agent`)
- **App Identity:** Package `com.amanprojects.triadlink.agent`, App Name `Triad Agent`.
- **Persistence ("Never Disconnect" Setup):**
  - Implement a high-priority `ForegroundService` with a persistent notification so Android OS never kills the background process.
  - Register a `BOOT_COMPLETED` BroadcastReceiver to auto-start the service immediately upon phone reboot.
  - Include a one-time setup screen with buttons to request: Ignoring Battery Optimizations, Accessibility Service permission, and Screen Capture (`MediaProjection`) permission.
- **Smart Auto-Reconnect & Multi-Transport:**
  - Use OkHttp WebSocket with exponential backoff auto-reconnect.
  - Support primary URL (Internet/Tailscale/Cloud), fallback local IP (`192.168.x.x` or `localhost:8080` via USB reverse tether), direct TCP socket listener (Port `9090`) for the C Desktop App, and a Bluetooth SPP (RFCOMM) listener for offline shell commands.
- **Execution Engine (No Root Required):**
  - Use Android `AccessibilityService` (`dispatchGesture`) to execute remote taps, swipes, and global actions (Back, Home, Recents).
  - Integrate Shizuku API / local shell execution fallback for running shell commands.

### 3. Execution & Verification Instructions
1. First, create the monorepo structure and `AGENTS.md` documenting build commands for C (MinGW), Node.js, and Android Gradle.
2. Build `/desktop-c-app` first and verify compilation commands in `build.bat` have zero syntax or linker errors (`-lws2_32 -mwindows`).
3. Build `/backend` and `/web-ui`, install dependencies, start the server, and use `/browser` to verify `http://localhost:8080` renders the TriadLink Core dashboard properly.
4. Generate the complete `/android-agent` Kotlin source code, `AndroidManifest.xml`, Accessibility XML config, and Gradle build files ready to compile in Android Studio.
5. Implement full error handling and auto-reconnect logic across all components without leaving `TODO` placeholders.
