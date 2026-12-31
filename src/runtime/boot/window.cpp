#include "boot/window.h"

#include <windowsx.h>

#include <algorithm>
#include <string>

#include "runtime.h"

namespace hw::window {

namespace {

const UINT kMsgSynthetic = WM_APP + 0x5A7;   // wParam = the mouse message to deliver, lParam = its lParam

WNDPROC g_prev = nullptr;
HWND g_hwnd = nullptr;
volatile LONG g_blockRealMouse = 0;
bool g_inLayout = false;
bool g_layoutApplied = false;

struct Mapping {
    volatile LONG active = 0;
    int fw = 0, fh = 0, x = 0, y = 0, w = 0, h = 0;
} g_map;

LPARAM ToGame(LPARAM lp) {
    int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
    x = (int)((long long)(x - g_map.x) * g_map.fw / g_map.w);
    y = (int)((long long)(y - g_map.y) * g_map.fh / g_map.h);
    x = std::clamp(x, 0, g_map.fw - 1);
    y = std::clamp(y, 0, g_map.fh - 1);
    return MAKELPARAM(x, y);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kMsgSynthetic) return CallWindowProcA(g_prev, hwnd, (UINT)wp, 0, lp);
    if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) {
        if (g_blockRealMouse) return 0;
        // wheel messages carry screen coordinates the game does not use; the rest are client pixels
        if (g_map.active && msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL) lp = ToGame(lp);
    } else if (msg == WM_WINDOWPOSCHANGING || msg == WM_GETMINMAXINFO || msg == WM_SIZING) {
        // The window's size is ours to decide (the game would hold it at its own resolution).
        if (msg == WM_WINDOWPOSCHANGING && g_layoutApplied && !g_inLayout && LogLevelNow() >= LOG_DEBUG) {
            const WINDOWPOS* p = (const WINDOWPOS*)lp;
            if (!(p->flags & SWP_NOSIZE) || !(p->flags & SWP_NOMOVE))
                LOGD("window: position change requested: (%d,%d) %dx%d flags=%X", p->x, p->y, p->cx, p->cy, p->flags);
        }
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
    return CallWindowProcA(g_prev, hwnd, msg, wp, lp);
}

}  // namespace

void Attach(HWND hwnd) {
    if (!hwnd || g_hwnd == hwnd) return;
    if (g_hwnd) return;   // the game has one main window; keep the first
    g_hwnd = hwnd;
    g_rt.gameWindow = hwnd;
    g_prev = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)Proc);
    LOGI("window: attached to %p (previous window procedure %p)", (void*)hwnd, (void*)g_prev);
}

void PostMouse(UINT msg, int x, int y) {
    if (g_hwnd) PostMessageA(g_hwnd, kMsgSynthetic, msg, MAKELPARAM(x, y));
}

void BlockRealMouse(bool block) { InterlockedExchange(&g_blockRealMouse, block ? 1 : 0); }

// [display] monitor names a display (as Windows does: \\.\DISPLAY1, ...); empty means the one the window is on.
static HMONITOR ChosenMonitor() {
    struct Find {
        std::wstring name;
        HMONITOR found = nullptr;
    } find;
    find.name = g_rt.ini.GetStr(L"display", L"monitor", L"");
    if (!find.name.empty()) {
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
            Find* f = (Find*)p;
            MONITORINFOEXW mi;
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(m, &mi) && _wcsicmp(mi.szDevice, f->name.c_str()) == 0) {
                f->found = m;
                return FALSE;
            }
            return TRUE;
        }, (LPARAM)&find);
        if (find.found) return find.found;
        LOGI("window: display '%s' is not connected; using the one the window is on", Narrow(find.name).c_str());
    }
    return MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
}

void ApplyLayout(int frameW, int frameH) {
    if (!g_hwnd || frameW <= 0 || frameH <= 0) return;
    std::wstring mode = g_rt.ini.GetStr(L"display", L"mode", L"borderless");
    HMONITOR mon = ChosenMonitor();
    MONITORINFO mi = {sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;

    g_inLayout = true;
    LONG_PTR ex = GetWindowLongPtrA(g_hwnd, GWL_EXSTYLE) & ~(LONG_PTR)(WS_EX_TOPMOST | WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE | WS_EX_DLGMODALFRAME);
    SetWindowLongPtrA(g_hwnd, GWL_EXSTYLE, ex);
    if (mode == L"window") {
        const DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN;
        SetWindowLongPtrA(g_hwnd, GWL_STYLE, style);
        int cw = g_rt.ini.GetInt(L"display", L"window_width", 0), ch = g_rt.ini.GetInt(L"display", L"window_height", 0);
        if (cw <= 0 || ch <= 0) {
            cw = frameW;
            ch = frameH;
        }
        // keep the whole window on the monitor's work area, keeping the frame's shape
        RECT frame = {0, 0, cw, ch};
        AdjustWindowRectEx(&frame, style, FALSE, (DWORD)ex);
        int bw = (frame.right - frame.left) - cw, bh = (frame.bottom - frame.top) - ch;
        int waW = mi.rcWork.right - mi.rcWork.left, waH = mi.rcWork.bottom - mi.rcWork.top;
        double fit = std::min({1.0, (double)(waW - bw) / cw, (double)(waH - bh) / ch});
        cw = std::max(64, (int)(cw * fit));
        ch = std::max(64, (int)(ch * fit));
        int ww = cw + bw, wh = ch + bh;
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, mi.rcWork.left + (waW - ww) / 2, mi.rcWork.top + (waH - wh) / 2, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        // the frame sizes above are estimates under per-monitor scaling: correct to the exact client size
        RECT rc;
        if (GetClientRect(g_hwnd, &rc) && (rc.right != cw || rc.bottom != ch)) {
            ww += cw - rc.right;
            wh += ch - rc.bottom;
            SetWindowPos(g_hwnd, nullptr, 0, 0, ww, wh, SWP_NOMOVE | SWP_NOZORDER);
        }
        GetClientRect(g_hwnd, &rc);
        LOGI("window: normal window, client %ldx%ld for a %dx%d frame", rc.right, rc.bottom, frameW, frameH);
    } else {
        SetWindowLongPtrA(g_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        LOGI("window: borderless %ldx%ld at (%ld,%ld) for a %dx%d frame", mi.rcMonitor.right - mi.rcMonitor.left,
             mi.rcMonitor.bottom - mi.rcMonitor.top, mi.rcMonitor.left, mi.rcMonitor.top, frameW, frameH);
    }
    g_inLayout = false;
    g_layoutApplied = true;
}

void SetFrameMapping(int frameW, int frameH, int x, int y, int w, int h) {
    if (frameW <= 0 || frameH <= 0 || w <= 0 || h <= 0) return;   // nothing shown (minimised): keep the last mapping
    if (g_map.active && g_map.fw == frameW && g_map.fh == frameH && g_map.x == x && g_map.y == y && g_map.w == w && g_map.h == h) return;
    InterlockedExchange(&g_map.active, 0);
    g_map.fw = frameW;
    g_map.fh = frameH;
    g_map.x = x;
    g_map.y = y;
    g_map.w = w;
    g_map.h = h;
    InterlockedExchange(&g_map.active, 1);
    LOGI("window: %dx%d frame shown at (%d,%d) %dx%d", frameW, frameH, x, y, w, h);
}

// --- controller pointer ---------------------------------------------------------------------
namespace {

// The game's picture in client pixels, and the game's resolution it stands for. Without our
// renderer the game draws straight into its window: picture = client area, one to one.
bool Picture(RECT& rc, int& fw, int& fh) {
    if (!g_hwnd) return false;
    if (g_map.active) {
        rc = RECT{g_map.x, g_map.y, g_map.x + g_map.w, g_map.y + g_map.h};
        fw = g_map.fw;
        fh = g_map.fh;
        return true;
    }
    if (!GetClientRect(g_hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) return false;
    fw = rc.right;
    fh = rc.bottom;
    return true;
}

}  // namespace

bool IsForeground() { return g_hwnd && GetForegroundWindow() == g_hwnd; }

int PictureWidth() {
    RECT rc;
    int fw, fh;
    return Picture(rc, fw, fh) ? rc.right - rc.left : 0;
}

bool NudgeCursor(int dx, int dy) {
    RECT rc;
    int fw, fh;
    POINT p;
    if (!Picture(rc, fw, fh) || !GetCursorPos(&p)) return false;
    POINT tl = {rc.left, rc.top}, br = {rc.right, rc.bottom};
    ClientToScreen(g_hwnd, &tl);
    ClientToScreen(g_hwnd, &br);
    int x = std::clamp((int)p.x + dx, (int)tl.x, (int)br.x - 1);
    int y = std::clamp((int)p.y + dy, (int)tl.y, (int)br.y - 1);
    if (x != p.x || y != p.y) SetCursorPos(x, y);
    return true;
}

bool SetCursorGame(int x, int y) {
    RECT rc;
    int fw, fh;
    if (!Picture(rc, fw, fh)) return false;
    POINT p = {rc.left + (LONG)(((long long)x * 2 + 1) * (rc.right - rc.left) / (fw * 2)), rc.top + (LONG)(((long long)y * 2 + 1) * (rc.bottom - rc.top) / (fh * 2))};
    ClientToScreen(g_hwnd, &p);
    return SetCursorPos(p.x, p.y) != FALSE;
}

bool CursorGamePos(int& x, int& y) {
    RECT rc;
    int fw, fh;
    POINT p;
    if (!Picture(rc, fw, fh) || !GetCursorPos(&p) || !ScreenToClient(g_hwnd, &p)) return false;
    if (p.x < rc.left || p.y < rc.top || p.x >= rc.right || p.y >= rc.bottom) return false;
    x = std::clamp((int)((long long)(p.x - rc.left) * fw / (rc.right - rc.left)), 0, fw - 1);
    y = std::clamp((int)((long long)(p.y - rc.top) * fh / (rc.bottom - rc.top)), 0, fh - 1);
    return true;
}

}  // namespace hw::window
