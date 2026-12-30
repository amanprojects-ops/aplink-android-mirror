/*
 * TriadLink Core — Native Zero-Dependency Windows Desktop Controller (C11)
 * Transports: ADB hidden pipes, WinSock2 TCP (:9090) & HTTP (:8080), Bluetooth RFCOMM (ws2bth.h)
 * Build: gcc triadlink_desktop.c -o TriadLinkDesktop.exe -lws2_32 -mwindows
 */

#include "triadlink_transport.h"
#include "triadlink_container.h"

#define IDC_DEVICE_LIST     101
#define IDC_STATUS_BAR      102
#define IDC_BTN_REFRESH     103
#define IDC_BTN_SCRCPY      104
#define IDC_BTN_HOME        105
#define IDC_BTN_BACK        106
#define IDC_BTN_RECENTS     107
#define IDC_BTN_POWER       108
#define IDC_BTN_VOL_UP      109
#define IDC_BTN_VOL_DOWN    110
#define IDC_CMD_INPUT       111
#define IDC_BTN_SEND        112
#define IDC_CHK_BROADCAST   113
#define IDC_CMB_TRANSPORT   114
#define IDC_HOST_INPUT      115
#define IDC_PORT_INPUT      116
#define IDC_LOG_BOX         117
#define IDC_CHK_AUTO_LIVE   118

#define WM_REFRESH_DEVICES  (WM_APP + 1)
#define WM_AUTO_SYNC_DONE   (WM_APP + 2)
#define IDT_AUTO_WATCH      9001

static HWND g_hwnd_main = NULL;
static HWND g_list_devices = NULL;
static HWND g_lbl_status = NULL;
static HWND g_txt_cmd = NULL;
static HWND g_chk_broadcast = NULL;
static HWND g_chk_auto_live = NULL;
static HWND g_cmb_transport = NULL;
static HWND g_txt_host = NULL;
static HWND g_txt_port = NULL;
static HWND g_txt_log = NULL;
static HFONT g_font_ui = NULL;
static HFONT g_font_mono = NULL;
static volatile LONG g_scan_busy = 0;

static TLDevice g_devices[TL_MAX_DEVICES];
static int g_device_count = 0;

static void append_log(const char *msg) {
    if (!g_txt_log) return;
    SYSTEMTIME st;
    GetLocalTime(&st);

    char header[64];
    snprintf(header, sizeof(header), "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);

    int len = GetWindowTextLengthA(g_txt_log);
    if (len > 48000) {
        SetWindowTextA(g_txt_log, "");
        len = 0;
    }

    SendMessageA(g_txt_log, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageA(g_txt_log, EM_REPLACESEL, FALSE, (LPARAM)header);
    SendMessageA(g_txt_log, EM_REPLACESEL, FALSE, (LPARAM)msg);
    SendMessageA(g_txt_log, EM_REPLACESEL, FALSE, (LPARAM)"\r\n");
    SendMessageA(g_txt_log, EM_SCROLLCARET, 0, 0);
}

static void get_api_endpoint(char *host, size_t host_sz, int *port) {
    GetWindowTextA(g_txt_host, host, (int)host_sz);
    tl_trim_right(host);
    if (!host[0]) snprintf(host, host_sz, "%s", TL_DEFAULT_API_HOST);

    char pbuf[16] = {0};
    GetWindowTextA(g_txt_port, pbuf, sizeof(pbuf));
    int p = atoi(pbuf);
    *port = (p > 0 && p <= 65535) ? p : TL_DEFAULT_API_PORT;
}

static void refresh_devices(void) {
    char host[128];
    int port = TL_DEFAULT_API_PORT;
    get_api_endpoint(host, sizeof(host), &port);

    ZeroMemory(g_devices, sizeof(g_devices));
    g_device_count = 0;

    bool backend_ok = false;
    g_device_count = tl_discover_backend_devices(host, port, g_devices, TL_MAX_DEVICES, g_device_count, &backend_ok);
    g_device_count = tl_discover_adb_devices(g_devices, TL_MAX_DEVICES, g_device_count);
    g_device_count = tl_bt_discover(g_devices, TL_MAX_DEVICES, g_device_count);

    SendMessageA(g_list_devices, LB_RESETCONTENT, 0, 0);

    int usb_cnt = 0, wifi_cnt = 0, hs_cnt = 0, bt_cnt = 0, net_cnt = 0;
    for (int i = 0; i < g_device_count; i++) {
        TLDevice *d = &g_devices[i];
        if (_stricmp(d->transport, "USB") == 0) usb_cnt++;
        else if (_stricmp(d->transport, "Wi-Fi") == 0) wifi_cnt++;
        else if (_stricmp(d->transport, "Hotspot") == 0) hs_cnt++;
        else if (_stricmp(d->transport, "Bluetooth") == 0) bt_cnt++;
        else net_cnt++;

        char bat[16];
        if (d->battery >= 0) snprintf(bat, sizeof(bat), "%d%%", d->battery);
        else snprintf(bat, sizeof(bat), "N/A");

        char row[512];
        snprintf(row, sizeof(row), "[%-9s] %-22s | %-20s | Bat:%-4s | %s",
                 d->transport, d->id, d->name, bat, d->ip);
        SendMessageA(g_list_devices, LB_ADDSTRING, 0, (LPARAM)row);
    }

    if (g_device_count > 0) {
        SendMessageA(g_list_devices, LB_SETCURSEL, 0, 0);
    }

    char status[256];
    snprintf(status, sizeof(status),
             "Backend(%s:%d): %s  |  Devices: %d  [USB:%d Wi-Fi:%d Hotspot:%d BT:%d Net:%d]",
             host, port, backend_ok ? "ONLINE" : "OFFLINE",
             g_device_count, usb_cnt, wifi_cnt, hs_cnt, bt_cnt, net_cnt);
    SetWindowTextA(g_lbl_status, status);
    append_log(status);
}

static int get_selected_device_index(void) {
    int idx = (int)SendMessageA(g_list_devices, LB_GETCURSEL, 0, 0);
    if (idx < 0 || idx >= g_device_count) return -1;
    return idx;
}

static int get_selected_transport(void) {
    /* 0=Auto, 1=ADB, 2=Backend HTTP, 3=Direct TCP:9090, 4=Bluetooth RFCOMM */
    int idx = (int)SendMessageA(g_cmb_transport, CB_GETCURSEL, 0, 0);
    return (idx >= 0) ? idx : 0;
}

static void dispatch_shell_to_device(const TLDevice *d, const char *shell_cmd) {
    char host[128];
    int api_port = TL_DEFAULT_API_PORT;
    get_api_endpoint(host, sizeof(host), &api_port);

    char out[TL_OUT_BUF_SIZE];
    char escaped[2048];
    tl_json_escape(shell_cmd, escaped, sizeof(escaped));

    char json[3072];
    snprintf(json, sizeof(json), "{\"type\":\"shell\",\"command\":\"%s\"}", escaped);

    bool is_bt = (_stricmp(d->transport, "Bluetooth") == 0) || tl_is_bt_mac(d->id);
    int mode = get_selected_transport();
    if (mode == 0) {
        if (is_bt) mode = 4;
        else if (_stricmp(d->transport, "USB") == 0) mode = 1;
        else mode = 2;
    } else if (is_bt && mode == 1) {
        /* Never pass a Bluetooth MAC address to adb.exe — route to RFCOMM instead. */
        mode = 4;
        append_log("[INFO] Selected device is Bluetooth; routing to RFCOMM instead of ADB.");
    }

    static char header[TL_OUT_BUF_SIZE + 2560];
    if (mode == 1) {
        char args[2048];
        snprintf(args, sizeof(args), "shell %s", shell_cmd);
        int rc = tl_adb_run(d->id, args, out, sizeof(out));
        const char *display_out = out[0] ? out : (rc == 0 ? "(OK - exit 0)" : "(command failed)");
        snprintf(header, sizeof(header), "[ADB -> %s] %s\r\n%s", d->id, shell_cmd, display_out);
    } else if (mode == 2) {
        char path[256];
        snprintf(path, sizeof(path), "/api/device/%s/shell", d->id);
        tl_http_request(host, api_port, "POST", path, json, out, sizeof(out));
        snprintf(header, sizeof(header), "[HTTP -> %s] %s\r\n%s", d->id, shell_cmd, out);
    } else if (mode == 3) {
        const char *target_ip = (d->ip[0] && strcmp(d->ip, "local-usb") != 0 && strchr(d->ip, ':') == NULL)
                                    ? d->ip : host;
        char ip_only[128];
        snprintf(ip_only, sizeof(ip_only), "%s", target_ip);
        char *colon = strchr(ip_only, ':');
        if (colon) *colon = '\0';
        tl_tcp_send_json(ip_only, TL_DEFAULT_TCP_PORT, json, out, sizeof(out));
        snprintf(header, sizeof(header), "[TCP:%d -> %s] %s\r\n%s", TL_DEFAULT_TCP_PORT, ip_only, shell_cmd, out);
    } else {
        tl_bt_send_json(d->id, json, out, sizeof(out));
        snprintf(header, sizeof(header), "[BT RFCOMM -> %s] %s\r\n%s", d->id, shell_cmd, out);
    }

    tl_trim_right(header);
    append_log(header);
}

static void dispatch_command(const char *shell_cmd) {
    bool broadcast = (SendMessageA(g_chk_broadcast, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (broadcast) {
        char host[128];
        int api_port = TL_DEFAULT_API_PORT;
        get_api_endpoint(host, sizeof(host), &api_port);

        char escaped[2048];
        tl_json_escape(shell_cmd, escaped, sizeof(escaped));
        char json[3072];
        snprintf(json, sizeof(json), "{\"type\":\"shell\",\"command\":\"%s\"}", escaped);

        char out[TL_OUT_BUF_SIZE];
        int rc = tl_http_request(host, api_port, "POST", "/api/devices/broadcast", json, out, sizeof(out));
        if (rc == 0) {
            static char msg[TL_OUT_BUF_SIZE + 2560];
            snprintf(msg, sizeof(msg), "[BROADCAST API] %s\r\n%s", shell_cmd, out);
            append_log(msg);
        }

        if (g_device_count == 0) {
            append_log("[INFO] No local devices listed to broadcast directly.");
            return;
        }
        for (int i = 0; i < g_device_count; i++) {
            dispatch_shell_to_device(&g_devices[i], shell_cmd);
        }
        return;
    }

    int idx = get_selected_device_index();
    if (idx < 0) {
        append_log("[WARN] Select a device from the list first (or enable Broadcast mode).");
        return;
    }
    dispatch_shell_to_device(&g_devices[idx], shell_cmd);
}

typedef struct {
    TLDevice devices[TL_MAX_DEVICES];
    int      count;
} TLScanResult;

static DWORD WINAPI auto_adb_scan_proc(LPVOID lp) {
    (void)lp;
    TLScanResult *res = (TLScanResult *)calloc(1, sizeof(TLScanResult));
    if (res) {
        res->count = tl_discover_adb_devices(res->devices, TL_MAX_DEVICES, 0);
        if (g_hwnd_main && IsWindow(g_hwnd_main)) {
            PostMessageA(g_hwnd_main, WM_AUTO_SYNC_DONE, 0, (LPARAM)res);
        } else {
            free(res);
        }
    }
    InterlockedExchange(&g_scan_busy, 0);
    return 0;
}

static void trigger_auto_adb_scan(void) {
    if (g_chk_auto_live && SendMessageA(g_chk_auto_live, BM_GETCHECK, 0, 0) != BST_CHECKED) {
        return;
    }
    if (InterlockedCompareExchange(&g_scan_busy, 1, 0) != 0) {
        return;
    }
    HANDLE h = CreateThread(NULL, 0, auto_adb_scan_proc, NULL, 0, NULL);
    if (h) {
        CloseHandle(h);
    } else {
        InterlockedExchange(&g_scan_busy, 0);
    }
}

static void launch_selected_scrcpy(void) {
    int idx = get_selected_device_index();
    if (idx < 0) {
        tl_container_ensure_window();
        trigger_auto_adb_scan();
        append_log("[INFO] Opened Live Screen Container; auto-attaching connected debug-mode devices.");
        return;
    }
    const TLDevice *d = &g_devices[idx];
    if (_stricmp(d->transport, "Bluetooth") == 0 || tl_is_bt_mac(d->id)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "[WARN] Cannot mirror Bluetooth device %s. Connect it via USB or Wi-Fi debug mode.", d->id);
        append_log(msg);
        return;
    }
    if (tl_container_attach_device(d)) {
        char msg[512];
        snprintf(msg, sizeof(msg), "[OK] Attached %s (%s) inside Live Screen Container.", d->name, d->id);
        append_log(msg);
    } else {
        append_log("[ERROR] Live Screen Container reached max tile capacity.");
    }
}

static HWND make_ctrl(const char *cls, const char *text, DWORD style,
                      int x, int y, int w, int h, HWND parent, int id, HFONT font) {
    HWND ctrl = CreateWindowExA(
        (strcmp(cls, "EDIT") == 0 || strcmp(cls, "LISTBOX") == 0) ? WS_EX_CLIENTEDGE : 0,
        cls, text, WS_CHILD | WS_VISIBLE | style,
        x, y, w, h, parent, (HMENU)(intptr_t)id, GetModuleHandleA(NULL), NULL
    );
    if (font) SendMessageA(ctrl, WM_SETFONT, (WPARAM)font, TRUE);
    return ctrl;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_font_ui = CreateFontA(16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
            g_font_mono = CreateFontA(15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");

            /* Top bar: Backend host/port + Transport selector + Refresh */
            make_ctrl("STATIC", "Backend Host:", 0, 14, 15, 92, 20, hwnd, 0, g_font_ui);
            g_txt_host = make_ctrl("EDIT", TL_DEFAULT_API_HOST, ES_AUTOHSCROLL, 108, 12, 130, 24, hwnd, IDC_HOST_INPUT, g_font_ui);
            make_ctrl("STATIC", "Port:", 0, 248, 15, 34, 20, hwnd, 0, g_font_ui);
            g_txt_port = make_ctrl("EDIT", "8080", ES_AUTOHSCROLL | ES_NUMBER, 284, 12, 60, 24, hwnd, IDC_PORT_INPUT, g_font_ui);

            make_ctrl("STATIC", "Transport:", 0, 358, 15, 68, 20, hwnd, 0, g_font_ui);
            g_cmb_transport = make_ctrl("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL, 428, 11, 155, 160, hwnd, IDC_CMB_TRANSPORT, g_font_ui);
            SendMessageA(g_cmb_transport, CB_ADDSTRING, 0, (LPARAM)"Auto (Best Available)");
            SendMessageA(g_cmb_transport, CB_ADDSTRING, 0, (LPARAM)"ADB Pipe (USB/Wi-Fi)");
            SendMessageA(g_cmb_transport, CB_ADDSTRING, 0, (LPARAM)"Backend HTTP API");
            SendMessageA(g_cmb_transport, CB_ADDSTRING, 0, (LPARAM)"Direct TCP (:9090)");
            SendMessageA(g_cmb_transport, CB_ADDSTRING, 0, (LPARAM)"Bluetooth RFCOMM");
            SendMessageA(g_cmb_transport, CB_SETCURSEL, 0, 0);

            make_ctrl("BUTTON", "Refresh Devices", BS_PUSHBUTTON, 596, 11, 130, 26, hwnd, IDC_BTN_REFRESH, g_font_ui);
            make_ctrl("BUTTON", "Live Container", BS_PUSHBUTTON, 736, 11, 140, 26, hwnd, IDC_BTN_SCRCPY, g_font_ui);

            /* Device list */
            make_ctrl("STATIC", "Connected Devices (USB / Wi-Fi / Hotspot / Bluetooth / Internet):", 0, 14, 48, 480, 20, hwnd, 0, g_font_ui);
            g_chk_auto_live = make_ctrl("BUTTON", "Auto-launch debug devices in Live Container", BS_AUTOCHECKBOX,
                                        520, 46, 356, 22, hwnd, IDC_CHK_AUTO_LIVE, g_font_ui);
            SendMessageA(g_chk_auto_live, BM_SETCHECK, BST_CHECKED, 0);
            g_list_devices = make_ctrl("LISTBOX", "", LBS_NOTIFY | WS_VSCROLL | LBS_NOINTEGRALHEIGHT,
                                       14, 70, 862, 140, hwnd, IDC_DEVICE_LIST, g_font_mono);

            /* Status bar */
            g_lbl_status = make_ctrl("STATIC", "Initializing TriadLink Core...", SS_LEFT, 14, 216, 862, 20, hwnd, IDC_STATUS_BAR, g_font_ui);

            /* Quick action buttons */
            make_ctrl("BUTTON", "Home",       BS_PUSHBUTTON,  14, 244, 110, 32, hwnd, IDC_BTN_HOME,     g_font_ui);
            make_ctrl("BUTTON", "Back",       BS_PUSHBUTTON, 132, 244, 110, 32, hwnd, IDC_BTN_BACK,     g_font_ui);
            make_ctrl("BUTTON", "Recents",    BS_PUSHBUTTON, 250, 244, 110, 32, hwnd, IDC_BTN_RECENTS,  g_font_ui);
            make_ctrl("BUTTON", "Power/Lock", BS_PUSHBUTTON, 368, 244, 118, 32, hwnd, IDC_BTN_POWER,    g_font_ui);
            make_ctrl("BUTTON", "Vol +",      BS_PUSHBUTTON, 494, 244, 100, 32, hwnd, IDC_BTN_VOL_UP,   g_font_ui);
            make_ctrl("BUTTON", "Vol -",      BS_PUSHBUTTON, 602, 244, 100, 32, hwnd, IDC_BTN_VOL_DOWN, g_font_ui);
            g_chk_broadcast = make_ctrl("BUTTON", "Broadcast to All 3 Phones", BS_AUTOCHECKBOX, 714, 249, 170, 24, hwnd, IDC_CHK_BROADCAST, g_font_ui);

            /* Custom shell command bar */
            make_ctrl("STATIC", "Command:", 0, 14, 290, 72, 20, hwnd, 0, g_font_ui);
            g_txt_cmd = make_ctrl("EDIT", "input keyevent 224", ES_AUTOHSCROLL, 88, 286, 650, 26, hwnd, IDC_CMD_INPUT, g_font_mono);
            make_ctrl("BUTTON", "Send Command", BS_DEFPUSHBUTTON, 748, 285, 128, 28, hwnd, IDC_BTN_SEND, g_font_ui);

            /* Log box */
            make_ctrl("STATIC", "Activity & Output Log:", 0, 14, 322, 200, 20, hwnd, 0, g_font_ui);
            g_txt_log = make_ctrl("EDIT", "", ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
                                  14, 344, 862, 200, hwnd, IDC_LOG_BOX, g_font_mono);

            tl_container_init(hwnd, g_font_ui);
            SetTimer(hwnd, IDT_AUTO_WATCH, 3000, NULL);
            PostMessageA(hwnd, WM_REFRESH_DEVICES, 0, 0);
            trigger_auto_adb_scan();
            return 0;
        }
        case WM_TIMER:
            if (wp == IDT_AUTO_WATCH) {
                trigger_auto_adb_scan();
            }
            return 0;
        case WM_AUTO_SYNC_DONE: {
            TLScanResult *res = (TLScanResult *)lp;
            if (res) {
                if (res->count > 0 || (g_container.hwnd && IsWindowVisible(g_container.hwnd))) {
                    tl_container_sync_adb_devices(res->devices, res->count);
                }
                free(res);
            }
            return 0;
        }
        case WM_TL_CONTAINER_LOG: {
            char *text = (char *)lp;
            if (text) {
                append_log(text);
                free(text);
            }
            return 0;
        }
        case WM_REFRESH_DEVICES:
            refresh_devices();
            return 0;
        case WM_COMMAND: {
            int id = LOWORD(wp);
            switch (id) {
                case IDC_BTN_REFRESH:  refresh_devices(); break;
                case IDC_BTN_SCRCPY:   launch_selected_scrcpy(); break;
                case IDC_BTN_HOME:     dispatch_command("input keyevent 3"); break;
                case IDC_BTN_BACK:     dispatch_command("input keyevent 4"); break;
                case IDC_BTN_RECENTS:  dispatch_command("input keyevent 187"); break;
                case IDC_BTN_POWER:    dispatch_command("input keyevent 26"); break;
                case IDC_BTN_VOL_UP:   dispatch_command("input keyevent 24"); break;
                case IDC_BTN_VOL_DOWN: dispatch_command("input keyevent 25"); break;
                case IDC_BTN_SEND: {
                    char cmd[1024] = {0};
                    GetWindowTextA(g_txt_cmd, cmd, sizeof(cmd));
                    tl_trim_right(cmd);
                    if (cmd[0]) {
                        dispatch_command(cmd);
                    } else {
                        append_log("[WARN] Command box is empty.");
                    }
                    break;
                }
                default: break;
            }
            return 0;
        }
        case WM_DESTROY:
            KillTimer(hwnd, IDT_AUTO_WATCH);
            tl_container_shutdown();
            if (g_font_ui) DeleteObject(g_font_ui);
            if (g_font_mono) DeleteObject(g_font_mono);
            WSACleanup();
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nCmdShow) {
    (void)hPrev;
    (void)lpCmdLine;

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    tl_winsock_init();

    const char *CLASS_NAME = "TriadLinkCoreWindow";
    WNDCLASSEXA wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = CLASS_NAME;

    if (!RegisterClassExA(&wc)) {
        MessageBoxA(NULL, "Failed to register Win32 window class.", "TriadLink Core", MB_ICONERROR);
        return 1;
    }

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc = { 0, 0, 892, 560 };
    AdjustWindowRect(&rc, style, FALSE);

    g_hwnd_main = CreateWindowExA(
        0, CLASS_NAME,
        "TriadLink Core - Multi-Device Android Controller",
        style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, hInst, NULL
    );

    if (!g_hwnd_main) {
        MessageBoxA(NULL, "Failed to create main window.", "TriadLink Core", MB_ICONERROR);
        return 1;
    }

    ShowWindow(g_hwnd_main, nCmdShow);
    UpdateWindow(g_hwnd_main);

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    CoUninitialize();
    return (int)msg.wParam;
}
