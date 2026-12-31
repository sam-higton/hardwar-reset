#include "input/pad.h"

#include <xinput.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <mutex>
#include <string>
#include <vector>

#include "boot/window.h"
#include "common/padmap.h"
#include "input/inject.h"
#include "patches/menunav.h"
#include "runtime.h"

namespace hw::pad {

// {8E1B2C60-5D53-4A51-9C0B-48A1D6F0A7E1}: instance and product id of the virtual joystick
const GUID kVirtualInstanceGuid = {0x8e1b2c60, 0x5d53, 0x4a51, {0x9c, 0x0b, 0x48, 0xa1, 0xd6, 0xf0, 0xa7, 0xe1}};
static const char kDeviceName[] = "Xbox Controller (Hardwar Reset)";

namespace {

using namespace hw::padmap;

enum class BindType : BYTE { None, Key, Shift, CycleView };
struct Bind {
    BindType type = BindType::None;
    BYTE scan = 0;
};

struct Config {
    bool inited = false;
    bool enabled = true;
    bool steerLeft = false;
    bool invertY = false;
    bool rumble = true;
    float deadzoneSteer = 0.12f, deadzoneMove = 0.20f;
    float sensitivity = 1.0f, curve = 1.6f;
    float triggerPoint = 0.25f, stickPoint = 0.55f;
    float pointerSpeed = 1.0f;
    bool stickyThrottle = true;   // false: thrust follows how far its input is pushed (see FlightMode)
    BYTE scanAccel = 0, scanBrake = 0, scanAheadMax = 0, scanReverseMax = 0;
    Bind base[IN_COUNT], shift[IN_COUNT];
    Bind tap[IN_COUNT];   // for inputs bound to "shift": what a short press on its own does
    BYTE cycle[4] = {0, 0, 0, 0};
} g_cfg;

struct PadState {
    bool ok = false;
    unsigned buttons = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
};

struct Scripted {
    bool on = false;
    PadState s;
} g_scripted;

std::mutex g_mutex;
bool g_connected = false;
bool g_everUsed = false;
volatile DWORD g_lastUse = 0;               // when a button or stick was last away from rest
volatile LONG g_steerX = 0, g_steerY = 0;   // -16384..16384, as the game's joystick range
volatile LONG g_thrustZ = 0;                // the joystick's third axis: -16384 full ahead .. 16384 full reverse (thrust by position only)
DWORD g_lastPoll = 0;
bool g_flightMode = false;
bool g_prev[IN_COUNT] = {};
int g_navDir = -1;                    // menu step being held (menunav::Event), -1 none
DWORD g_navNext = 0;                  // when it repeats
bool g_aClicks = false;               // the A press in progress is a mouse click
bool g_blocked[IN_COUNT] = {};        // held across a change of mode: ignored until released (see Buttons)
BYTE g_pressed[IN_COUNT] = {};        // the key each input is holding down
bool g_pressedShifted[IN_COUNT] = {};  // ...and whether that came from the shift layer
bool g_usedWithShift = false;               // another input was pressed while shift was held
DWORD g_shiftDownAt = 0;
int g_cycleIndex = 0;
float g_fracX = 0, g_fracY = 0;
bool g_mouseL = false, g_mouseR = false;
DWORD g_rumbleUntil = 0;
bool g_rumbling = false;

// keys this module holds down, and the earliest moment each may be released (so that a very short
// press still lasts long enough for the game, which reads the keyboard about 27 times a second)
struct Held {
    BYTE scan;
    int count;            // how many inputs hold it
    DWORD notBefore;      // release no earlier than this
    bool releasePending;
};
std::vector<Held> g_held;
const DWORD kMinPressMs = 90;

// ---------------------------------------------------------------------------------------------
// XInput, loaded at run time so a missing DLL only means "no controller".
// ---------------------------------------------------------------------------------------------
typedef DWORD(WINAPI* GetStateFn)(DWORD, XINPUT_STATE*);
typedef DWORD(WINAPI* SetStateFn)(DWORD, XINPUT_VIBRATION*);
GetStateFn g_getState = nullptr;
SetStateFn g_setState = nullptr;
int g_user = -1;
DWORD g_nextScan = 0;

void LoadXInput() {
    static bool tried = false;
    if (tried) return;
    tried = true;
    for (const wchar_t* name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        HMODULE m = SystemDll(name);
        if (!m) continue;
        g_getState = (GetStateFn)GetProcAddress(m, "XInputGetState");
        g_setState = (SetStateFn)GetProcAddress(m, "XInputSetState");
        if (g_getState) {
            LOGI("pad: using %s", Narrow(name).c_str());
            return;
        }
    }
    LOGI("pad: XInput is not available on this system");
}

float Axis(SHORT v) { return v < 0 ? v / 32768.0f : v / 32767.0f; }

bool ReadReal(PadState& out) {
    LoadXInput();
    if (!g_getState) return false;
    XINPUT_STATE st = {};
    DWORD now = GetTickCount();
    if (g_user >= 0 && g_getState((DWORD)g_user, &st) != ERROR_SUCCESS) {
        LOGI("pad: controller %d disconnected", g_user + 1);
        g_user = -1;
        g_nextScan = now;
    }
    if (g_user < 0) {
        if ((LONG)(now - g_nextScan) < 0) return false;   // looking for controllers is slow: at most twice a second
        g_nextScan = now + 500;
        for (int i = 0; i < 4 && g_user < 0; ++i)
            if (g_getState((DWORD)i, &st) == ERROR_SUCCESS) g_user = i;
        if (g_user < 0) return false;
        LOGI("pad: controller %d connected", g_user + 1);
    }
    out.ok = true;
    out.buttons = st.Gamepad.wButtons;
    out.lx = Axis(st.Gamepad.sThumbLX);
    out.ly = Axis(st.Gamepad.sThumbLY);
    out.rx = Axis(st.Gamepad.sThumbRX);
    out.ry = Axis(st.Gamepad.sThumbRY);
    out.lt = st.Gamepad.bLeftTrigger / 255.0f;
    out.rt = st.Gamepad.bRightTrigger / 255.0f;
    return true;
}

void SetRumble(float low, float high) {
    if (!g_setState || g_user < 0 || g_scripted.on) return;
    XINPUT_VIBRATION v = {(WORD)(std::clamp(low, 0.0f, 1.0f) * 65535), (WORD)(std::clamp(high, 0.0f, 1.0f) * 65535)};
    g_setState((DWORD)g_user, &v);
    g_rumbling = low > 0 || high > 0;
}

// ---------------------------------------------------------------------------------------------
// Configuration.
// ---------------------------------------------------------------------------------------------
std::wstring Trim(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    return s.substr(i);
}

BYTE ActionScan(const std::wstring& name) {
    for (const ActionDef& a : kActions) {
        if (_wcsicmp(a.name, name.c_str()) != 0) continue;
        int v = 0;
        if (gamereg::GetInt((std::wstring(L"Con ") + a.name).c_str(), v) && v > 0 && v < 256) return (BYTE)v;
        return a.scan;
    }
    return 0;
}

Bind ParseBind(const std::wstring& text, const wchar_t* what) {
    Bind b;
    std::wstring t = Trim(text);
    if (t.empty() || _wcsicmp(t.c_str(), L"none") == 0) return b;
    if (_wcsicmp(t.c_str(), L"shift") == 0) {
        b.type = BindType::Shift;
    } else if (_wcsicmp(t.c_str(), L"cycle view") == 0) {
        b.type = BindType::CycleView;
    } else if (_wcsnicmp(t.c_str(), L"key ", 4) == 0) {
        int v = _wtoi(t.c_str() + 4);
        if (v > 0 && v < 256) {
            b.type = BindType::Key;
            b.scan = (BYTE)v;
        }
    } else if (BYTE scan = ActionScan(t)) {
        b.type = BindType::Key;
        b.scan = scan;
    } else {
        LOGI("pad: '%s' for %s is not an action this game has; ignored", Narrow(t).c_str(), Narrow(what).c_str());
    }
    return b;
}

void LoadConfig() {
    if (g_cfg.inited) return;
    g_cfg.inited = true;
    const Ini& ini = g_rt.ini;
    g_cfg.enabled = ini.GetBool(L"controller", L"enabled", true);
    std::wstring presetName = ini.GetStr(L"controller", L"preset", L"modern");
    const Preset& p = PresetByName(presetName.c_str());
    std::wstring steer = ini.GetStr(L"controller", L"steer_stick", p.steerLeft ? L"left" : L"right");
    g_cfg.steerLeft = _wcsicmp(steer.c_str(), L"left") == 0;
    g_cfg.invertY = ini.GetBool(L"controller", L"invert_y", p.invertY);
    g_cfg.rumble = ini.GetBool(L"controller", L"rumble", true);
    g_cfg.deadzoneSteer = (float)std::clamp(ini.GetFloat(L"controller", L"deadzone_steer", 0.12), 0.0, 0.9);
    g_cfg.deadzoneMove = (float)std::clamp(ini.GetFloat(L"controller", L"deadzone_move", 0.20), 0.0, 0.9);
    g_cfg.sensitivity = (float)std::clamp(ini.GetFloat(L"controller", L"sensitivity", 1.0), 0.1, 3.0);
    g_cfg.curve = (float)std::clamp(ini.GetFloat(L"controller", L"curve", 1.6), 0.5, 4.0);
    g_cfg.pointerSpeed = (float)std::clamp(ini.GetFloat(L"controller", L"pointer_speed", 1.0), 0.1, 5.0);
    g_cfg.stickyThrottle = ini.GetBool(L"controller", L"sticky_throttle", true);
    g_cfg.scanAccel = ActionScan(L"Accelerate");
    g_cfg.scanBrake = ActionScan(L"Brake");
    g_cfg.scanAheadMax = ActionScan(L"Ahead Max");
    g_cfg.scanReverseMax = ActionScan(L"Reverse Max");
    for (int i = 0; i < IN_COUNT; ++i) {
        std::wstring key = kInputNames[i];
        g_cfg.base[i] = ParseBind(ini.GetStr(L"controller.flight", key.c_str(), p.base[i]), kInputNames[i]);
        g_cfg.shift[i] = ParseBind(ini.GetStr(L"controller.shift", key.c_str(), p.shift[i]), kInputNames[i]);
        g_cfg.tap[i] = ParseBind(ini.GetStr(L"controller.flight", (key + L"_tap").c_str(), i == IN_BACK ? p.backTap : L""), kInputNames[i]);
    }
    g_cfg.cycle[0] = ActionScan(L"External View");
    g_cfg.cycle[1] = ActionScan(L"Chase View");
    g_cfg.cycle[2] = ActionScan(L"Target View");
    g_cfg.cycle[3] = ActionScan(L"Cockpit View");
    LOGI("pad: controller support %s, layout '%s', %s stick steers, %s, %s", g_cfg.enabled ? "on" : "off", Narrow(p.name).c_str(),
         g_cfg.steerLeft ? "left" : "right", g_cfg.invertY ? "stick forward = nose down" : "stick up = nose up",
         g_cfg.stickyThrottle ? "sticky throttle" : "thrust by position");
}

// ---------------------------------------------------------------------------------------------
// Keys.
// ---------------------------------------------------------------------------------------------
void KeyDown(BYTE scan) {
    if (!scan) return;
    DWORD now = GetTickCount();
    for (Held& h : g_held) {
        if (h.scan != scan) continue;
        ++h.count;
        h.releasePending = false;
        return;
    }
    g_held.push_back({scan, 1, now + kMinPressMs, false});
    inject::KeySet(scan, true);
    LOGD("pad: key %u down", (unsigned)scan);
}

void KeyUp(BYTE scan) {
    for (Held& h : g_held) {
        if (h.scan != scan) continue;
        if (--h.count <= 0) {
            h.count = 0;
            h.releasePending = true;
        }
        return;
    }
}

void KeyTap(BYTE scan) {
    KeyDown(scan);
    KeyUp(scan);
}

void FlushReleases(bool all) {
    DWORD now = GetTickCount();
    for (size_t i = 0; i < g_held.size();) {
        Held& h = g_held[i];
        if ((all || h.releasePending) && (all || (LONG)(now - h.notBefore) >= 0)) {
            inject::KeySet(h.scan, false);
            LOGD("pad: key %u up", (unsigned)h.scan);
            g_held.erase(g_held.begin() + i);
        } else {
            ++i;
        }
    }
}

void MouseButtonSet(bool right, bool down) {
    bool& cur = right ? g_mouseR : g_mouseL;
    if (cur == down) return;
    int x = 0, y = 0;
    if (!window::CursorGamePos(x, y)) {
        if (down) return;   // nothing to click on; a release still goes out so the game is not left holding
    }
    cur = down;
    window::PostMouse(right ? (down ? WM_RBUTTONDOWN : WM_RBUTTONUP) : (down ? WM_LBUTTONDOWN : WM_LBUTTONUP), x, y);
}

void ReleaseEverything() {
    InterlockedExchange(&g_thrustZ, 0);
    FlushReleases(true);
    MouseButtonSet(false, false);
    MouseButtonSet(true, false);
    InterlockedExchange(&g_steerX, 0);
    InterlockedExchange(&g_steerY, 0);
    memset(g_prev, 0, sizeof(g_prev));
    memset(g_pressed, 0, sizeof(g_pressed));
    memset(g_pressedShifted, 0, sizeof(g_pressedShifted));
    g_usedWithShift = false;
    g_navDir = -1;
    g_aClicks = false;
    if (g_rumbling) SetRumble(0, 0);
}

// ---------------------------------------------------------------------------------------------
// Sticks.
// ---------------------------------------------------------------------------------------------
// Round dead zone, then the rest of the travel rescaled to 0..1.
void DeadZone(float& x, float& y, float dz) {
    float m = std::sqrt(x * x + y * y);
    if (m <= dz) {
        x = y = 0;
        return;
    }
    float k = std::min(1.0f, (m - dz) / (1.0f - dz)) / m;
    x *= k;
    y *= k;
}

void RawButtons(const PadState& s, bool in[IN_COUNT]);

// What is pressed, less the inputs that were already down when the game went from flying to a
// menu or back: those count again only after they have been let go. (Otherwise the button that
// opens the console would, still held, be read as the button that closes it, and so on.)
void Buttons(const PadState& s, bool in[IN_COUNT]) {
    RawButtons(s, in);
    for (int i = 0; i < IN_COUNT; ++i) {
        if (!in[i]) g_blocked[i] = false;
        else if (g_blocked[i]) in[i] = false;
    }
}

void RawButtons(const PadState& s, bool in[IN_COUNT]) {
    in[IN_A] = (s.buttons & XINPUT_GAMEPAD_A) != 0;
    in[IN_B] = (s.buttons & XINPUT_GAMEPAD_B) != 0;
    in[IN_X] = (s.buttons & XINPUT_GAMEPAD_X) != 0;
    in[IN_Y] = (s.buttons & XINPUT_GAMEPAD_Y) != 0;
    in[IN_LB] = (s.buttons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
    in[IN_RB] = (s.buttons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
    in[IN_LT] = s.lt > g_cfg.triggerPoint;
    in[IN_RT] = s.rt > g_cfg.triggerPoint;
    in[IN_BACK] = (s.buttons & XINPUT_GAMEPAD_BACK) != 0;
    in[IN_START] = (s.buttons & XINPUT_GAMEPAD_START) != 0;
    in[IN_LS] = (s.buttons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
    in[IN_RS] = (s.buttons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
    in[IN_UP] = (s.buttons & XINPUT_GAMEPAD_DPAD_UP) != 0;
    in[IN_DOWN] = (s.buttons & XINPUT_GAMEPAD_DPAD_DOWN) != 0;
    in[IN_LEFT] = (s.buttons & XINPUT_GAMEPAD_DPAD_LEFT) != 0;
    in[IN_RIGHT] = (s.buttons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0;
    float lx = s.lx, ly = s.ly, rx = s.rx, ry = s.ry;
    DeadZone(lx, ly, g_cfg.deadzoneMove);
    DeadZone(rx, ry, g_cfg.deadzoneMove);
    float t = g_cfg.stickPoint;
    in[IN_LS_UP] = ly > t;
    in[IN_LS_DOWN] = ly < -t;
    in[IN_LS_LEFT] = lx < -t;
    in[IN_LS_RIGHT] = lx > t;
    in[IN_RS_UP] = ry > t;
    in[IN_RS_DOWN] = ry < -t;
    in[IN_RS_LEFT] = rx < -t;
    in[IN_RS_RIGHT] = rx > t;
}

// How far each input is pushed, 0..1: sticks and triggers by position, buttons all or nothing.
void Amounts(const PadState& s, const bool in[IN_COUNT], float amount[IN_COUNT]) {
    for (int i = 0; i < IN_COUNT; ++i) amount[i] = in[i] ? 1.0f : 0.0f;
    float lx = s.lx, ly = s.ly, rx = s.rx, ry = s.ry;
    DeadZone(lx, ly, g_cfg.deadzoneMove);
    DeadZone(rx, ry, g_cfg.deadzoneMove);
    amount[IN_LS_UP] = std::max(0.0f, ly);
    amount[IN_LS_DOWN] = std::max(0.0f, -ly);
    amount[IN_LS_LEFT] = std::max(0.0f, -lx);
    amount[IN_LS_RIGHT] = std::max(0.0f, lx);
    amount[IN_RS_UP] = std::max(0.0f, ry);
    amount[IN_RS_DOWN] = std::max(0.0f, -ry);
    amount[IN_RS_LEFT] = std::max(0.0f, -rx);
    amount[IN_RS_RIGHT] = std::max(0.0f, rx);
    auto trigger = [](float v) { return std::clamp((v - 0.08f) / 0.92f, 0.0f, 1.0f); };
    amount[IN_LT] = trigger(s.lt);
    amount[IN_RT] = trigger(s.rt);
}

bool IsSteerDirection(int i) {
    return g_cfg.steerLeft ? (i >= IN_LS_UP && i <= IN_LS_RIGHT) : (i >= IN_RS_UP && i <= IN_RS_RIGHT);
}

// ---------------------------------------------------------------------------------------------
// Which mode: the game's own test for "a screen with a pointer is up" (its routine at 00437330
// reads these two variables to decide whether flight controls apply): 005219CC is non-zero on
// every menu, hangar, navigation and message screen, 00521990 while text is being entered.
// ---------------------------------------------------------------------------------------------
bool UiActive() {
    if (!g_rt.knownBuild) return false;
    return *(const int*)0x005219CC != 0 || *(const int*)0x00521990 != 0;
}

// ---------------------------------------------------------------------------------------------
// Flight.
// ---------------------------------------------------------------------------------------------
// What an input is bound to right now. With shift held, the shift layer wins where it has an
// entry; inputs without one keep their normal meaning (so firing still works while shifted).
const Bind& ActiveBind(int i, bool shift) {
    if (shift && g_cfg.shift[i].type != BindType::None) return g_cfg.shift[i];
    return g_cfg.base[i];
}

void FlightMode(const PadState& s, DWORD now) {
    bool in[IN_COUNT];
    Buttons(s, in);

    bool shift = false;
    for (int i = 0; i < IN_COUNT; ++i)
        if (in[i] && g_cfg.base[i].type == BindType::Shift) shift = true;

    // Steering. With shift held the steering stick's directions may be bound (look around): then it does not steer.
    bool steerBound = false;
    if (shift)
        for (int i = 0; i < IN_COUNT; ++i)
            if (IsSteerDirection(i) && g_cfg.shift[i].type != BindType::None) steerBound = true;
    float x = g_cfg.steerLeft ? s.lx : s.rx, y = g_cfg.steerLeft ? s.ly : s.ry;
    DeadZone(x, y, g_cfg.deadzoneSteer);
    if (steerBound) x = y = 0;
    auto shape = [](float v) {
        float a = std::pow(std::fabs(v), g_cfg.curve) * g_cfg.sensitivity;
        return std::copysign(std::min(a, 1.0f), v);
    };
    x = shape(x);
    y = shape(y);
    // The game's joystick convention: Y grows when the stick is pulled back (nose up).
    float joyY = g_cfg.invertY ? -y : y;
    InterlockedExchange(&g_steerX, (LONG)std::lround(x * 16384.0f));
    InterlockedExchange(&g_steerY, (LONG)std::lround(joyY * 16384.0f));

    // Thrust by position ([controller] sticky_throttle=0). Whatever is bound to forward or reverse
    // thrust no longer presses the game's "more thrust" keys, which add to a thrust setting that
    // stays. It sets the thrust instead, by how far it is pushed: stick fully forward is full
    // ahead, half way is half, let go is none ("Ahead, maximum" and "Reverse, maximum" count as
    // fully pushed while held). This goes to the game as its own analog throttle, the joystick's
    // third axis (patches.cpp switches that on). The game ignores the first eighth of that axis'
    // travel and rescales the rest, so the value starts beyond that.
    bool thrustInput[IN_COUNT] = {};
    float thrust = 0;
    if (!g_cfg.stickyThrottle) {
        float amount[IN_COUNT];
        Amounts(s, in, amount);
        for (int i = 0; i < IN_COUNT; ++i) {
            if (IsSteerDirection(i) && !steerBound) continue;
            const Bind& b = ActiveBind(i, shift);
            if (b.type != BindType::Key || !b.scan) continue;
            int dir = (b.scan == g_cfg.scanAccel || b.scan == g_cfg.scanAheadMax) ? 1 : (b.scan == g_cfg.scanBrake || b.scan == g_cfg.scanReverseMax) ? -1 : 0;
            if (!dir) continue;
            thrustInput[i] = true;
            thrust += dir * amount[i];
        }
        thrust = std::clamp(thrust, -1.0f, 1.0f);
        if (thrust != 0) {   // holding a little thrust is using the controller
            g_everUsed = true;
            g_lastUse = now;
        }
    }
    LONG z = thrust == 0 ? 0 : (LONG)std::lround(-std::copysign(2048.0f + std::fabs(thrust) * (16384.0f - 2048.0f), thrust));
    InterlockedExchange(&g_thrustZ, z);
    if (!g_cfg.stickyThrottle && g_rt.knownBuild && LogLevelNow() >= LOG_DEBUG) {
        // what the game made of it: the thrust in the control record it keeps for the player (0051D9B8), 16384 = full ahead
        static int last = 0x7FFF;
        int v = *(const short*)0x0051D9C8;
        if (v != last && (std::abs(v - last) >= 512 || v == 0 || std::abs(v) >= 16384)) {
            LOGD("pad: thrust input %.2f, the game's thrust is %d", thrust, v);
            last = v;
        }
    }

    for (int i = 0; i < IN_COUNT; ++i) {
        bool was = g_prev[i], is = in[i];
        if (IsSteerDirection(i) && !steerBound) is = false;   // the steering stick is not a set of buttons
        if (thrustInput[i]) is = false;                       // this one sets the thrust (above), it presses no key
        if (was == is) continue;
        g_prev[i] = is;
        const Bind& base = g_cfg.base[i];
        if (base.type == BindType::Shift) {
            if (is) {
                g_shiftDownAt = now;
                g_usedWithShift = false;
            } else {
                // released: let go of whatever the shift layer was holding, then the tap action if it was a short press on its own
                for (int j = 0; j < IN_COUNT; ++j)
                    if (g_pressed[j] && g_pressedShifted[j]) {
                        KeyUp(g_pressed[j]);
                        g_pressed[j] = 0;
                        g_pressedShifted[j] = false;
                        g_prev[j] = false;   // it is pressed again as its normal self at the next poll
                    }
                if (!g_usedWithShift && now - g_shiftDownAt < 350 && g_cfg.tap[i].type == BindType::Key) KeyTap(g_cfg.tap[i].scan);
            }
            continue;
        }
        if (is && shift) g_usedWithShift = true;
        if (is) {
            const Bind& b = ActiveBind(i, shift);
            if (b.type == BindType::Key) {
                KeyDown(b.scan);
                g_pressed[i] = b.scan;   // a release undoes exactly what the press did, whichever layer that was
                g_pressedShifted[i] = shift && &b == &g_cfg.shift[i];
                if (i == IN_RT && g_cfg.rumble && b.scan == ActionScan(L"Fire")) {
                    SetRumble(0.0f, 0.35f);
                    g_rumbleUntil = now + 110;
                }
            } else if (b.type == BindType::CycleView) {
                KeyTap(g_cfg.cycle[g_cycleIndex]);
                g_cycleIndex = (g_cycleIndex + 1) % 4;
            }
        } else if (g_pressed[i]) {
            KeyUp(g_pressed[i]);
            g_pressed[i] = 0;
            g_pressedShifted[i] = false;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Screens with a pointer.
// ---------------------------------------------------------------------------------------------
// On these screens the game shows one of its menus (options, list rows, arrow buttons). The
// D-pad and the left stick step a highlight through them and A chooses (patches/menunav.cpp);
// the right stick still moves the pointer for anything that is not a menu entry, and after it
// has moved A is a click at the pointer again.
void PointerMode(const PadState& s, float dt, DWORD now) {
    bool in[IN_COUNT];
    Buttons(s, in);
    InterlockedExchange(&g_steerX, 0);
    InterlockedExchange(&g_steerY, 0);
    bool menu = menunav::Active();

    // the pointer: right stick; with no menu on the screen also the left stick and the D-pad
    float lx = s.lx, ly = s.ly, rx = s.rx, ry = s.ry;
    DeadZone(lx, ly, g_cfg.deadzoneMove);
    DeadZone(rx, ry, g_cfg.deadzoneMove);
    auto accel = [](float& x, float& y) {
        float m = std::sqrt(x * x + y * y);
        x *= m;
        y *= m;
    };
    accel(lx, ly);
    accel(rx, ry);
    float vx = rx, vy = -ry;
    if (!menu) {
        vx += lx;
        vy -= ly;
        if (in[IN_LEFT]) vx -= 0.12f;
        if (in[IN_RIGHT]) vx += 0.12f;
        if (in[IN_UP]) vy -= 0.12f;
        if (in[IN_DOWN]) vy += 0.12f;
    }
    int width = window::PictureWidth();
    if (width > 0 && (vx != 0 || vy != 0)) {
        float speed = (float)width / 1.3f * g_cfg.pointerSpeed;   // full deflection crosses the picture in 1.3 s
        g_fracX += vx * speed * dt;
        g_fracY += vy * speed * dt;
        int dx = (int)g_fracX, dy = (int)g_fracY;
        g_fracX -= dx;
        g_fracY -= dy;
        if (dx || dy) {
            window::NudgeCursor(dx, dy);
            menunav::PointerMoved();
        }
    }

    // steps through the menu, repeating while held
    int dir = -1;
    if (menu) {
        if (in[IN_UP] || in[IN_LS_UP]) dir = menunav::EV_UP;
        else if (in[IN_DOWN] || in[IN_LS_DOWN]) dir = menunav::EV_DOWN;
        else if (in[IN_LEFT] || in[IN_LS_LEFT]) dir = menunav::EV_LEFT;
        else if (in[IN_RIGHT] || in[IN_LS_RIGHT]) dir = menunav::EV_RIGHT;
    }
    if (dir != g_navDir) {
        g_navDir = dir;
        if (dir >= 0) {
            menunav::Push((menunav::Event)dir);
            g_navNext = now + 400;
        }
    } else if (dir >= 0 && (LONG)(now - g_navNext) >= 0) {
        menunav::Push((menunav::Event)dir);
        g_navNext = now + 140;
    }
    auto edge = [&](int i) {
        if (g_prev[i] == in[i]) return false;
        g_prev[i] = in[i];
        return in[i];
    };
    if (edge(IN_LB) && menu) menunav::Push(menunav::EV_PREV);
    if (edge(IN_RB) && menu) menunav::Push(menunav::EV_NEXT);

    // A: chooses the highlighted entry, or clicks where the pointer is
    if (g_prev[IN_A] != in[IN_A]) {
        g_prev[IN_A] = in[IN_A];
        if (in[IN_A]) {
            if (menunav::AcceptsA()) menunav::Push(menunav::EV_ACCEPT);
            else g_aClicks = true;
        } else {
            g_aClicks = false;
        }
    }
    MouseButtonSet(false, in[IN_A] && g_aClicks);
    MouseButtonSet(true, in[IN_X]);
    auto key = [&](int i, BYTE scan) {
        if (g_prev[i] == in[i]) return;
        g_prev[i] = in[i];
        if (in[i]) {
            KeyDown(scan);
            g_pressed[i] = scan;
        } else if (g_pressed[i]) {
            KeyUp(g_pressed[i]);
            g_pressed[i] = 0;
        }
    };
    // B: the menu's own way out ("Exit", "Cancel") when it has one; otherwise Esc, like Menu
    if (in[IN_B] && !g_prev[IN_B] && !g_pressed[IN_B] && menunav::HasBack()) {
        g_prev[IN_B] = true;
        menunav::Push(menunav::EV_BACK);
    }
    key(IN_B, DIK_ESCAPE);
    key(IN_START, DIK_ESCAPE);
    key(IN_Y, DIK_RETURN);
}

}  // namespace

// ---------------------------------------------------------------------------------------------

void Init() {
    std::lock_guard<std::mutex> lock(g_mutex);
    LoadConfig();
}

bool Enabled() {
    Init();
    return g_cfg.enabled;
}

bool Connected() { return g_connected; }

// The game is told "the flight stick is a joystick" only while the controller is really being
// used: with a joystick the game turns the arrow keys into strafe keys, which someone flying on
// the keyboard with a controller merely plugged in must not get.
bool InUse() { return g_connected && g_everUsed && GetTickCount() - g_lastUse < 10000; }

bool AnalogThrottle() { return Enabled() && !g_cfg.stickyThrottle; }

void SetScripted(bool on, unsigned buttons, float lx, float ly, float rx, float ry, float lt, float rt) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_scripted.on = on;
    g_scripted.s.ok = true;
    g_scripted.s.buttons = buttons;
    g_scripted.s.lx = lx;
    g_scripted.s.ly = ly;
    g_scripted.s.rx = rx;
    g_scripted.s.ry = ry;
    g_scripted.s.lt = lt;
    g_scripted.s.rt = rt;
}

void Frame() {
    std::lock_guard<std::mutex> lock(g_mutex);
    LoadConfig();
    if (!g_cfg.enabled) return;
    DWORD now = GetTickCount();
    DWORD since = now - g_lastPoll;
    if (g_lastPoll != 0 && since < 4) return;
    float dt = g_lastPoll == 0 ? 0.0f : std::min(since, (DWORD)100) / 1000.0f;
    g_lastPoll = now;

    PadState s;
    bool ok;
    if (g_scripted.on) {
        s = g_scripted.s;
        ok = true;
    } else {
        ok = ReadReal(s) && window::IsForeground();   // a controller must not fly the game from behind another window
    }
    if (ok != g_connected) {
        g_connected = ok;
        if (!ok) ReleaseEverything();
    }
    if (!ok) return;

    if (s.buttons || s.lt > 0.1f || s.rt > 0.1f || std::fabs(s.lx) > 0.3f || std::fabs(s.ly) > 0.3f || std::fabs(s.rx) > 0.3f || std::fabs(s.ry) > 0.3f) {
        g_everUsed = true;
        g_lastUse = now;
    }

    bool flight = !UiActive();
    if (flight != g_flightMode) {
        ReleaseEverything();
        bool held[IN_COUNT];
        RawButtons(s, held);
        for (int i = 0; i < IN_COUNT; ++i) g_blocked[i] = g_blocked[i] || held[i];
        g_flightMode = flight;
        LOGI("pad: %s", flight ? "flight controls" : "pointer controls");
    }
    if (flight) FlightMode(s, now);
    else PointerMode(s, dt, now);
    FlushReleases(false);
    if (g_rumbling && (LONG)(now - g_rumbleUntil) >= 0) SetRumble(0, 0);
}

// ---------------------------------------------------------------------------------------------
// The same controller also shows up in DirectInput. Its hardware id there carries "IG_" (the
// documented way to tell XInput devices apart); those are hidden from the game.
// ---------------------------------------------------------------------------------------------
bool IsXInputProduct(const GUID& productGuid) {
    static std::vector<DWORD> ids;
    static bool listed = false;
    if (!listed) {
        listed = true;
        UINT n = 0;
        if (GetRawInputDeviceList(nullptr, &n, sizeof(RAWINPUTDEVICELIST)) == 0 && n > 0) {
            std::vector<RAWINPUTDEVICELIST> list(n);
            UINT got = GetRawInputDeviceList(list.data(), &n, sizeof(RAWINPUTDEVICELIST));
            for (UINT i = 0; i < got && got != (UINT)-1; ++i) {
                if (list[i].dwType != RIM_TYPEHID) continue;
                char name[512] = "";
                UINT size = sizeof(name);
                if ((int)GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICENAME, name, &size) <= 0) continue;
                if (!strstr(name, "IG_")) continue;
                unsigned vid = 0, pid = 0;
                const char* v = strstr(name, "VID_");
                const char* p = strstr(name, "PID_");
                if (v && p && sscanf_s(v + 4, "%4x", &vid) == 1 && sscanf_s(p + 4, "%4x", &pid) == 1) ids.push_back(MAKELONG(vid, pid));
            }
        }
    }
    return std::find(ids.begin(), ids.end(), productGuid.Data1) != ids.end();
}

// ---------------------------------------------------------------------------------------------
// The virtual joystick: steering on X and Y, thrust on Z (used only with thrust by position), no
// buttons (buttons reach the game as keys).
// ---------------------------------------------------------------------------------------------
void FillInstance(DIDEVICEINSTANCEA* inst) {
    DWORD size = inst->dwSize;
    memset(inst, 0, size);
    inst->dwSize = size;
    inst->guidInstance = kVirtualInstanceGuid;
    inst->guidProduct = kVirtualInstanceGuid;
    inst->dwDevType = DI8DEVTYPE_JOYSTICK | (DI8DEVTYPEJOYSTICK_STANDARD << 8) | DIDEVTYPE_HID;   // not "gamepad": the game reads gamepads as digital
    strcpy_s(inst->tszInstanceName, kDeviceName);
    strcpy_s(inst->tszProductName, kDeviceName);
    if (size >= sizeof(DIDEVICEINSTANCEA)) {
        inst->wUsagePage = 1;
        inst->wUsage = 4;
    }
}

namespace {

class VirtualStick final : public IDirectInputDevice8A {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDirectInputDevice8A || riid == IID_IDirectInputDevice7A || riid == IID_IDirectInputDevice2A ||
            riid == IID_IDirectInputDeviceA) {
            *out = this;
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }
    STDMETHODIMP_(ULONG) Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }

    STDMETHODIMP GetCapabilities(LPDIDEVCAPS caps) override {
        if (!caps) return E_POINTER;
        DWORD size = caps->dwSize;
        if (size < sizeof(DIDEVCAPS_DX3)) return DIERR_INVALIDPARAM;
        memset(caps, 0, size);
        caps->dwSize = size;
        caps->dwFlags = DIDC_ATTACHED | DIDC_EMULATED;
        caps->dwDevType = DI8DEVTYPE_JOYSTICK | (DI8DEVTYPEJOYSTICK_STANDARD << 8) | DIDEVTYPE_HID;
        caps->dwAxes = kAxes;
        return DI_OK;
    }
    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ref, DWORD flags) override {
        if (!cb) return E_POINTER;
        if (flags != DIDFT_ALL && !(flags & DIDFT_AXIS)) return DI_OK;
        for (int i = 0; i < kAxes; ++i) {
            DIDEVICEOBJECTINSTANCEA o = {};
            o.dwSize = sizeof(o);
            o.guidType = i == 0 ? GUID_XAxis : i == 1 ? GUID_YAxis : GUID_ZAxis;
            o.dwOfs = i == 0 ? DIJOFS_X : i == 1 ? DIJOFS_Y : DIJOFS_Z;
            o.dwType = AxisType(i);
            o.dwFlags = DIDOI_ASPECTPOSITION;
            strcpy_s(o.tszName, i == 0 ? "X Axis" : i == 1 ? "Y Axis" : "Z Axis");
            if (cb(&o, ref) == DIENUM_STOP) break;
        }
        return DI_OK;
    }
    STDMETHODIMP GetProperty(REFGUID prop, LPDIPROPHEADER ph) override {
        if (!ph) return E_POINTER;
        if (&prop == &DIPROP_RANGE) {
            int axis = AxisOf(ph);
            if (axis < 0) return DIERR_OBJECTNOTFOUND;
            ((DIPROPRANGE*)ph)->lMin = min_[axis];
            ((DIPROPRANGE*)ph)->lMax = max_[axis];
            return DI_OK;
        }
        return DIERR_UNSUPPORTED;
    }
    STDMETHODIMP SetProperty(REFGUID prop, LPCDIPROPHEADER ph) override {
        if (!ph) return E_POINTER;
        if (&prop == &DIPROP_RANGE) {
            const DIPROPRANGE* r = (const DIPROPRANGE*)ph;
            if (ph->dwHow == DIPH_DEVICE) {
                for (int i = 0; i < kAxes; ++i) {
                    min_[i] = r->lMin;
                    max_[i] = r->lMax;
                }
                return DI_OK;
            }
            int axis = AxisOf(ph);
            if (axis < 0) return DIERR_OBJECTNOTFOUND;
            min_[axis] = r->lMin;
            max_[axis] = r->lMax;
            LOGI("pad: the game set joystick axis %d to %ld..%ld", axis, (long)r->lMin, (long)r->lMax);
            return DI_OK;
        }
        return DI_OK;   // dead zone, saturation, buffer size: the stick is shaped before it gets here
    }
    STDMETHODIMP Acquire() override { return DI_OK; }
    STDMETHODIMP Unacquire() override { return DI_OK; }
    STDMETHODIMP GetDeviceState(DWORD cb, LPVOID data) override {
        if (!data) return E_POINTER;
        memset(data, 0, cb);
        if (cb < sizeof(DIJOYSTATE)) return DIERR_INVALIDPARAM;
        Frame();
        DIJOYSTATE* js = (DIJOYSTATE*)data;
        js->lX = Scale(0, g_steerX);
        js->lY = Scale(1, g_steerY);
        js->lZ = Scale(2, g_thrustZ);
        for (DWORD& pov : js->rgdwPOV) pov = 0xFFFFFFFF;
        return DI_OK;
    }
    STDMETHODIMP GetDeviceData(DWORD, LPDIDEVICEOBJECTDATA, LPDWORD inOut, DWORD) override {
        if (inOut) *inOut = 0;
        return DI_OK;
    }
    STDMETHODIMP SetDataFormat(LPCDIDATAFORMAT df) override {
        if (df) LOGI("pad: the game asked for the joystick in a %u-byte format", (unsigned)df->dwDataSize);
        return DI_OK;
    }
    STDMETHODIMP SetEventNotification(HANDLE) override { return DI_OK; }
    STDMETHODIMP SetCooperativeLevel(HWND hwnd, DWORD) override {
        window::Attach(hwnd);
        return DI_OK;
    }
    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA, DWORD, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEA inst) override {
        if (!inst) return E_POINTER;
        FillInstance(inst);
        return DI_OK;
    }
    STDMETHODIMP RunControlPanel(HWND, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP Initialize(HINSTANCE, DWORD, REFGUID) override { return DI_OK; }
    STDMETHODIMP CreateEffect(REFGUID, LPCDIEFFECT, LPDIRECTINPUTEFFECT*, LPUNKNOWN) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKA, LPVOID, DWORD) override { return DI_OK; }
    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOA, REFGUID) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP GetForceFeedbackState(LPDWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP SendForceFeedbackCommand(DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK, LPVOID, DWORD) override { return DI_OK; }
    STDMETHODIMP Escape(LPDIEFFESCAPE) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP Poll() override { return DI_OK; }
    STDMETHODIMP SendDeviceData(DWORD, LPCDIDEVICEOBJECTDATA, LPDWORD, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP EnumEffectsInFile(LPCSTR, LPDIENUMEFFECTSINFILECALLBACK, LPVOID, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP WriteEffectToFile(LPCSTR, DWORD, LPDIFILEEFFECT, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATA, LPCSTR, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP SetActionMap(LPDIACTIONFORMATA, LPCSTR, DWORD) override { return DIERR_UNSUPPORTED; }
    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERA) override { return DIERR_UNSUPPORTED; }

private:
    static DWORD AxisType(int i) { return DIDFT_ABSAXIS | DIDFT_MAKEINSTANCE(i); }
    static int AxisOf(LPCDIPROPHEADER ph) {
        if (ph->dwHow == DIPH_BYID) {
            for (int i = 0; i < kAxes; ++i)
                if (ph->dwObj == AxisType(i)) return i;
        } else if (ph->dwHow == DIPH_BYOFFSET) {
            if (ph->dwObj == DIJOFS_X) return 0;
            if (ph->dwObj == DIJOFS_Y) return 1;
            if (ph->dwObj == DIJOFS_Z) return 2;
        }
        return -1;
    }
    LONG Scale(int axis, LONG v) const {   // v is -16384..16384
        double t = (v + 16384.0) / 32768.0;
        return (LONG)std::lround(min_[axis] + t * ((double)max_[axis] - min_[axis]));
    }

    static const int kAxes = 3;
    LONG ref_ = 1;
    // until the game sets them; Z rests in the middle of a range around zero, so that it reads as "no thrust" even if the game never does
    LONG min_[kAxes] = {0, 0, -16384}, max_[kAxes] = {65535, 65535, 16384};
};

}  // namespace

IDirectInputDevice8A* CreateVirtualDevice() { return new VirtualStick(); }

}  // namespace hw::pad
