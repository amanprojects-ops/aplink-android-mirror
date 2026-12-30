#ifndef TRIADLINK_CONTAINER_H
#define TRIADLINK_CONTAINER_H

#define COBJMACROS
#include "triadlink_transport.h"
#include <objbase.h>
#include <wincodec.h>

#define WM_TL_TILE_UPDATED  (WM_APP + 20)
#define WM_TL_CONTAINER_LOG (WM_APP + 21)

#define TL_MAX_TILES        6
#define TL_TILE_HEADER_H    28

typedef struct {
    bool             active;
    volatile LONG    stop_flag;
    char             id[TL_MAX_ID_LEN];
    char             name[TL_MAX_NAME_LEN];
    char             transport[TL_MAX_TRANSPORT_LEN];
    bool             using_scrcpy;
    HWND             scrcpy_hwnd;
    PROCESS_INFORMATION scrcpy_pi;
    HANDLE           worker_thread;
    HBITMAP          bitmap;
    int              bmp_w;
    int              bmp_h;
    int              dev_w;
    int              dev_h;
    DWORD            last_frame_ms;
    RECT             tile_rect;
    RECT             img_rect;
    char             status_text[128];
} TLLiveTile;

typedef struct {
    HWND             hwnd;
    HWND             owner_log_hwnd;
    HFONT            font_ui;
    CRITICAL_SECTION lock;
    TLLiveTile       tiles[TL_MAX_TILES];
    int              drag_tile;
    POINT            drag_start_pt;
    DWORD            drag_start_ms;
    bool             class_registered;
} TLContainer;

static TLContainer g_container;

static void tl_container_emit_log(const char *msg) {
    if (!g_container.owner_log_hwnd) return;
    char *copy = _strdup(msg);
    if (copy) {
        PostMessageA(g_container.owner_log_hwnd, WM_TL_CONTAINER_LOG, 0, (LPARAM)copy);
    }
}

/* Decode PNG bytes into a top-down 32bpp BGRA HBITMAP using Windows Imaging Component (WIC). */
static HBITMAP tl_decode_png_to_hbitmap(const unsigned char *data, size_t len, int *out_w, int *out_h) {
    if (!data || len < 8) return NULL;

    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, len);
    if (!hmem) return NULL;
    void *locked = GlobalLock(hmem);
    if (!locked) {
        GlobalFree(hmem);
        return NULL;
    }
    memcpy(locked, data, len);
    GlobalUnlock(hmem);

    IStream *stream = NULL;
    if (FAILED(CreateStreamOnHGlobal(hmem, TRUE, &stream)) || !stream) {
        GlobalFree(hmem);
        return NULL;
    }

    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    HBITMAP hbmp = NULL;

    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IWICImagingFactory, (void **)&factory)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(factory, stream, NULL,
                                                             WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &converter)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(converter, (IWICBitmapSource *)frame,
                                                 &GUID_WICPixelFormat32bppBGRA,
                                                 WICBitmapDitherTypeNone, NULL, 0.0,
                                                 WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(IWICBitmapSource_GetSize((IWICBitmapSource *)converter, &w, &h)) && w > 0 && h > 0) {
            BITMAPINFO bi;
            ZeroMemory(&bi, sizeof(bi));
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = (LONG)w;
            bi.bmiHeader.biHeight = -(LONG)h; /* top-down */
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;

            void *bits = NULL;
            HDC hdc = GetDC(NULL);
            hbmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
            ReleaseDC(NULL, hdc);

            if (hbmp && bits) {
                UINT stride = w * 4;
                UINT buf_size = stride * h;
                if (FAILED(IWICBitmapSource_CopyPixels((IWICBitmapSource *)converter, NULL, stride, buf_size, (BYTE *)bits))) {
                    DeleteObject(hbmp);
                    hbmp = NULL;
                } else {
                    if (out_w) *out_w = (int)w;
                    if (out_h) *out_h = (int)h;
                }
            }
        }
    }

    if (converter) IWICFormatConverter_Release(converter);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (factory) IWICImagingFactory_Release(factory);
    stream->lpVtbl->Release(stream);
    return hbmp;
}

static void tl_container_layout_tiles(void) {
    if (!g_container.hwnd || !IsWindow(g_container.hwnd)) return;

    RECT rc;
    GetClientRect(g_container.hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;

    int active_indices[TL_MAX_TILES];
    int count = 0;

    EnterCriticalSection(&g_container.lock);
    for (int i = 0; i < TL_MAX_TILES; i++) {
        if (g_container.tiles[i].active) {
            active_indices[count++] = i;
        }
    }

    if (count == 0) {
        LeaveCriticalSection(&g_container.lock);
        return;
    }

    int cols = (count <= 3) ? count : (count <= 4 ? 2 : 3);
    int rows = (count + cols - 1) / cols;
    int pad = 8;
    int tile_w = (cw - pad * (cols + 1)) / cols;
    int tile_h = (ch - pad * (rows + 1)) / rows;
    if (tile_w < 120) tile_w = 120;
    if (tile_h < 160) tile_h = 160;

    for (int k = 0; k < count; k++) {
        int r = k / cols;
        int c = k % cols;
        TLLiveTile *t = &g_container.tiles[active_indices[k]];
        int x = pad + c * (tile_w + pad);
        int y = pad + r * (tile_h + pad);
        SetRect(&t->tile_rect, x, y, x + tile_w, y + tile_h);

        if (t->using_scrcpy && t->scrcpy_hwnd && IsWindow(t->scrcpy_hwnd)) {
            MoveWindow(t->scrcpy_hwnd, x + 1, y + TL_TILE_HEADER_H, tile_w - 2, tile_h - TL_TILE_HEADER_H - 1, TRUE);
        }
    }
    LeaveCriticalSection(&g_container.lock);
}

typedef struct {
    DWORD pid;
    HWND  found_hwnd;
} TLFindPidCtx;

static BOOL CALLBACK tl_enum_scrcpy_cb(HWND hwnd, LPARAM lp) {
    TLFindPidCtx *ctx = (TLFindPidCtx *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->pid && IsWindowVisible(hwnd)) {
        char cls[128] = {0};
        GetClassNameA(hwnd, cls, sizeof(cls));
        if (strcmp(cls, "SDL_app") == 0 || GetWindow(hwnd, GW_OWNER) == NULL) {
            ctx->found_hwnd = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}

typedef struct {
    int slot_index;
} TLWorkerArg;

static DWORD WINAPI tl_tile_worker_proc(LPVOID lp) {
    TLWorkerArg *arg = (TLWorkerArg *)lp;
    int idx = arg->slot_index;
    free(arg);

    HRESULT hr_com = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    char id[TL_MAX_ID_LEN] = {0};
    EnterCriticalSection(&g_container.lock);
    snprintf(id, sizeof(id), "%s", g_container.tiles[idx].id);
    LeaveCriticalSection(&g_container.lock);

    /* Query device resolution for accurate tap/swipe mapping */
    int dw = 0, dh = 0;
    if (tl_adb_get_wm_size(id, &dw, &dh)) {
        EnterCriticalSection(&g_container.lock);
        g_container.tiles[idx].dev_w = dw;
        g_container.tiles[idx].dev_h = dh;
        LeaveCriticalSection(&g_container.lock);
    }

    char scrcpy_path[MAX_PATH] = {0};
    bool has_scrcpy = tl_find_scrcpy_path(scrcpy_path, sizeof(scrcpy_path));

    if (has_scrcpy) {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "\"%s\" -s \"%s\" --window-title \"TriadLink - %s\" --window-borderless --max-size 960",
                 scrcpy_path, id, id);

        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        ZeroMemory(&si, sizeof(si));
        ZeroMemory(&pi, sizeof(pi));
        si.cb = sizeof(si);

        if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            TLFindPidCtx fctx = { pi.dwProcessId, NULL };
            for (int tries = 0; tries < 60 && !InterlockedCompareExchange(&g_container.tiles[idx].stop_flag, 0, 0); tries++) {
                EnumWindows(tl_enum_scrcpy_cb, (LPARAM)&fctx);
                if (fctx.found_hwnd) break;
                DWORD rc = WaitForSingleObject(pi.hProcess, 150);
                if (rc == WAIT_OBJECT_0) break;
            }

            if (fctx.found_hwnd && g_container.hwnd && IsWindow(g_container.hwnd) &&
                !InterlockedCompareExchange(&g_container.tiles[idx].stop_flag, 0, 0)) {
                LONG_PTR style = GetWindowLongPtrA(fctx.found_hwnd, GWL_STYLE);
                style = (style & ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME)) | WS_CHILD;
                SetWindowLongPtrA(fctx.found_hwnd, GWL_STYLE, style);
                SetParent(fctx.found_hwnd, g_container.hwnd);

                EnterCriticalSection(&g_container.lock);
                g_container.tiles[idx].using_scrcpy = true;
                g_container.tiles[idx].scrcpy_hwnd = fctx.found_hwnd;
                g_container.tiles[idx].scrcpy_pi = pi;
                snprintf(g_container.tiles[idx].status_text, sizeof(g_container.tiles[idx].status_text), "scrcpy live");
                LeaveCriticalSection(&g_container.lock);

                char logmsg[256];
                snprintf(logmsg, sizeof(logmsg), "[CONTAINER] Embedded scrcpy live screen for %s", id);
                tl_container_emit_log(logmsg);
                PostMessageA(g_container.hwnd, WM_TL_TILE_UPDATED, 0, 0);

                while (!InterlockedCompareExchange(&g_container.tiles[idx].stop_flag, 0, 0)) {
                    if (WaitForSingleObject(pi.hProcess, 250) == WAIT_OBJECT_0) {
                        break;
                    }
                }

                if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0) {
                    TerminateProcess(pi.hProcess, 0);
                }
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);

                if (SUCCEEDED(hr_com)) CoUninitialize();
                return 0;
            }

            if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0) {
                TerminateProcess(pi.hProcess, 0);
            }
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
    }

    /* Built-in zero-dependency WIC PNG mirror fallback (`adb exec-out screencap -p`) */
    char adb_path[MAX_PATH];
    tl_resolve_tool_path("adb.exe", "Android\\Sdk\\platform-tools\\adb.exe", adb_path, sizeof(adb_path));

    char cap_cmd[1024];
    snprintf(cap_cmd, sizeof(cap_cmd), "\"%s\" -s \"%s\" exec-out screencap -p", adb_path, id);

    {
        char logmsg[256];
        snprintf(logmsg, sizeof(logmsg), "[CONTAINER] Streaming built-in live mirror for %s (install scrcpy.exe for 60fps)", id);
        tl_container_emit_log(logmsg);
    }

    while (!InterlockedCompareExchange(&g_container.tiles[idx].stop_flag, 0, 0)) {
        size_t png_len = 0;
        unsigned char *png = tl_exec_hidden_binary(cap_cmd, &png_len, 8000);
        if (png && png_len > 8) {
            int bw = 0, bh = 0;
            HBITMAP new_bmp = tl_decode_png_to_hbitmap(png, png_len, &bw, &bh);
            free(png);

            if (new_bmp) {
                HBITMAP old_bmp = NULL;
                EnterCriticalSection(&g_container.lock);
                old_bmp = g_container.tiles[idx].bitmap;
                g_container.tiles[idx].bitmap = new_bmp;
                g_container.tiles[idx].bmp_w = bw;
                g_container.tiles[idx].bmp_h = bh;
                if (g_container.tiles[idx].dev_w <= 0) g_container.tiles[idx].dev_w = bw;
                if (g_container.tiles[idx].dev_h <= 0) g_container.tiles[idx].dev_h = bh;
                g_container.tiles[idx].last_frame_ms = GetTickCount();
                snprintf(g_container.tiles[idx].status_text, sizeof(g_container.tiles[idx].status_text), "Live %dx%d", bw, bh);
                LeaveCriticalSection(&g_container.lock);

                if (old_bmp) DeleteObject(old_bmp);
                if (g_container.hwnd && IsWindow(g_container.hwnd)) {
                    PostMessageA(g_container.hwnd, WM_TL_TILE_UPDATED, 0, 0);
                }
            }
        } else {
            if (png) free(png);
            EnterCriticalSection(&g_container.lock);
            snprintf(g_container.tiles[idx].status_text, sizeof(g_container.tiles[idx].status_text), "Reconnecting...");
            LeaveCriticalSection(&g_container.lock);
            if (g_container.hwnd && IsWindow(g_container.hwnd)) {
                PostMessageA(g_container.hwnd, WM_TL_TILE_UPDATED, 0, 0);
            }
            Sleep(700);
            continue;
        }
        Sleep(180);
    }

    if (SUCCEEDED(hr_com)) CoUninitialize();
    return 0;
}

typedef struct {
    char id[TL_MAX_ID_LEN];
    char cmd[256];
} TLInputTask;

static DWORD WINAPI tl_input_task_proc(LPVOID lp) {
    TLInputTask *task = (TLInputTask *)lp;
    char out[512];
    tl_adb_run(task->id, task->cmd, out, sizeof(out));
    free(task);
    return 0;
}

static void tl_fire_async_adb(const char *device_id, const char *args) {
    TLInputTask *task = (TLInputTask *)malloc(sizeof(TLInputTask));
    if (!task) return;
    snprintf(task->id, sizeof(task->id), "%s", device_id);
    snprintf(task->cmd, sizeof(task->cmd), "%s", args);
    HANDLE h = CreateThread(NULL, 0, tl_input_task_proc, task, 0, NULL);
    if (h) CloseHandle(h);
    else free(task);
}

static int tl_find_tile_by_point(int x, int y) {
    int found = -1;
    EnterCriticalSection(&g_container.lock);
    for (int i = 0; i < TL_MAX_TILES; i++) {
        TLLiveTile *t = &g_container.tiles[i];
        if (!t->active || t->using_scrcpy) continue;
        if (PtInRect(&t->img_rect, (POINT){ x, y })) {
            found = i;
            break;
        }
    }
    LeaveCriticalSection(&g_container.lock);
    return found;
}

static bool tl_map_tile_point(int idx, int px, int py, int *out_x, int *out_y) {
    EnterCriticalSection(&g_container.lock);
    TLLiveTile *t = &g_container.tiles[idx];
    if (!t->active || t->dev_w <= 0 || t->dev_h <= 0) {
        LeaveCriticalSection(&g_container.lock);
        return false;
    }
    int rw = t->img_rect.right - t->img_rect.left;
    int rh = t->img_rect.bottom - t->img_rect.top;
    if (rw <= 0 || rh <= 0) {
        LeaveCriticalSection(&g_container.lock);
        return false;
    }
    double nx = (double)(px - t->img_rect.left) / (double)rw;
    double ny = (double)(py - t->img_rect.top) / (double)rh;
    if (nx < 0.0) nx = 0.0;
    if (nx > 1.0) nx = 1.0;
    if (ny < 0.0) ny = 0.0;
    if (ny > 1.0) ny = 1.0;
    *out_x = (int)(nx * t->dev_w);
    *out_y = (int)(ny * t->dev_h);
    LeaveCriticalSection(&g_container.lock);
    return true;
}

static void tl_paint_container(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT client;
    GetClientRect(hwnd, &client);
    int cw = client.right - client.left;
    int ch = client.bottom - client.top;

    /* Double-buffered dark canvas to eliminate flicker */
    HDC memdc = CreateCompatibleDC(hdc);
    HBITMAP back_bmp = CreateCompatibleBitmap(hdc, cw > 0 ? cw : 1, ch > 0 ? ch : 1);
    HBITMAP old_back = (HBITMAP)SelectObject(memdc, back_bmp);

    HBRUSH bg_brush = CreateSolidBrush(RGB(10, 14, 24));
    FillRect(memdc, &client, bg_brush);
    DeleteObject(bg_brush);

    HFONT old_font = g_container.font_ui ? (HFONT)SelectObject(memdc, g_container.font_ui) : NULL;
    SetBkMode(memdc, TRANSPARENT);

    int active_count = 0;
    EnterCriticalSection(&g_container.lock);
    for (int i = 0; i < TL_MAX_TILES; i++) {
        TLLiveTile *t = &g_container.tiles[i];
        if (!t->active) continue;
        active_count++;

        RECT r = t->tile_rect;
        HBRUSH card_bg = CreateSolidBrush(RGB(18, 26, 45));
        HPEN border_pen = CreatePen(PS_SOLID, 1, RGB(56, 189, 248));
        HBRUSH old_br = (HBRUSH)SelectObject(memdc, card_bg);
        HPEN old_pn = (HPEN)SelectObject(memdc, border_pen);
        Rectangle(memdc, r.left, r.top, r.right, r.bottom);
        SelectObject(memdc, old_br);
        SelectObject(memdc, old_pn);
        DeleteObject(card_bg);
        DeleteObject(border_pen);

        RECT hdr = { r.left + 1, r.top + 1, r.right - 1, r.top + TL_TILE_HEADER_H };
        HBRUSH hdr_bg = CreateSolidBrush(RGB(15, 23, 42));
        FillRect(memdc, &hdr, hdr_bg);
        DeleteObject(hdr_bg);

        char title[512];
        snprintf(title, sizeof(title), " %s [%s]  |  %s  |  %s",
                 t->name, t->id, t->transport, t->status_text[0] ? t->status_text : "Connecting...");
        SetTextColor(memdc, RGB(226, 232, 240));
        DrawTextA(memdc, title, -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        if (t->using_scrcpy) {
            continue;
        }

        RECT body = { r.left + 2, r.top + TL_TILE_HEADER_H, r.right - 2, r.bottom - 2 };
        int bw = body.right - body.left;
        int bh = body.bottom - body.top;

        if (t->bitmap && t->bmp_w > 0 && t->bmp_h > 0 && bw > 0 && bh > 0) {
            double scale_x = (double)bw / (double)t->bmp_w;
            double scale_y = (double)bh / (double)t->bmp_h;
            double scale = (scale_x < scale_y) ? scale_x : scale_y;
            int draw_w = (int)(t->bmp_w * scale);
            int draw_h = (int)(t->bmp_h * scale);
            int dx = body.left + (bw - draw_w) / 2;
            int dy = body.top + (bh - draw_h) / 2;
            SetRect(&t->img_rect, dx, dy, dx + draw_w, dy + draw_h);

            HDC bmp_dc = CreateCompatibleDC(memdc);
            HBITMAP prev_bmp = (HBITMAP)SelectObject(bmp_dc, t->bitmap);
            SetStretchBltMode(memdc, HALFTONE);
            SetBrushOrgEx(memdc, 0, 0, NULL);
            StretchBlt(memdc, dx, dy, draw_w, draw_h, bmp_dc, 0, 0, t->bmp_w, t->bmp_h, SRCCOPY);
            SelectObject(bmp_dc, prev_bmp);
            DeleteDC(bmp_dc);
        } else {
            SetRectEmpty(&t->img_rect);
            SetTextColor(memdc, RGB(148, 163, 184));
            DrawTextA(memdc, "Waiting for device screen frame...", -1, &body,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    LeaveCriticalSection(&g_container.lock);

    if (active_count == 0) {
        SetTextColor(memdc, RGB(148, 163, 184));
        DrawTextA(memdc,
                  "Waiting for USB / Wi-Fi debug-mode Android devices...\r\nDevices will appear here automatically one by one.",
                  -1, &client, DT_CENTER | DT_VCENTER);
    }

    if (old_font) SelectObject(memdc, old_font);
    BitBlt(hdc, 0, 0, cw, ch, memdc, 0, 0, SRCCOPY);
    SelectObject(memdc, old_back);
    DeleteObject(back_bmp);
    DeleteDC(memdc);

    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK tl_container_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            tl_container_layout_tiles();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_TL_TILE_UPDATED:
            tl_container_layout_tiles();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_PAINT:
            tl_paint_container(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_LBUTTONDOWN: {
            int x = (short)LOWORD(lp);
            int y = (short)HIWORD(lp);
            int idx = tl_find_tile_by_point(x, y);
            if (idx >= 0) {
                SetCapture(hwnd);
                g_container.drag_tile = idx;
                g_container.drag_start_pt.x = x;
                g_container.drag_start_pt.y = y;
                g_container.drag_start_ms = GetTickCount();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            int idx = g_container.drag_tile;
            g_container.drag_tile = -1;
            ReleaseCapture();
            if (idx >= 0) {
                int x = (short)LOWORD(lp);
                int y = (short)HIWORD(lp);
                int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
                if (tl_map_tile_point(idx, g_container.drag_start_pt.x, g_container.drag_start_pt.y, &x1, &y1) &&
                    tl_map_tile_point(idx, x, y, &x2, &y2)) {
                    char id[TL_MAX_ID_LEN];
                    EnterCriticalSection(&g_container.lock);
                    snprintf(id, sizeof(id), "%s", g_container.tiles[idx].id);
                    LeaveCriticalSection(&g_container.lock);

                    int dist_px = abs(x - g_container.drag_start_pt.x) + abs(y - g_container.drag_start_pt.y);
                    char args[200];
                    if (dist_px > 14) {
                        DWORD dur = GetTickCount() - g_container.drag_start_ms;
                        if (dur < 80) dur = 80;
                        if (dur > 1800) dur = 1800;
                        snprintf(args, sizeof(args), "shell input swipe %d %d %d %d %lu", x1, y1, x2, y2, dur);
                    } else {
                        snprintf(args, sizeof(args), "shell input tap %d %d", x2, y2);
                    }
                    tl_fire_async_adb(id, args);
                }
            }
            return 0;
        }
        case WM_CLOSE:
            /* Hide container instead of killing the main desktop app */
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        default:
            return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

static void tl_container_init(HWND owner_log_hwnd, HFONT ui_font) {
    ZeroMemory(&g_container, sizeof(g_container));
    g_container.owner_log_hwnd = owner_log_hwnd;
    g_container.font_ui = ui_font;
    g_container.drag_tile = -1;
    InitializeCriticalSection(&g_container.lock);
}

static HWND tl_container_ensure_window(void) {
    if (g_container.hwnd && IsWindow(g_container.hwnd)) {
        return g_container.hwnd;
    }

    const char *CLASS_NAME = "TriadLinkLiveContainer";
    if (!g_container.class_registered) {
        WNDCLASSEXA wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = tl_container_wnd_proc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = CLASS_NAME;
        if (RegisterClassExA(&wc)) {
            g_container.class_registered = true;
        }
    }

    g_container.hwnd = CreateWindowExA(
        0, CLASS_NAME,
        "TriadLink Core - Live Screen Container (Auto Multi-Device)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1080, 680,
        NULL, NULL, GetModuleHandleA(NULL), NULL
    );

    if (g_container.hwnd) {
        ShowWindow(g_container.hwnd, SW_SHOW);
        UpdateWindow(g_container.hwnd);
    }
    return g_container.hwnd;
}

static void tl_container_stop_slot(int idx) {
    HANDLE thread = NULL;
    HBITMAP bmp = NULL;

    EnterCriticalSection(&g_container.lock);
    TLLiveTile *t = &g_container.tiles[idx];
    if (!t->active) {
        LeaveCriticalSection(&g_container.lock);
        return;
    }
    InterlockedExchange(&t->stop_flag, 1);
    thread = t->worker_thread;
    t->worker_thread = NULL;
    t->scrcpy_hwnd = NULL;
    bmp = t->bitmap;
    t->bitmap = NULL;
    t->active = false;
    LeaveCriticalSection(&g_container.lock);

    if (thread) {
        WaitForSingleObject(thread, 1500);
        CloseHandle(thread);
    }
    if (bmp) {
        DeleteObject(bmp);
    }
}

static bool tl_container_has_device(const char *id) {
    bool found = false;
    EnterCriticalSection(&g_container.lock);
    for (int i = 0; i < TL_MAX_TILES; i++) {
        if (g_container.tiles[i].active && strcmp(g_container.tiles[i].id, id) == 0) {
            found = true;
            break;
        }
    }
    LeaveCriticalSection(&g_container.lock);
    return found;
}

static bool tl_container_attach_device(const TLDevice *d) {
    if (!d || tl_is_bt_mac(d->id) || _stricmp(d->transport, "Bluetooth") == 0) {
        return false;
    }
    if (tl_container_has_device(d->id)) {
        HWND h = tl_container_ensure_window();
        if (h) ShowWindow(h, SW_SHOW);
        return true;
    }

    HWND h = tl_container_ensure_window();
    if (!h) return false;
    ShowWindow(h, SW_SHOW);

    int slot = -1;
    EnterCriticalSection(&g_container.lock);
    for (int i = 0; i < TL_MAX_TILES; i++) {
        if (!g_container.tiles[i].active) {
            slot = i;
            TLLiveTile *t = &g_container.tiles[i];
            ZeroMemory(t, sizeof(*t));
            t->active = true;
            snprintf(t->id, sizeof(t->id), "%s", d->id);
            snprintf(t->name, sizeof(t->name), "%s", d->name[0] ? d->name : d->id);
            snprintf(t->transport, sizeof(t->transport), "%s", d->transport[0] ? d->transport : "USB");
            snprintf(t->status_text, sizeof(t->status_text), "Starting...");
            break;
        }
    }
    LeaveCriticalSection(&g_container.lock);

    if (slot < 0) return false;

    TLWorkerArg *arg = (TLWorkerArg *)malloc(sizeof(TLWorkerArg));
    if (!arg) {
        tl_container_stop_slot(slot);
        return false;
    }
    arg->slot_index = slot;
    HANDLE th = CreateThread(NULL, 0, tl_tile_worker_proc, arg, 0, NULL);
    if (!th) {
        free(arg);
        tl_container_stop_slot(slot);
        return false;
    }

    EnterCriticalSection(&g_container.lock);
    g_container.tiles[slot].worker_thread = th;
    LeaveCriticalSection(&g_container.lock);

    tl_container_layout_tiles();
    InvalidateRect(h, NULL, FALSE);
    return true;
}

/* Reconcile live container tiles with currently connected ADB debug devices (auto add/remove). */
static void tl_container_sync_adb_devices(const TLDevice *adb_devices, int adb_count) {
    /* Remove disconnected devices */
    for (int i = 0; i < TL_MAX_TILES; i++) {
        char tid[TL_MAX_ID_LEN] = {0};
        EnterCriticalSection(&g_container.lock);
        bool active = g_container.tiles[i].active;
        if (active) snprintf(tid, sizeof(tid), "%s", g_container.tiles[i].id);
        LeaveCriticalSection(&g_container.lock);

        if (!active) continue;
        bool still_present = false;
        for (int j = 0; j < adb_count; j++) {
            if (strcmp(adb_devices[j].id, tid) == 0) {
                still_present = true;
                break;
            }
        }
        if (!still_present) {
            tl_container_stop_slot(i);
            char msg[256];
            snprintf(msg, sizeof(msg), "[CONTAINER] Device disconnected, removed tile: %s", tid);
            tl_container_emit_log(msg);
        }
    }

    /* Add newly connected debug-mode devices one by one */
    for (int j = 0; j < adb_count; j++) {
        if (!tl_container_has_device(adb_devices[j].id)) {
            tl_container_attach_device(&adb_devices[j]);
        }
    }

    if (g_container.hwnd && IsWindow(g_container.hwnd)) {
        tl_container_layout_tiles();
        InvalidateRect(g_container.hwnd, NULL, FALSE);
    }
}

static void tl_container_shutdown(void) {
    for (int i = 0; i < TL_MAX_TILES; i++) {
        tl_container_stop_slot(i);
    }
    if (g_container.hwnd && IsWindow(g_container.hwnd)) {
        DestroyWindow(g_container.hwnd);
        g_container.hwnd = NULL;
    }
    DeleteCriticalSection(&g_container.lock);
}

#endif /* TRIADLINK_CONTAINER_H */
