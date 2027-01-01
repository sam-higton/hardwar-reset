// Script commands, one per line ('#' starts a comment):
//   wait <ms>                 pause
//   key <name|code> down|up   hold or release a key (DirectInput scan code or a name below)
//   tap <name|code> [ms]      press and release (default 80 ms)
//   type <text>               tap letters, digits and spaces
//   mrel <dx> <dy>            move the mouse relatively (sent in small steps)
//   mhome                     push the game's pointer into the top-left corner
//   mto <x> <y>               mhome, then move to x,y (game pointer coordinates)
//   mbtn <n> down|up          hold or release mouse button n (0 = left)
//   click [ms]                left click
//   shot <name>               capture the next presented frame to <name>.png
//   dump <addr> <n> <name>    write n bytes of the game's memory to <name>.bin (address: hex, a+b, [a])
//   poke <addr> <value>       put a 32-bit value (hex) into the game's memory: for tests that need a state
//                             the game takes long to reach (night). Changes the running game only.
//   log <text>                write a line to the log
//   quit                      end the game process
#include "input/script.h"

#include <windows.h>
#include <dinput.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "input/inject.h"
#include "input/pad.h"
#include "boot/window.h"
#include "runtime.h"
#include "trace/trace.h"

namespace hw::script {

// An address for "dump": hex numbers, sums (a+b) and [a], the 32-bit value stored at a.
static bool EvalAddress(const char*& p, uintptr_t& out) {
    uintptr_t total = 0;
    for (;;) {
        uintptr_t v = 0;
        if (*p == '[') {
            ++p;
            if (!EvalAddress(p, v) || *p != ']') return false;
            ++p;
            uint32_t stored = 0;
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)v, &stored, sizeof(stored), &got) || got != sizeof(stored)) return false;
            v = stored;
        } else {
            char* end = nullptr;
            v = strtoul(p, &end, 16);
            if (end == p) return false;
            p = end;
        }
        total += v;
        if (*p != '+') break;
        ++p;
    }
    out = total;
    return true;
}

struct KeyName { const char* name; BYTE scan; };
static const KeyName kKeys[] = {
    {"ESC", DIK_ESCAPE}, {"ENTER", DIK_RETURN}, {"RETURN", DIK_RETURN}, {"SPACE", DIK_SPACE}, {"BACKSPACE", DIK_BACK},
    {"TAB", DIK_TAB}, {"LSHIFT", DIK_LSHIFT}, {"RSHIFT", DIK_RSHIFT}, {"LCTRL", DIK_LCONTROL}, {"RCTRL", DIK_RCONTROL},
    {"UP", DIK_UP}, {"DOWN", DIK_DOWN}, {"LEFT", DIK_LEFT}, {"RIGHT", DIK_RIGHT},
    {"F1", DIK_F1}, {"F2", DIK_F2}, {"F3", DIK_F3}, {"F4", DIK_F4}, {"F5", DIK_F5}, {"F6", DIK_F6},
    {"F7", DIK_F7}, {"F8", DIK_F8}, {"F9", DIK_F9}, {"F10", DIK_F10}, {"F11", DIK_F11}, {"F12", DIK_F12},
    {"NUM0", DIK_NUMPAD0}, {"NUM3", DIK_NUMPAD3}, {"NUM5", DIK_NUMPAD5}, {"NUM9", DIK_NUMPAD9},
    {"NUMPLUS", DIK_ADD}, {"NUMMINUS", DIK_SUBTRACT}, {"NUMDEL", DIK_DECIMAL},
};

static BYTE LetterScan(char c) {
    static const BYTE letters[26] = {DIK_A, DIK_B, DIK_C, DIK_D, DIK_E, DIK_F, DIK_G, DIK_H, DIK_I, DIK_J, DIK_K, DIK_L, DIK_M,
                                     DIK_N, DIK_O, DIK_P, DIK_Q, DIK_R, DIK_S, DIK_T, DIK_U, DIK_V, DIK_W, DIK_X, DIK_Y, DIK_Z};
    static const BYTE digits[10] = {DIK_0, DIK_1, DIK_2, DIK_3, DIK_4, DIK_5, DIK_6, DIK_7, DIK_8, DIK_9};
    if (c >= 'a' && c <= 'z') return letters[c - 'a'];
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c >= '0' && c <= '9') return digits[c - '0'];
    if (c == ' ') return DIK_SPACE;
    return 0;
}

static BYTE ParseKey(const std::string& tok) {
    if (tok.empty()) return 0;
    for (auto& k : kKeys)
        if (_stricmp(k.name, tok.c_str()) == 0) return k.scan;
    if (tok.size() == 1) {
        BYTE s = LetterScan(tok[0]);
        if (s) return s;
    }
    return (BYTE)strtoul(tok.c_str(), nullptr, 0);
}

static int s_wx = 0, s_wy = 0;   // last pointer position sent with wmove
static POINT s_savedCursor = {0, 0};

static void MoveSteps(int dx, int dy) {
    // deliver in modest steps so the game's pointer code sees ordinary motion
    const int step = 40;
    while (dx || dy) {
        int sx = dx > step ? step : (dx < -step ? -step : dx);
        int sy = dy > step ? step : (dy < -step ? -step : dy);
        inject::MouseMove(sx, sy);
        dx -= sx;
        dy -= sy;
        Sleep(12);
    }
}

static DWORD WINAPI Run(LPVOID param) {
    std::wstring* pathPtr = (std::wstring*)param;
    std::ifstream in(pathPtr->c_str());
    delete pathPtr;
    if (!in) {
        LOGE("script: cannot open file");
        return 0;
    }
    inject::SetActive();
    window::BlockRealMouse(true);   // a scripted run must not depend on where the real cursor is
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        std::istringstream ss(line);
        std::string cmd;
        if (!(ss >> cmd)) continue;
        if (cmd == "wait") {
            int ms = 0;
            ss >> ms;
            Sleep(ms);
        } else if (cmd == "key") {
            std::string k, state;
            ss >> k >> state;
            inject::KeySet(ParseKey(k), state == "down");
        } else if (cmd == "tap") {
            std::string k;
            int ms = 80;
            ss >> k >> ms;
            BYTE scan = ParseKey(k);
            inject::KeySet(scan, true);
            Sleep(ms);
            inject::KeySet(scan, false);
            Sleep(60);
        } else if (cmd == "type") {
            std::string text;
            std::getline(ss, text);
            { size_t b = text.find_first_not_of(' '); text.erase(0, b == std::string::npos ? text.size() : b); }
            for (char c : text) {
                BYTE scan = LetterScan(c);
                if (!scan) continue;
                inject::KeySet(scan, true);
                Sleep(60);
                inject::KeySet(scan, false);
                Sleep(60);
            }
        } else if (cmd == "wtype") {
            // text typed through window messages (the game reads text entry from WM_CHAR, not DirectInput)
            std::string text;
            std::getline(ss, text);
            size_t b = text.find_first_not_of(' ');
            if (b != std::string::npos) text.erase(0, b);
            for (char c : text) {
                PostMessageA(g_rt.gameWindow, WM_CHAR, (WPARAM)(unsigned char)c, 1);
                Sleep(70);
            }
        } else if (cmd == "wkey") {
            // one virtual key through window messages: wkey <vk code> [char code]
            unsigned vk = 0, ch = 0;
            ss >> std::hex >> vk >> ch;
            UINT scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
            PostMessageA(g_rt.gameWindow, WM_KEYDOWN, vk, 1 | (scan << 16));
            if (ch) PostMessageA(g_rt.gameWindow, WM_CHAR, ch, 1 | (scan << 16));
            Sleep(70);
            PostMessageA(g_rt.gameWindow, WM_KEYUP, vk, 1 | (scan << 16) | 0xC0000000u);
            Sleep(60);
        } else if (cmd == "wmove") {
            // pointer position in window client pixels (menu screens read WM_MOUSEMOVE, not DirectInput)
            ss >> s_wx >> s_wy;
            window::PostMouse(WM_MOUSEMOVE, s_wx, s_wy);
            Sleep(60);
        } else if (cmd == "wmovem") {
            // pointer position in the game's 640x400 menu space, whatever the resolution
            double mx = 0, my = 0;
            ss >> mx >> my;
            s_wx = (int)(mx * gamereg::GetIntOr(L"ResolutionX", 640) / 640.0);
            s_wy = (int)(my * gamereg::GetIntOr(L"ResolutionY", 480) / 400.0);
            window::PostMouse(WM_MOUSEMOVE, s_wx, s_wy);
            Sleep(60);
        } else if (cmd == "winsize") {
            // winsize <w> <h>: resizes the game's window, as dragging its edge would
            int w = 0, h = 0;
            ss >> w >> h;
            if (g_rt.gameWindow && w > 0 && h > 0) SetWindowPos(g_rt.gameWindow, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        } else if (cmd == "minimize") {
            if (g_rt.gameWindow) ShowWindow(g_rt.gameWindow, SW_MINIMIZE);
        } else if (cmd == "restore") {
            if (g_rt.gameWindow) {
                ShowWindow(g_rt.gameWindow, SW_RESTORE);
                SetForegroundWindow(g_rt.gameWindow);
            }
        } else if (cmd == "realmouse") {
            // realmouse on|off: let the real mouse (and the controller's pointer, which moves the real cursor) reach the game
            std::string state;
            ss >> state;
            window::BlockRealMouse(state != "on");
        } else if (cmd == "cursorsave") {
            GetCursorPos(&s_savedCursor);
        } else if (cmd == "cursorrestore") {
            SetCursorPos(s_savedCursor.x, s_savedCursor.y);
        } else if (cmd == "cursorto") {
            // cursorto <mx> <my>: the real cursor onto a point of the 640x400 menu space
            double mx = 0, my = 0;
            ss >> mx >> my;
            bool ok = window::SetCursorGame((int)(mx * gamereg::GetIntOr(L"ResolutionX", 640) / 640.0), (int)(my * gamereg::GetIntOr(L"ResolutionY", 480) / 400.0));
            LOGI("script: cursorto %.1f %.1f %s", mx, my, ok ? "ok" : "FAILED");
        } else if (cmd == "cursorlog") {
            int gx = -1, gy = -1;
            bool ok = window::CursorGamePos(gx, gy);
            LOGI("script: cursor at menu point %.1f %.1f%s", gx * 640.0 / gamereg::GetIntOr(L"ResolutionX", 640), gy * 400.0 / gamereg::GetIntOr(L"ResolutionY", 480), ok ? "" : " (outside the picture)");
        } else if (cmd == "wclick") {
            int ms = 90;
            ss >> ms;
            window::PostMouse(WM_MOUSEMOVE, s_wx, s_wy);
            Sleep(40);
            window::PostMouse(WM_LBUTTONDOWN, s_wx, s_wy);
            Sleep(ms);
            window::PostMouse(WM_LBUTTONUP, s_wx, s_wy);
            Sleep(60);
        } else if (cmd == "waitscene" || cmd == "waitflat") {
            // wait until the game presents 3D frames (waitscene) or 2D-only frames (waitflat), at most <ms>
            int ms = 30000;
            ss >> ms;
            LONG want = cmd == "waitscene" ? 1 : 0;
            DWORD t0 = GetTickCount();
            int streak = 0;
            LONG last = g_rt.framesPresented;
            while (GetTickCount() - t0 < (DWORD)ms && streak < 5) {
                Sleep(20);
                LONG now = g_rt.framesPresented;
                if (now == last) continue;
                last = now;
                streak = g_rt.lastFrameHadScene == want ? streak + 1 : 0;
            }
            LOGI("script: %s %s after %u ms", cmd.c_str(), streak >= 5 ? "ok" : "TIMED OUT", (unsigned)(GetTickCount() - t0));
        } else if (cmd == "activate") {
            // The game ignores mouse buttons while it believes its window is inactive. A test run started from a
            // background process often does not get the foreground, so tell the game it is active.
            PostMessageA(g_rt.gameWindow, WM_ACTIVATE, WA_ACTIVE, 0);
            Sleep(100);
        } else if (cmd == "pad") {
            // pad <buttons hex> <lx> <ly> <rx> <ry> <lt> <rt>: a scripted controller state; "pad off" returns to the real one
            std::string first;
            ss >> first;
            if (first == "off") {
                pad::SetScripted(false, 0, 0, 0, 0, 0, 0, 0);
            } else {
                unsigned buttons = (unsigned)strtoul(first.c_str(), nullptr, 16);
                float v[6] = {0, 0, 0, 0, 0, 0};
                for (float& f : v) ss >> f;
                pad::SetScripted(true, buttons, v[0], v[1], v[2], v[3], v[4], v[5]);
            }
        } else if (cmd == "peekf") {
            // peekf <hex address> [count]: log 32-bit floats from the game's memory (known build only)
            unsigned addr = 0, count = 1;
            ss >> std::hex >> addr >> std::dec >> count;
            if (g_rt.knownBuild && addr >= 0x401000 && addr < 0x653000) {
                std::string out;
                char b[40];
                for (unsigned i = 0; i < count && i < 16; ++i) {
                    snprintf(b, sizeof(b), " %g", *(float*)(uintptr_t)(addr + i * 4));
                    out += b;
                }
                LOGI("script: peekf %X:%s", addr, out.c_str());
            }
        } else if (cmd == "peek") {
            // peek <hex address> [count]: log 32-bit values from the game's memory (known build only)
            unsigned addr = 0, count = 1;
            ss >> std::hex >> addr >> std::dec >> count;
            if (g_rt.knownBuild && addr >= 0x401000 && addr < 0x653000) {
                std::string out;
                char b[32];
                for (unsigned i = 0; i < count && i < 16; ++i) {
                    snprintf(b, sizeof(b), " %08X", *(unsigned*)(uintptr_t)(addr + i * 4));
                    out += b;
                }
                LOGI("script: peek %X:%s", addr, out.c_str());
            }
        } else if (cmd == "dump") {
            // dump <address> <bytes> <name>: write that much of the game's memory to <name>.bin beside the
            // captures. The address is hex and may add (a+b) and follow pointers ([a] = the 32-bit value
            // stored at a), without spaces: dump [[540168]+8]+10 256 device. Memory that cannot be read
            // (a stale pointer) is reported, not fatal.
            std::string where, name;
            unsigned bytes = 0;
            ss >> where >> std::dec >> bytes >> name;
            const char* p = where.c_str();
            uintptr_t addr = 0;
            if (!g_rt.knownBuild || name.empty() || bytes == 0 || bytes > (64u << 20)) {
                LOGE("script: dump needs an address, a size and a name");
            } else if (!EvalAddress(p, addr) || *p) {
                LOGE("script: dump %s: the address cannot be worked out (bad text, or a pointer on the way cannot be read)", where.c_str());
            } else {
                std::vector<uint8_t> data(bytes);
                SIZE_T got = 0;
                ReadProcessMemory(GetCurrentProcess(), (LPCVOID)addr, data.data(), bytes, &got);   // as far as it is readable
                std::wstring path = CapturePath(Widen(name));
                path.replace(path.size() - 4, 4, L".bin");
                FILE* f = _wfopen(path.c_str(), L"wb");
                if (f) {
                    fwrite(data.data(), 1, got, f);
                    fclose(f);
                }
                LOGI("script: dump %s = %08X: %u of %u bytes to %s.bin%s", where.c_str(), (unsigned)addr, (unsigned)got, bytes, name.c_str(), f ? "" : " (the file could not be written)");
            }
        } else if (cmd == "poke") {
            std::string where;
            unsigned value = 0;
            ss >> where >> std::hex >> value >> std::dec;
            const char* p = where.c_str();
            uintptr_t addr = 0;
            if (!g_rt.knownBuild || !EvalAddress(p, addr) || *p || IsBadWritePtr((void*)addr, 4)) {
                LOGE("script: poke %s: the address cannot be worked out or written to", where.c_str());
            } else {
                unsigned before = *(unsigned*)addr;
                *(unsigned*)addr = value;
                LOGI("script: poke %s = %08X: %08X, was %08X", where.c_str(), (unsigned)addr, value, before);
            }
        } else if (cmd == "scanf" || cmd == "scani") {
            // scanf <value> / scani <value>: log where a float or integer value sits in the game's static data (known build only).
            // Used with runs at different resolutions to find the variables that depend on the resolution.
            double want = 0;
            ss >> want;
            if (g_rt.knownBuild) {
                std::string out;
                char b[32];
                int found = 0;
                MEMORY_BASIC_INFORMATION mbi;
                for (uintptr_t a = 0x4D0000; a < 0x653000 - 4; a += 4) {
                    if ((a & 0xFFF) == 0 && (!VirtualQuery((LPCVOID)a, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))) {
                        a += 0xFFC;
                        continue;
                    }
                    bool hit = cmd == "scanf" ? *(const float*)a == (float)want : *(const int*)a == (int)want;
                    if (hit && found++ < 60) {
                        snprintf(b, sizeof(b), " %X", (unsigned)a);
                        out += b;
                    }
                }
                LOGI("script: %s %g: %d hits:%s", cmd.c_str(), want, found, out.c_str());
            }
        } else if (cmd == "keys") {
            // log the non-zero entries of the game's key state array
            if (g_rt.knownBuild) {
                std::string out;
                char b[32];
                const unsigned char* k = (const unsigned char*)0x541794;
                for (int i = 0; i < 256; ++i)
                    if (k[i]) {
                        snprintf(b, sizeof(b), " [%02X]=%X", i, k[i]);
                        out += b;
                    }
                LOGI("script: keys:%s", out.c_str());
            }
        } else if (cmd == "wdown" || cmd == "wup") {
            window::PostMouse(cmd == "wdown" ? WM_LBUTTONDOWN : WM_LBUTTONUP, s_wx, s_wy);
            Sleep(30);
        } else if (cmd == "mrel") {
            int dx = 0, dy = 0;
            ss >> dx >> dy;
            MoveSteps(dx, dy);
        } else if (cmd == "mhome") {
            MoveSteps(-6000, -6000);
        } else if (cmd == "mto") {
            int x = 0, y = 0;
            ss >> x >> y;
            MoveSteps(-6000, -6000);
            Sleep(60);
            MoveSteps(x, y);
        } else if (cmd == "mbtn") {
            int n = 0;
            std::string state;
            ss >> n >> state;
            inject::MouseButton(n, state == "down");
        } else if (cmd == "click") {
            int ms = 80;
            ss >> ms;
            inject::MouseButton(0, true);
            Sleep(ms);
            inject::MouseButton(0, false);
            Sleep(60);
        } else if (cmd == "shot") {
            std::string name;
            ss >> name;
            RequestCapture(Widen(name));
            Sleep(250);
        } else if (cmd == "log") {
            std::string text;
            std::getline(ss, text);
            LOGI("script:%s", text.c_str());
        } else if (cmd == "quit") {
            LOGI("script: quit");
            if (g_rt.trace) trace::WriteSummary();
            LogFlush();
            TerminateProcess(GetCurrentProcess(), 0);
        } else {
            LOGE("script: unknown command '%s' on line %d", cmd.c_str(), lineNo);
        }
    }
    LOGI("script: finished");
    return 0;
}

void StartOnce() {
    static bool started = false;
    if (started) return;
    started = true;
    std::wstring path = g_rt.ini.GetStr(L"debug", L"script", L"");
    if (path.empty()) return;
    LOGI("script: running %s", Narrow(path).c_str());
    CloseHandle(CreateThread(nullptr, 0, Run, new std::wstring(path), 0, nullptr));
}

}  // namespace hw::script
