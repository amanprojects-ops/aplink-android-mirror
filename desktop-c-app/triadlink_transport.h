#ifndef TRIADLINK_TRANSPORT_H
#define TRIADLINK_TRANSPORT_H

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <ws2bth.h>
#include <bthdef.h>

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TL_MAX_DEVICES       16
#define TL_MAX_ID_LEN        128
#define TL_MAX_NAME_LEN      128
#define TL_MAX_TRANSPORT_LEN 32
#define TL_MAX_IP_LEN        64
#define TL_OUT_BUF_SIZE      16384
#define TL_DEFAULT_API_HOST  "127.0.0.1"
#define TL_DEFAULT_API_PORT  8080
#define TL_DEFAULT_TCP_PORT  9090

/* Standard Bluetooth SPP (Serial Port Profile) UUID */
static const GUID TL_SPP_UUID = {
    0x00001101, 0x0000, 0x1000,
    { 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB }
};

typedef struct {
    char id[TL_MAX_ID_LEN];
    char name[TL_MAX_NAME_LEN];
    char transport[TL_MAX_TRANSPORT_LEN];
    char ip[TL_MAX_IP_LEN];
    int  battery;
    bool online;
} TLDevice;

static inline void tl_trim_right(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' ||
                       s[len - 1] == ' '  || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
}

static inline bool tl_file_exists(const char *path) {
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static inline void tl_resolve_tool_path(const char *tool_name, const char *fallback_rel_localappdata, char *out, size_t out_sz) {
    DWORD found = SearchPathA(NULL, tool_name, NULL, (DWORD)out_sz, out, NULL);
    if (found > 0 && found < out_sz) {
        return;
    }
    if (fallback_rel_localappdata && fallback_rel_localappdata[0]) {
        char local_app[MAX_PATH] = {0};
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", local_app, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            char candidate[MAX_PATH * 2] = {0};
            snprintf(candidate, sizeof(candidate), "%s\\%s", local_app, fallback_rel_localappdata);
            if (tl_file_exists(candidate)) {
                snprintf(out, out_sz, "%s", candidate);
                return;
            }
        }
    }
    snprintf(out, out_sz, "%s", tool_name);
}

static inline void tl_json_escape(const char *src, char *dst, size_t dst_sz) {
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 2 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\\' || c == '"') {
            if (j + 3 >= dst_sz) break;
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c == '\n') {
            if (j + 3 >= dst_sz) break;
            dst[j++] = '\\';
            dst[j++] = 'n';
        } else if (c == '\r') {
            if (j + 3 >= dst_sz) break;
            dst[j++] = '\\';
            dst[j++] = 'r';
        } else if (c == '\t') {
            if (j + 3 >= dst_sz) break;
            dst[j++] = '\\';
            dst[j++] = 't';
        } else if (c >= 0x20) {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static inline int tl_winsock_init(void) {
    static bool initialized = false;
    if (initialized) return 0;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return -1;
    }
    initialized = true;
    return 0;
}

/* Hidden CreateProcess execution with stdout/stderr pipe capture (no flashing console). */
static inline int tl_exec_hidden(const char *cmd_line, char *out_buf, size_t out_sz, DWORD timeout_ms) {
    if (!out_buf || out_sz == 0) return -1;
    out_buf[0] = '\0';

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        snprintf(out_buf, out_sz, "[ERROR] CreatePipe failed (%lu)", GetLastError());
        return -1;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = NULL;

    char mutable_cmd[4096];
    snprintf(mutable_cmd, sizeof(mutable_cmd), "%s", cmd_line);

    BOOL ok = CreateProcessA(
        NULL,
        mutable_cmd,
        NULL,
        NULL,
        TRUE,
        CREATE_NO_WINDOW,
        NULL,
        NULL,
        &si,
        &pi
    );

    CloseHandle(write_pipe);

    if (!ok) {
        DWORD err = GetLastError();
        CloseHandle(read_pipe);
        snprintf(out_buf, out_sz, "[ERROR] Failed to launch process (%lu): %s", err, cmd_line);
        return -1;
    }

    size_t total = 0;
    DWORD bytes_read = 0;
    DWORD start_tick = GetTickCount();

    while (total + 1 < out_sz) {
        DWORD avail = 0;
        if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL)) {
            break;
        }
        if (avail > 0) {
            DWORD to_read = (DWORD)(out_sz - 1 - total);
            if (avail < to_read) to_read = avail;
            if (!ReadFile(read_pipe, out_buf + total, to_read, &bytes_read, NULL) || bytes_read == 0) {
                break;
            }
            total += bytes_read;
        } else {
            DWORD wait_rc = WaitForSingleObject(pi.hProcess, 50);
            if (wait_rc == WAIT_OBJECT_0) {
                while (total + 1 < out_sz &&
                       ReadFile(read_pipe, out_buf + total, (DWORD)(out_sz - 1 - total), &bytes_read, NULL) &&
                       bytes_read > 0) {
                    total += bytes_read;
                }
                break;
            }
            if ((GetTickCount() - start_tick) > timeout_ms) {
                TerminateProcess(pi.hProcess, 1);
                snprintf(out_buf + total, out_sz - total, "\r\n[TIMEOUT] Process exceeded %lu ms.", timeout_ms);
                total = strlen(out_buf);
                break;
            }
        }
    }

    out_buf[total] = '\0';
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(read_pipe);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)exit_code;
}

static inline bool tl_is_bt_mac(const char *s) {
    if (!s) return false;
    size_t len = strlen(s);
    if (len != 17) return false;
    char sep = s[2];
    if (sep != ':' && sep != '-') return false;
    for (int i = 0; i < 17; i++) {
        if (i == 2 || i == 5 || i == 8 || i == 11 || i == 14) {
            if (s[i] != sep) return false;
        } else {
            if (!isxdigit((unsigned char)s[i])) return false;
        }
    }
    return true;
}

static inline bool tl_find_scrcpy_path(char *out, size_t out_sz) {
    DWORD found = SearchPathA(NULL, "scrcpy.exe", NULL, (DWORD)out_sz, out, NULL);
    if (found > 0 && found < out_sz) {
        return true;
    }

    char exe_dir[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameA(NULL, exe_dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        char *slash = strrchr(exe_dir, '\\');
        if (slash) {
            *slash = '\0';
            char candidate[MAX_PATH * 2];
            snprintf(candidate, sizeof(candidate), "%s\\scrcpy.exe", exe_dir);
            if (tl_file_exists(candidate)) {
                snprintf(out, out_sz, "%s", candidate);
                return true;
            }
            snprintf(candidate, sizeof(candidate), "%s\\scrcpy\\scrcpy.exe", exe_dir);
            if (tl_file_exists(candidate)) {
                snprintf(out, out_sz, "%s", candidate);
                return true;
            }
        }
    }

    const char *fixed_paths[] = {
        "C:\\scrcpy\\scrcpy.exe",
        "C:\\Program Files\\scrcpy\\scrcpy.exe",
        "C:\\tools\\scrcpy\\scrcpy.exe"
    };
    for (size_t i = 0; i < sizeof(fixed_paths) / sizeof(fixed_paths[0]); i++) {
        if (tl_file_exists(fixed_paths[i])) {
            snprintf(out, out_sz, "%s", fixed_paths[i]);
            return true;
        }
    }

    char local_app[MAX_PATH] = {0};
    if (GetEnvironmentVariableA("LOCALAPPDATA", local_app, MAX_PATH) > 0) {
        char candidate[MAX_PATH * 2];
        snprintf(candidate, sizeof(candidate), "%s\\scrcpy\\scrcpy.exe", local_app);
        if (tl_file_exists(candidate)) {
            snprintf(out, out_sz, "%s", candidate);
            return true;
        }
    }

    out[0] = '\0';
    return false;
}

static inline int tl_adb_run(const char *device_id, const char *adb_args, char *out_buf, size_t out_sz) {
    if (device_id && tl_is_bt_mac(device_id)) {
        snprintf(out_buf, out_sz, "[ERROR] Refused to send Bluetooth MAC (%s) to ADB. Bluetooth devices use RFCOMM transport.", device_id);
        return -1;
    }

    char adb_path[MAX_PATH];
    tl_resolve_tool_path("adb.exe", "Android\\Sdk\\platform-tools\\adb.exe", adb_path, sizeof(adb_path));

    char cmd[4096];
    if (device_id && device_id[0]) {
        snprintf(cmd, sizeof(cmd), "\"%s\" -s \"%s\" %s", adb_path, device_id, adb_args);
    } else {
        snprintf(cmd, sizeof(cmd), "\"%s\" %s", adb_path, adb_args);
    }
    return tl_exec_hidden(cmd, out_buf, out_sz, 12000);
}

/* Binary-safe hidden process execution (e.g., for `adb exec-out screencap -p`). */
static inline unsigned char *tl_exec_hidden_binary(const char *cmd_line, size_t *out_len, DWORD timeout_ms) {
    if (out_len) *out_len = 0;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return NULL;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = NULL;
    si.hStdInput = NULL;

    char mutable_cmd[2048];
    snprintf(mutable_cmd, sizeof(mutable_cmd), "%s", cmd_line);

    BOOL ok = CreateProcessA(NULL, mutable_cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(write_pipe);
    if (!ok) {
        CloseHandle(read_pipe);
        return NULL;
    }

    size_t cap = 262144; /* 256 KB initial */
    size_t len = 0;
    unsigned char *buf = (unsigned char *)malloc(cap);
    if (!buf) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(read_pipe);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return NULL;
    }

    DWORD start_tick = GetTickCount();
    const size_t max_bytes = 8 * 1024 * 1024; /* 8 MB cap per frame */
    while (len < max_bytes) {
        DWORD avail = 0;
        if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL)) {
            break;
        }
        if (avail > 0) {
            if (len + avail + 1 > cap) {
                size_t new_cap = cap * 2;
                while (new_cap < len + avail + 1) new_cap *= 2;
                if (new_cap > max_bytes) new_cap = max_bytes;
                unsigned char *tmp = (unsigned char *)realloc(buf, new_cap);
                if (!tmp) break;
                buf = tmp;
                cap = new_cap;
            }
            DWORD to_read = avail;
            if (len + to_read > cap) to_read = (DWORD)(cap - len);
            DWORD got = 0;
            if (!ReadFile(read_pipe, buf + len, to_read, &got, NULL) || got == 0) {
                break;
            }
            len += got;
        } else {
            DWORD wait_rc = WaitForSingleObject(pi.hProcess, 25);
            if (wait_rc == WAIT_OBJECT_0) {
                while (len < max_bytes) {
                    if (len + 65536 > cap) {
                        size_t new_cap = cap * 2;
                        if (new_cap > max_bytes) new_cap = max_bytes;
                        if (new_cap <= cap) break;
                        unsigned char *tmp = (unsigned char *)realloc(buf, new_cap);
                        if (!tmp) break;
                        buf = tmp;
                        cap = new_cap;
                    }
                    DWORD got = 0;
                    if (!ReadFile(read_pipe, buf + len, (DWORD)(cap - len), &got, NULL) || got == 0) {
                        break;
                    }
                    len += got;
                }
                break;
            }
            if ((GetTickCount() - start_tick) > timeout_ms) {
                TerminateProcess(pi.hProcess, 1);
                break;
            }
        }
    }

    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(read_pipe);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (exit_code != 0 || len < 8) {
        free(buf);
        return NULL;
    }

    if (out_len) *out_len = len;
    return buf;
}

static inline bool tl_adb_get_wm_size(const char *device_id, int *out_w, int *out_h) {
    char buf[512];
    if (tl_adb_run(device_id, "shell wm size", buf, sizeof(buf)) != 0) {
        return false;
    }
    const char *p = strstr(buf, "Override size:");
    if (!p) p = strstr(buf, "Physical size:");
    if (!p) return false;
    int w = 0, h = 0;
    if (sscanf(p, "%*[^0-9]%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
        *out_w = w;
        *out_h = h;
        return true;
    }
    return false;
}

static inline int tl_launch_scrcpy(const char *device_id, char *out_buf, size_t out_sz) {
    if (tl_is_bt_mac(device_id)) {
        snprintf(out_buf, out_sz, "[ERROR] Live screen requires USB or Wi-Fi ADB debugging (not Bluetooth MAC %s).", device_id);
        return -1;
    }

    char scrcpy_path[MAX_PATH];
    if (!tl_find_scrcpy_path(scrcpy_path, sizeof(scrcpy_path))) {
        snprintf(out_buf, out_sz, "[INFO] scrcpy.exe not installed; using built-in Live Screen Container for %s.", device_id);
        return -2; /* Caller should open built-in container mirror */
    }

    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "\"%s\" -s \"%s\" --window-title \"TriadLink - %s\"",
             scrcpy_path, device_id, device_id);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOW;

    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
        DWORD err = GetLastError();
        snprintf(out_buf, out_sz, "[ERROR] Unable to launch scrcpy (%lu). Falling back to built-in mirror.", err);
        return -1;
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    snprintf(out_buf, out_sz, "[OK] Launched live screen: scrcpy -s %s", device_id);
    return 0;
}

static inline SOCKET tl_tcp_connect_timeout(const char *host, int port, int timeout_ms) {
    if (tl_winsock_init() != 0) return INVALID_SOCKET;

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        return INVALID_SOCKET;
    }

    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        return INVALID_SOCKET;
    }

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    int rc = connect(s, res->ai_addr, (int)res->ai_addrlen);
    freeaddrinfo(res);

    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        fd_set write_set;
        FD_ZERO(&write_set);
        FD_SET(s, &write_set);
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        rc = select(0, NULL, &write_set, NULL, &tv);
        if (rc <= 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        int so_err = 0;
        int so_len = sizeof(so_err);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len) != 0 || so_err != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    }

    nonblock = 0;
    ioctlsocket(s, FIONBIO, &nonblock);

    DWORD rw_timeout = (DWORD)timeout_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&rw_timeout, sizeof(rw_timeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&rw_timeout, sizeof(rw_timeout));
    return s;
}

static inline int tl_tcp_send_json(const char *host, int port, const char *json_payload, char *out_buf, size_t out_sz) {
    SOCKET s = tl_tcp_connect_timeout(host, port, 3000);
    if (s == INVALID_SOCKET) {
        snprintf(out_buf, out_sz, "[TCP ERROR] Cannot connect to %s:%d", host, port);
        return -1;
    }

    char frame[4096];
    int len = snprintf(frame, sizeof(frame), "%s\n", json_payload);
    if (len < 0 || send(s, frame, len, 0) == SOCKET_ERROR) {
        closesocket(s);
        snprintf(out_buf, out_sz, "[TCP ERROR] Send failed to %s:%d", host, port);
        return -1;
    }

    int n = recv(s, out_buf, (int)(out_sz - 1), 0);
    closesocket(s);
    if (n > 0) {
        out_buf[n] = '\0';
        return 0;
    }
    snprintf(out_buf, out_sz, "[TCP OK] Sent payload to %s:%d (no response body)", host, port);
    return 0;
}

static inline int tl_http_request(const char *host, int port, const char *method, const char *path,
                                  const char *json_body, char *out_buf, size_t out_sz) {
    SOCKET s = tl_tcp_connect_timeout(host, port, 3000);
    if (s == INVALID_SOCKET) {
        snprintf(out_buf, out_sz, "[HTTP ERROR] Backend unreachable at http://%s:%d%s", host, port, path);
        return -1;
    }

    const char *body = json_body ? json_body : "";
    int body_len = (int)strlen(body);

    char req[8192];
    int req_len;
    if (body_len > 0) {
        req_len = snprintf(req, sizeof(req),
            "%s %s HTTP/1.1\r\n"
            "Host: %s:%d\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: %d\r\n"
            "Connection: close\r\n\r\n%s",
            method, path, host, port, body_len, body);
    } else {
        req_len = snprintf(req, sizeof(req),
            "%s %s HTTP/1.1\r\n"
            "Host: %s:%d\r\n"
            "Connection: close\r\n\r\n",
            method, path, host, port);
    }

    if (req_len < 0 || send(s, req, req_len, 0) == SOCKET_ERROR) {
        closesocket(s);
        snprintf(out_buf, out_sz, "[HTTP ERROR] Failed sending request to %s:%d", host, port);
        return -1;
    }

    size_t total = 0;
    int n;
    while (total + 1 < out_sz && (n = recv(s, out_buf + total, (int)(out_sz - 1 - total), 0)) > 0) {
        total += (size_t)n;
    }
    out_buf[total] = '\0';
    closesocket(s);

    char *body_start = strstr(out_buf, "\r\n\r\n");
    if (body_start) {
        body_start += 4;
        memmove(out_buf, body_start, strlen(body_start) + 1);
    }
    return 0;
}

static inline bool tl_parse_bt_mac(const char *mac_str, BTH_ADDR *out_addr) {
    unsigned int b[6] = {0};
    if (sscanf(mac_str, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6 &&
        sscanf(mac_str, "%2x-%2x-%2x-%2x-%2x-%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    BTH_ADDR addr = 0;
    for (int i = 0; i < 6; i++) {
        addr = (addr << 8) | (BTH_ADDR)(b[i] & 0xFF);
    }
    *out_addr = addr;
    return true;
}

/* Discover paired/nearby Bluetooth devices via WinSock2 ws2bth lookup. */
static inline int tl_bt_discover(TLDevice *devices, int max_devices, int existing_count) {
    if (tl_winsock_init() != 0) return existing_count;

    WSAQUERYSETA qs;
    ZeroMemory(&qs, sizeof(qs));
    qs.dwSize = sizeof(qs);
    qs.dwNameSpace = NS_BTH;

    HANDLE lookup = NULL;
    DWORD flags = LUP_CONTAINERS | LUP_RETURN_NAME | LUP_RETURN_ADDR;
    if (WSALookupServiceBeginA(&qs, flags, &lookup) != 0) {
        return existing_count;
    }

    BYTE buffer[4096];
    int count = existing_count;
    while (count < max_devices) {
        DWORD buf_len = sizeof(buffer);
        WSAQUERYSETA *res = (WSAQUERYSETA *)buffer;
        if (WSALookupServiceNextA(lookup, flags, &buf_len, res) != 0) {
            break;
        }
        if (res->lpcsaBuffer && res->lpcsaBuffer->RemoteAddr.lpSockaddr) {
            SOCKADDR_BTH *bt = (SOCKADDR_BTH *)res->lpcsaBuffer->RemoteAddr.lpSockaddr;
            BTH_ADDR a = bt->btAddr;
            char mac[32];
            snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X",
                     (unsigned)((a >> 40) & 0xFF), (unsigned)((a >> 32) & 0xFF),
                     (unsigned)((a >> 24) & 0xFF), (unsigned)((a >> 16) & 0xFF),
                     (unsigned)((a >> 8)  & 0xFF), (unsigned)(a & 0xFF));

            bool dup = false;
            for (int i = 0; i < count; i++) {
                if (_stricmp(devices[i].id, mac) == 0) { dup = true; break; }
            }
            if (!dup) {
                TLDevice *d = &devices[count++];
                ZeroMemory(d, sizeof(*d));
                snprintf(d->id, sizeof(d->id), "%s", mac);
                snprintf(d->name, sizeof(d->name), "%s",
                         (res->lpszServiceInstanceName && res->lpszServiceInstanceName[0])
                             ? res->lpszServiceInstanceName : "BT Android Device");
                snprintf(d->transport, sizeof(d->transport), "Bluetooth");
                snprintf(d->ip, sizeof(d->ip), "%s", mac);
                d->battery = -1;
                d->online = true;
            }
        }
    }

    WSALookupServiceEnd(lookup);
    return count;
}

/* Send JSON/shell command over Bluetooth RFCOMM SPP socket (ws2bth.h). */
static inline int tl_bt_send_json(const char *bt_mac, const char *json_payload, char *out_buf, size_t out_sz) {
    if (tl_winsock_init() != 0) {
        snprintf(out_buf, out_sz, "[BT ERROR] Winsock initialization failed.");
        return -1;
    }

    BTH_ADDR addr = 0;
    if (!tl_parse_bt_mac(bt_mac, &addr)) {
        snprintf(out_buf, out_sz, "[BT ERROR] Invalid Bluetooth MAC address: %s (expected XX:XX:XX:XX:XX:XX)", bt_mac);
        return -1;
    }

    SOCKET s = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) {
        snprintf(out_buf, out_sz, "[BT ERROR] RFCOMM socket() failed (%d). Check Bluetooth adapter.", WSAGetLastError());
        return -1;
    }

    DWORD timeout_ms = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout_ms, sizeof(timeout_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout_ms, sizeof(timeout_ms));

    SOCKADDR_BTH sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.addressFamily = AF_BTH;
    sa.btAddr = addr;
    sa.serviceClassId = TL_SPP_UUID;
    sa.port = 0;

    if (connect(s, (SOCKADDR *)&sa, sizeof(sa)) == SOCKET_ERROR) {
        int err = WSAGetLastError();
        closesocket(s);
        snprintf(out_buf, out_sz, "[BT ERROR] RFCOMM connect to %s failed (%d).", bt_mac, err);
        return -1;
    }

    char frame[4096];
    int len = snprintf(frame, sizeof(frame), "%s\n", json_payload);
    if (len < 0 || send(s, frame, len, 0) == SOCKET_ERROR) {
        int err = WSAGetLastError();
        closesocket(s);
        snprintf(out_buf, out_sz, "[BT ERROR] RFCOMM send failed (%d).", err);
        return -1;
    }

    int n = recv(s, out_buf, (int)(out_sz - 1), 0);
    closesocket(s);
    if (n > 0) {
        out_buf[n] = '\0';
        return 0;
    }
    snprintf(out_buf, out_sz, "[BT OK] Sent RFCOMM command to %s.", bt_mac);
    return 0;
}

/* Lightweight JSON string field extractor for backend GET /api/devices output. */
static inline bool tl_json_extract_str(const char *obj, const char *key, char *out, size_t out_sz) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(obj, pattern);
    if (!p) return false;
    p = strchr(p + strlen(pattern), ':');
    if (!p) return false;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz) {
        if (*p == '\\' && *(p + 1)) p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return true;
}

static inline int tl_json_extract_int(const char *obj, const char *key, int fallback) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(obj, pattern);
    if (!p) return fallback;
    p = strchr(p + strlen(pattern), ':');
    if (!p) return fallback;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '-' || isdigit((unsigned char)*p)) {
        return atoi(p);
    }
    return fallback;
}

/* Parse devices from `adb devices -l`. */
static inline int tl_discover_adb_devices(TLDevice *devices, int max_devices, int existing_count) {
    char buf[TL_OUT_BUF_SIZE];
    int rc = tl_adb_run(NULL, "devices -l", buf, sizeof(buf));
    if (rc != 0) return existing_count;

    int count = existing_count;
    char *line = strtok(buf, "\r\n");
    while (line && count < max_devices) {
        if (strncmp(line, "List of devices", 15) == 0 || line[0] == '\0') {
            line = strtok(NULL, "\r\n");
            continue;
        }
        char serial[TL_MAX_ID_LEN] = {0};
        char state[32] = {0};
        if (sscanf(line, "%127s %31s", serial, state) == 2 &&
            strcmp(state, "device") == 0 &&
            !tl_is_bt_mac(serial)) {
            bool dup = false;
            for (int i = 0; i < count; i++) {
                if (strcmp(devices[i].id, serial) == 0) { dup = true; break; }
            }
            if (!dup) {
                TLDevice *d = &devices[count++];
                ZeroMemory(d, sizeof(*d));
                snprintf(d->id, sizeof(d->id), "%s", serial);
                const char *model_tag = strstr(line, "model:");
                if (model_tag) {
                    sscanf(model_tag + 6, "%127s", d->name);
                } else {
                    snprintf(d->name, sizeof(d->name), "%s", serial);
                }
                if (strchr(serial, ':') != NULL) {
                    if (strncmp(serial, "100.", 4) == 0) {
                        snprintf(d->transport, sizeof(d->transport), "Internet");
                    } else if (strncmp(serial, "192.168.43.", 11) == 0 ||
                               strncmp(serial, "192.168.137.", 12) == 0) {
                        snprintf(d->transport, sizeof(d->transport), "Hotspot");
                    } else {
                        snprintf(d->transport, sizeof(d->transport), "Wi-Fi");
                    }
                    snprintf(d->ip, sizeof(d->ip), "%.63s", serial);
                } else {
                    snprintf(d->transport, sizeof(d->transport), "USB");
                    snprintf(d->ip, sizeof(d->ip), "local-usb");
                }
                d->battery = -1;
                d->online = true;
            }
        }
        line = strtok(NULL, "\r\n");
    }
    return count;
}

/* Parse devices from backend GET /api/devices JSON array. */
static inline int tl_discover_backend_devices(const char *host, int port, TLDevice *devices,
                                              int max_devices, int existing_count, bool *backend_ok) {
    char buf[TL_OUT_BUF_SIZE];
    if (backend_ok) *backend_ok = false;
    if (tl_http_request(host, port, "GET", "/api/devices", NULL, buf, sizeof(buf)) != 0) {
        return existing_count;
    }
    if (backend_ok) *backend_ok = true;

    int count = existing_count;
    const char *cursor = buf;
    while (count < max_devices && (cursor = strchr(cursor, '{')) != NULL) {
        const char *end = strchr(cursor, '}');
        if (!end) break;
        size_t len = (size_t)(end - cursor + 1);
        char obj[2048];
        if (len >= sizeof(obj)) len = sizeof(obj) - 1;
        memcpy(obj, cursor, len);
        obj[len] = '\0';

        char id[TL_MAX_ID_LEN] = {0};
        if (tl_json_extract_str(obj, "id", id, sizeof(id)) && id[0]) {
            bool dup = false;
            for (int i = 0; i < count; i++) {
                if (strcmp(devices[i].id, id) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                TLDevice *d = &devices[count++];
                ZeroMemory(d, sizeof(*d));
                snprintf(d->id, sizeof(d->id), "%s", id);
                if (!tl_json_extract_str(obj, "name", d->name, sizeof(d->name))) {
                    snprintf(d->name, sizeof(d->name), "%s", id);
                }
                if (!tl_json_extract_str(obj, "transport", d->transport, sizeof(d->transport))) {
                    snprintf(d->transport, sizeof(d->transport), "Wi-Fi");
                }
                if (!tl_json_extract_str(obj, "ip", d->ip, sizeof(d->ip))) {
                    snprintf(d->ip, sizeof(d->ip), "unknown");
                }
                d->battery = tl_json_extract_int(obj, "battery", -1);
                d->online = strstr(obj, "\"online\":true") != NULL ||
                            strstr(obj, "\"online\": true") != NULL;
            }
        }
        cursor = end + 1;
    }
    return count;
}

#endif /* TRIADLINK_TRANSPORT_H */
