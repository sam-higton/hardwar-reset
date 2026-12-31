#include "patches/menunav.h"

#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "runtime.h"

namespace hw::menunav {

namespace {

// ---------------------------------------------------------------------------------------------
// The game's menu module (HardwarW.exe UIM.06), as its own messages name it: MenuReset,
// MenuAddOption, MenuAddHotspot, MenuAddLeft/Right/Up/Down.
// ---------------------------------------------------------------------------------------------
struct Option {
    int id;                // what the menu reports when this option is chosen; 0xA9 = greyed out
    int id2;
    int y;
    const char* text;
    char buffer[40];
};
struct Hotspot {
    int id, id2;
    int x0, y0, x1, y1;    // in the 640x400 menu space
};
static_assert(sizeof(Option) == 56, "menu option record");
static_assert(sizeof(Hotspot) == 24, "menu hotspot record");

Option* const kOptions = (Option*)0x00521760;        // up to 10
Hotspot* const kHotspots = (Hotspot*)0x005219F8;     // up to 15
int* const kOptionCount = (int*)0x005219CC;
int* const kHotspotCount = (int*)0x005219AC;
int* const kMode = (int*)0x005219BC;                 // 0: list worked with the arrow keys; 1, 2: with the mouse
int* const kSelected = (int*)0x00521B60;             // -1 nothing, 0.. option, 0x1000.. hotspot, kSel* arrow button
int* const kCentred = (int*)0x0052BF90;              // mode 2: the list is centred vertically
int* const kHasLeft = (int*)0x00521994;
int* const kHasRight = (int*)0x005219B4;
int* const kHasUp = (int*)0x00521998;
int* const kHasDown = (int*)0x005219C8;
int* const kLeftId = (int*)0x005219D4;
int* const kRightId = (int*)0x005219C4;
int* const kUpId = (int*)0x005219A4;
int* const kDownId = (int*)0x005219F4;
void** const kSelectSound = (void**)0x005219DC;
void** const kRefuseSound = (void**)0x005219E0;
void** const kMoveSound = (void**)0x005219F0;
const DWORD kPlaySound = 0x0048EF40;                 // ecx = sound

const int kNothing = 0x12345678;
const int kDisabledOption = 0xA9;
const int kOptionShutdown = 0x19D;                   // the pause menu's "Shutdown"...
const int kOptionContinue = 0x53;                    // ...and its "Continue"
const int kSelLeft = 0x10000010, kSelRight = 0x10000020, kSelUp = 0x10000030, kSelDown = 0x10000040;
const int kSelHotspot = 0x1000;
const int kSelArrows = 0x10000000;                   // from here up: the four arrow buttons

void Play(void** sound) {
    if (*sound) ((void(__fastcall*)(void*))(DWORD_PTR)kPlaySound)(*sound);
}

// One thing the highlight can be on.
struct Target {
    int sel;        // the game's code for it (see kSelected)
    int id, id2;    // what choosing it reports
    RECT r;         // where the game's mouse test puts it
};
const int kMaxTargets = 10 + 15 + 4;

Target Make(int sel, int id, int id2, int x0, int y0, int x1, int y1) {
    Target t;
    t.sel = sel;
    t.id = id;
    t.id2 = id2;
    t.r.left = x0;
    t.r.top = y0;
    t.r.right = x1;
    t.r.bottom = y1;
    return t;
}

// The rectangles are the ones the game's own mouse tests use (00439E30 for mode 2, 0043EC30 for mode 1).
int Collect(Target* t) {
    int n = 0;
    int mode = *kMode;
    int count = *kOptionCount;
    if (count < 0) count = 0;
    if (count > 10) count = 10;
    if (mode == 2) {
        int top = *kCentred ? (278 - 30 * count) / 2 + 52 : 62;
        for (int i = 0; i < count; ++i) t[n++] = Make(i, kOptions[i].id, kOptions[i].id2, 379, top + 30 * i, 588, top + 30 * i + 25);
        int hot = *kHotspotCount;
        if (hot < 0) hot = 0;
        if (hot > 15) hot = 15;
        for (int i = 0; i < hot; ++i) {
            const Hotspot& h = kHotspots[i];
            t[n++] = Make(kSelHotspot + i, h.id, h.id2, h.x0, h.y0, h.x1, h.y1);
        }
        // the arrow buttons report their id only; the second result is left as it was
        if (*kHasLeft) t[n++] = Make(kSelLeft, *kLeftId, kNothing, 180, 310, 211, 335);
        if (*kHasRight) t[n++] = Make(kSelRight, *kRightId, kNothing, 220, 310, 251, 335);
        if (*kHasUp) t[n++] = Make(kSelUp, *kUpId, kNothing, 567, 148, 583, 165);
        if (*kHasDown) t[n++] = Make(kSelDown, *kDownId, kNothing, 567, 293, 583, 310);
    } else if (mode == 1) {
        int room = 167 - 23 * count;
        if (room <= 0) room = 1;
        int top = room / 2 + 165;
        for (int i = 0; i < count; ++i) t[n++] = Make(i, kOptions[i].id, kOptions[i].id2, 389, top + 23 * i, 584, top + 23 * i + 20);
    } else {
        for (int i = 0; i < count; ++i) t[n++] = Make(i, kOptions[i].id, kOptions[i].id2, 0, 10 * i, 100, 10 * i + 8);
    }
    return n;
}

// Where the highlight starts on a menu: its first entry, except on the pause menu, where the
// first entry is "Shutdown" and the safe one to have under the button is "Continue".
int FirstFocus(const Target* t, int n) {
    bool pause = false;
    for (int i = 0; i < n; ++i)
        if (t[i].sel < kSelHotspot && t[i].id == kOptionShutdown) pause = true;
    if (pause)
        for (int i = 0; i < n; ++i)
            if (t[i].sel < kSelHotspot && t[i].id == kOptionContinue) return t[i].sel;
    return t[0].sel;
}

bool TextIs(const char* text, const char* word) {
    if (!text || IsBadReadPtr(text, 1)) return false;
    while (*text == ' ') ++text;
    size_t len = strlen(word);
    if (_strnicmp(text, word, len) != 0) return false;
    text += len;
    while (*text == ' ') ++text;
    return *text == 0;
}

// The option that leaves this menu, or -1: "Exit" or "Cancel" (the game's two words for it), or
// "Continue" on the pause menu.
int BackOption() {
    int count = *kOptionCount;
    if (count > 10) count = 10;
    bool pause = false;
    for (int i = 0; i < count; ++i)
        if (kOptions[i].id == kOptionShutdown) pause = true;
    for (int i = 0; i < count; ++i) {
        if (pause ? kOptions[i].id == kOptionContinue : (TextIs(kOptions[i].text, "Exit") || TextIs(kOptions[i].text, "Cancel"))) return i;
    }
    return -1;
}

int Find(const Target* t, int n, int sel) {
    for (int i = 0; i < n; ++i)
        if (t[i].sel == sel) return i;
    return -1;
}

// The nearest target in a direction: its centre has to lie that way, inside a widening cone;
// what is straight ahead wins over what is off to the side.
int Step(const Target* t, int n, int from, int dx, int dy) {
    const RECT& f = t[from].r;
    int fx = (f.left + f.right) / 2, fy = (f.top + f.bottom) / 2;
    int best = -1;
    long bestScore = 0;
    for (int i = 0; i < n; ++i) {
        if (i == from || t[i].sel >= kSelArrows) continue;   // the arrow buttons are worked by direction, not highlighted
        const RECT& c = t[i].r;
        int cx = (c.left + c.right) / 2, cy = (c.top + c.bottom) / 2;
        long along = (long)(cx - fx) * dx + (long)(cy - fy) * dy;
        long across = std::labs((long)(cx - fx) * dy) + std::labs((long)(cy - fy) * dx);
        if (along <= 0) continue;
        // two things that overlap sideways are "in line" whatever their centres say
        bool inLine = dx != 0 ? (c.top <= f.bottom && c.bottom >= f.top) : (c.left <= f.right && c.right >= f.left);
        if (inLine) across = 0;
        else if (across > along * 2) continue;
        long score = along + across * 3;
        if (best < 0 || score < bestScore) {
            best = i;
            bestScore = score;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------------------------
// State.
// ---------------------------------------------------------------------------------------------
std::mutex g_mutex;
struct Queued {
    Event e;
    DWORD at;
};
Queued g_queue[16];
int g_queued = 0;

volatile DWORD g_lastSeen = 0;     // when the game last asked for menu input
volatile LONG g_modeSeen = -1;
volatile LONG g_nav = 0;           // the highlight is under the controller's control (not the pointer's)
int g_focus = 0;                   // which target, as the game's selection code
POINT g_cursorAtNav = {};
std::string g_signature;

std::string Signature() {
    std::string s;
    char buf[64];
    int count = *kOptionCount, hot = *kMode == 2 ? *kHotspotCount : 0;
    if (count > 10) count = 10;
    if (hot > 15) hot = 15;
    snprintf(buf, sizeof(buf), "%d/%d/%d/%d%d%d%d:", *kMode, count, hot, *kHasLeft != 0, *kHasRight != 0, *kHasUp != 0, *kHasDown != 0);
    s = buf;
    for (int i = 0; i < count; ++i) {
        snprintf(buf, sizeof(buf), "%x.%x,", (unsigned)kOptions[i].id, (unsigned)kOptions[i].id2);
        s += buf;
    }
    for (int i = 0; i < hot; ++i) {
        snprintf(buf, sizeof(buf), "h%x.%x,", (unsigned)kHotspots[i].id, (unsigned)kHotspots[i].id2);
        s += buf;
    }
    return s;
}

void Describe() {
    int count = *kOptionCount, hot = *kHotspotCount;
    LOGD("menu: kind %d, %d options, %d hotspots, arrows%s%s%s%s%s", *kMode, count, hot, *kHasLeft ? " left" : "", *kHasRight ? " right" : "",
         *kHasUp ? " up" : "", *kHasDown ? " down" : "", (*kHasLeft || *kHasRight || *kHasUp || *kHasDown) ? "" : " none");
    for (int i = 0; i < count && i < 10; ++i) {
        const char* text = kOptions[i].text;
        char safe[48] = "";
        if (text && !IsBadReadPtr(text, 1)) {
            int k = 0;
            for (; k < 40 && text[k]; ++k) safe[k] = (text[k] >= 32 && text[k] < 127) ? text[k] : '?';
            safe[k] = 0;
        }
        LOGD("menu:   option %d: id %X/%X \"%s\"", i, (unsigned)kOptions[i].id, (unsigned)kOptions[i].id2, safe);
    }
    if (*kMode == 2)
        for (int i = 0; i < hot && i < 15; ++i)
            LOGD("menu:   hotspot %d: id %X/%X at %d,%d-%d,%d", i, (unsigned)kHotspots[i].id, (unsigned)kHotspots[i].id2, kHotspots[i].x0, kHotspots[i].y0,
                 kHotspots[i].x1, kHotspots[i].y1);
}

bool Take(Event& e) {
    std::lock_guard<std::mutex> lock(g_mutex);
    DWORD now = GetTickCount();
    while (g_queued > 0) {
        Queued q = g_queue[0];
        memmove(g_queue, g_queue + 1, sizeof(Queued) * (size_t)(g_queued - 1));
        --g_queued;
        if (now - q.at > 400) continue;   // pressed for a menu that has gone since
        e = q.e;
        return true;
    }
    return false;
}

int Choose(const Target& t, int* out, int mode) {
    if (t.id2 != kNothing && out) *out = t.id2;
    if (mode == 1 && t.id == kDisabledOption) Play(kRefuseSound);
    else Play(kSelectSound);
    LOGD("menu: controller chose %X/%X", (unsigned)t.id, (unsigned)t.id2);
    return t.id;
}

}  // namespace

void Push(Event e) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_queued >= (int)(sizeof(g_queue) / sizeof(g_queue[0]))) return;
    g_queue[g_queued].e = e;
    g_queue[g_queued].at = GetTickCount();
    ++g_queued;
}

bool Active() { return g_lastSeen != 0 && GetTickCount() - g_lastSeen < 300; }

bool AcceptsA() { return Active() && (g_modeSeen == 0 || g_nav != 0); }

bool HasBack() { return Active() && BackOption() >= 0; }

void PointerMoved() { InterlockedExchange(&g_nav, 0); }

int AfterMenuInput(int* out, int result) {
    int mode = *kMode;
    int count = *kOptionCount;
    if (count <= 0 || mode < 0 || mode > 2) return result;
    g_lastSeen = GetTickCount();
    g_modeSeen = mode;

    Target targets[kMaxTargets];
    int n = Collect(targets);

    std::string signature = Signature();
    bool changed = signature != g_signature;
    if (changed) {
        g_signature = signature;
        Describe();
        // another menu: start again at its first entry
        if (Find(targets, n, g_focus) < 0 || g_focus < kSelHotspot || g_focus >= kSelArrows) g_focus = FirstFocus(targets, n);
    }

    if (result != kNothing) return result;   // the mouse or the keyboard chose something this frame

    // the real mouse (or the controller's pointer stick) takes the highlight back
    if (g_nav) {
        POINT p;
        if (GetCursorPos(&p) && (std::abs(p.x - g_cursorAtNav.x) > 3 || std::abs(p.y - g_cursorAtNav.y) > 3)) InterlockedExchange(&g_nav, 0);
    }

    Event e;
    while (Take(e)) {
        if (e == EV_BACK) {
            int back = BackOption();
            if (back >= 0) return Choose(targets[back], out, mode);   // options come first in the list, in order
            continue;
        }
        if (mode == 0) {
            // the game keeps and shows this menu's selection itself
            int sel = *kSelected;
            if (sel < 0 || sel >= count) sel = 0;
            if (e == EV_UP || e == EV_DOWN) {
                int to = sel + (e == EV_DOWN ? 1 : -1);
                if (to < 0 || to >= count) Play(kRefuseSound);
                else {
                    *kSelected = to;
                    Play(kMoveSound);
                }
            } else if (e == EV_ACCEPT) {
                *kSelected = sel;
                return Choose(targets[sel], out, mode);
            }
            continue;
        }

        if (e == EV_PREV || e == EV_NEXT) {
            // straight to the left/right arrow button, wherever the highlight is
            int i = Find(targets, n, e == EV_PREV ? kSelLeft : kSelRight);
            if (i >= 0) return Choose(targets[i], out, mode);
            continue;
        }

        if (!g_nav) {
            // first touch: show the highlight where the pointer is, or on the first entry
            InterlockedExchange(&g_nav, 1);
            GetCursorPos(&g_cursorAtNav);
            int hovered = *kSelected >= kSelArrows ? -1 : Find(targets, n, *kSelected);
            if (hovered >= 0) g_focus = targets[hovered].sel;
            else if (Find(targets, n, g_focus) < 0) g_focus = FirstFocus(targets, n);
            if (e != EV_ACCEPT && hovered < 0) {
                Play(kMoveSound);
                continue;   // the first step only brings the highlight up
            }
        }
        int at = Find(targets, n, g_focus);
        if (at < 0) {
            at = 0;
            g_focus = targets[0].sel;
        }
        if (e == EV_ACCEPT) {
            *kSelected = g_focus;
            return Choose(targets[at], out, mode);
        }
        int dx = e == EV_LEFT ? -1 : e == EV_RIGHT ? 1 : 0;
        int dy = e == EV_UP ? -1 : e == EV_DOWN ? 1 : 0;
        int to = Step(targets, n, at, dx, dy);
        if (to >= 0) {
            g_focus = targets[to].sel;
            Play(kMoveSound);
        } else {
            // nothing further that way: the arrow button for that direction, if the menu has one
            // (left and right turn to the previous and next item, up and down scroll a list)
            int arrow = e == EV_UP ? kSelUp : e == EV_DOWN ? kSelDown : e == EV_LEFT ? kSelLeft : kSelRight;
            int i = Find(targets, n, arrow);
            if (i >= 0) return Choose(targets[i], out, mode);
        }
    }

    if (mode != 0 && g_nav) {
        if (Find(targets, n, g_focus) < 0) g_focus = targets[0].sel;
        *kSelected = g_focus;
    }
    return result;
}

}  // namespace hw::menunav
