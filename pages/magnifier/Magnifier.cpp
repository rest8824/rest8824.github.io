// ============================================================================
// Tray-Based Real-Time Interactive Screen Magnifier (Win32 API)
// Zoom Range: 1.0x to 20.0x (Step: 0.2x)
// Hotkeys: Ctrl+Shift+1 (Zoom In +0.2x), Ctrl+Shift+2 (Reset to 1.0x)
// ============================================================================
#include <windows.h>
#include <shellapi.h>
#include <magnification.h>
#include <cmath>
#include <cstdio>

#pragma comment(lib, "magnification.lib")
#pragma comment(lib, "shell32.lib")

#define WM_TRAYICON (WM_APP + 1)

// ============================================================================
// [Tuning Constants - Adjust with decimal values]
// 1. EDGE_MARGIN_RATIO: Edge trigger zone ratio (0.08 = 8% from screen edges)
// 2. PAN_SPEED: Scroll speed when cursor enters edge zone (Recommended: 12.0~25.0)
// ============================================================================
const float EDGE_MARGIN_RATIO = 0.08f;
const float PAN_SPEED = 15.0f;

enum HotkeyID {
    HK_ZOOM_IN = 1,
    HK_ZOOM_RESET = 2
};

enum TrayMenuID {
    ID_TRAY_INFO = 1001,
    ID_TRAY_RESET = 1002,
    ID_TRAY_EXIT = 1003
};

const int MAX_ZOOM_STEP = 95;
int g_zoomStep = 0;

float g_offX = 0.0f;
float g_offY = 0.0f;
bool g_isZoomed = false;

HWND g_hwndMain = nullptr;
NOTIFYICONDATAW g_nid = {};
int g_screenW = 0;
int g_screenH = 0;

float GetCurrentZoom() {
    float z = 1.0f + (g_zoomStep * 0.2f);
    return roundf(z * 10.0f) / 10.0f;
}

void UpdateTrayTooltip() {
    swprintf_s(g_nid.szTip, L"Win32 Magnifier (%.1fx)", GetCurrentZoom());
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void CenterViewOnCursor() {
    float zoom = GetCurrentZoom();
    POINT pt;
    GetCursorPos(&pt);

    float viewW = g_screenW / zoom;
    float viewH = g_screenH / zoom;

    g_offX = pt.x - (viewW / 2.0f);
    g_offY = pt.y - (viewH / 2.0f);

    float maxOffX = g_screenW - viewW;
    float maxOffY = g_screenH - viewH;

    if (g_offX < 0.0f) g_offX = 0.0f;
    if (g_offY < 0.0f) g_offY = 0.0f;
    if (g_offX > maxOffX) g_offX = maxOffX;
    if (g_offY > maxOffY) g_offY = maxOffY;
}

void UpdateMagnifier() {
    if (g_zoomStep == 0) {
        g_isZoomed = false;
        g_offX = 0.0f;
        g_offY = 0.0f;
        MagSetFullscreenTransform(1.0f, 0, 0);
        return;
    }

    float zoom = GetCurrentZoom();
    float viewW = g_screenW / zoom;
    float viewH = g_screenH / zoom;
    if (viewW < 1.0f) viewW = 1.0f;
    if (viewH < 1.0f) viewH = 1.0f;

    float maxOffX = g_screenW - viewW;
    float maxOffY = g_screenH - viewH;

    if (!g_isZoomed) {
        CenterViewOnCursor();
        g_isZoomed = true;
    }

    POINT pt;
    GetCursorPos(&pt);

    float relX = pt.x - g_offX;
    float relY = pt.y - g_offY;

    float marginX = viewW * EDGE_MARGIN_RATIO;
    float marginY = viewH * EDGE_MARGIN_RATIO;

    // Left edge panning
    if (relX < marginX && marginX > 0.0f) {
        float ratio = (marginX - relX) / marginX;
        g_offX -= (PAN_SPEED / zoom) * ratio;
    }
    // Right edge panning
    else if (relX > (viewW - marginX) && marginX > 0.0f) {
        float ratio = (relX - (viewW - marginX)) / marginX;
        g_offX += (PAN_SPEED / zoom) * ratio;
    }

    // Top edge panning
    if (relY < marginY && marginY > 0.0f) {
        float ratio = (marginY - relY) / marginY;
        g_offY -= (PAN_SPEED / zoom) * ratio;
    }
    // Bottom edge panning
    else if (relY > (viewH - marginY) && marginY > 0.0f) {
        float ratio = (relY - (viewH - marginY)) / marginY;
        g_offY += (PAN_SPEED / zoom) * ratio;
    }

    if (g_offX < 0.0f) g_offX = 0.0f;
    if (g_offY < 0.0f) g_offY = 0.0f;
    if (g_offX > maxOffX) g_offX = maxOffX;
    if (g_offY > maxOffY) g_offY = maxOffY;

    MagSetFullscreenTransform(zoom, (int)roundf(g_offX), (int)roundf(g_offY));
}

void ShowTrayMenu(HWND hWnd) {
    POINT pt;
    GetCursorPos(&pt);

    HMENU hMenu = CreatePopupMenu();

    wchar_t infoBuf[64];
    swprintf_s(infoBuf, L"Current Zoom: %.1fx", GetCurrentZoom());
    AppendMenuW(hMenu, MF_STRING | MF_GRAYED, ID_TRAY_INFO, infoBuf);
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_RESET, L"Reset to 1.0x (Ctrl+Shift+2)");
    AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"Exit");

    SetForegroundWindow(hWnd);
    TrackPopupMenu(hMenu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hWnd, nullptr);
    DestroyMenu(hMenu);
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_HOTKEY:
        switch (wParam) {
        case HK_ZOOM_IN:
            if (g_zoomStep < MAX_ZOOM_STEP) {
                g_zoomStep++;
                if (!g_isZoomed) {
                    CenterViewOnCursor();
                    g_isZoomed = true;
                }
                UpdateMagnifier();
                UpdateTrayTooltip();
            }
            break;

        case HK_ZOOM_RESET:
            g_zoomStep = 0;
            UpdateMagnifier();
            UpdateTrayTooltip();
            break;
        }
        return 0;

    case WM_TRAYICON:
        if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            ShowTrayMenu(hWnd);
        }
        else if (lParam == WM_LBUTTONDBLCLK) {
            g_zoomStep = 0;
            UpdateMagnifier();
            UpdateTrayTooltip();
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_TRAY_RESET:
            g_zoomStep = 0;
            UpdateMagnifier();
            UpdateTrayTooltip();
            break;
        case ID_TRAY_EXIT:
            DestroyWindow(hWnd);
            break;
        }
        return 0;

    case WM_TIMER:
        if (g_zoomStep > 0) {
            UpdateMagnifier();
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hWnd, 1);
        MagSetFullscreenTransform(1.0f, 0, 0);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        UnregisterHotKey(hWnd, HK_ZOOM_IN);
        UnregisterHotKey(hWnd, HK_ZOOM_RESET);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    SetProcessDPIAware();

    if (!MagInitialize()) {
        MessageBoxW(nullptr, L"Failed to initialize Magnification API.", L"Error", MB_ICONERROR);
        return 0;
    }

    g_screenW = GetSystemMetrics(SM_CXSCREEN);
    g_screenH = GetSystemMetrics(SM_CYSCREEN);

    const wchar_t CLASS_NAME[] = L"TrayMagnifierHiddenWnd";
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    RegisterClassExW(&wc);

    g_hwndMain = CreateWindowExW(
        WS_EX_TOOLWINDOW, CLASS_NAME, L"TrayMagnifier", WS_POPUP,
        0, 0, 0, 0,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!g_hwndMain) return 0;

    g_nid.cbSize = sizeof(NOTIFYICONDATAW);
    g_nid.hWnd = g_hwndMain;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    swprintf_s(g_nid.szTip, L"Win32 Magnifier (1.0x)");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    RegisterHotKey(g_hwndMain, HK_ZOOM_IN, MOD_CONTROL | MOD_SHIFT, '1');
    RegisterHotKey(g_hwndMain, HK_ZOOM_RESET, MOD_CONTROL | MOD_SHIFT, '2');

    SetTimer(g_hwndMain, 1, 16, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    MagUninitialize();
    return 0;
}
