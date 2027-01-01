#include "patches/patches.h"

#include <windows.h>

#include <cmath>
#include <cstring>

#include "ddraw/dd.h"
#include "input/pad.h"
#include "patches/hook.h"
#include "patches/menunav.h"
#include "runtime.h"

namespace hw::patches {

namespace {

// ---------------------------------------------------------------------------------------------
// Wide-screen field of view.
//
// The game sets its perspective scale for a view rectangle of w x h pixels in the routine at
// 004849F0 as  x scale = 0.8 * w,  y scale = 1.28 * h  and passes both to 00483BF0 (ecx, edx).
// That assumes the screen is 4:3: at any other shape the picture is stretched to fit. The fix
// leaves the vertical scale alone and corrects the horizontal one by how much wider than 4:3 the
// screen is, so the view keeps its height and shows more to the sides. On a 4:3 screen nothing
// changes. A field-of-view factor (1.0 = the game's own) divides both scales.
// ---------------------------------------------------------------------------------------------
const DWORD kSetViewScaleCall = 0x00484A2D;   // call 00483BF0 inside 004849F0
const DWORD kSetViewScale = 0x00483BF0;       // fastcall(ecx = x scale, edx = y scale)
const int* const kResolutionX = (const int*)0x004D5064;
const int* const kResolutionY = (const int*)0x004D5068;

bool g_widescreen = true;
double g_fov = 1.0;

void __stdcall AdjustViewScale(int* xScale, int* yScale) {
    double x = *xScale, y = *yScale;
    int w = *kResolutionX, h = *kResolutionY;
    // A view much smaller than the screen is a picture inside a menu screen (a hangar's computer shows its goods so).
    bool inset = w > 0 && h > 0 && (x / 0.8 < 0.9 * w || y / 1.28 < 0.9 * h);
    // In the menus' rectangle the picture has the menus' own shape, so the game's 4:3 view is right as it is.
    bool menuBox = dd::SceneInMenuBox(inset);
    if (g_widescreen && !menuBox && w > 0 && h > 0) x = x * (4.0 * h) / (3.0 * w);
    x /= g_fov;
    y /= g_fov;
    *xScale = (int)std::lround(x);
    *yScale = (int)std::lround(y);
}

__declspec(naked) void ViewScaleHook() {
    __asm {
        push edx
        push ecx
        lea eax, [esp + 4]
        push eax            // &yScale
        lea eax, [esp + 4]
        push eax            // &xScale
        call AdjustViewScale
        pop ecx
        pop edx
        mov eax, kSetViewScale
        jmp eax
    }
}

// ---------------------------------------------------------------------------------------------
// Controller.
//
// The routine at 0041CA00 gathers the flight controls each frame; its first call (at 0041CA1C)
// goes to 0041C9D0, which clears the control record. That call is redirected here: while a
// controller is in use, the game's control type (00514690: 0 keyboard, bit 0 joystick,
// bit 1 mouse) gets the joystick bit, so the game reads the virtual joystick whatever the
// original manager's "flight control" setting says; otherwise the setting is as it was.
//
// The same goes for the game's throttle setting (00514694: 0 = thrust by keys; 1 = the
// joystick's Z axis sets the thrust directly, rest in the middle, -16384 full ahead to 16384
// full reverse; 2 to 6 are other axes and ranges). With "sticky throttle" off the controller's
// thrust input is that axis (pad.cpp); with it on, thrust is by keys.
// ---------------------------------------------------------------------------------------------
const DWORD kFlightInputCall = 0x0041CA1C;
const DWORD kClearControls = 0x0041C9D0;      // thiscall-like: ecx = control record
DWORD* const kControlType = (DWORD*)0x00514690;
DWORD* const kThrottleType = (DWORD*)0x00514694;

void __stdcall FlightInputRead() {
    static bool have = false;
    static DWORD original = 0, originalThrottle = 0;
    if (!have) {
        have = true;
        original = *kControlType;
        originalThrottle = *kThrottleType;
    }
    bool use = pad::InUse();
    *kControlType = use ? (original | 1) : original;
    *kThrottleType = use ? (pad::AnalogThrottle() ? 1 : 0) : originalThrottle;
}

__declspec(naked) void FlightInputHook() {
    __asm {
        push ecx
        call FlightInputRead
        pop ecx
        mov eax, kClearControls
        jmp eax
    }
}

// ---------------------------------------------------------------------------------------------
// Menus by controller. The game's menu input routine (00437CA0, ecx = where the second result
// goes, returns what was chosen or 12345678h) is called from five places; each is redirected to
// a wrapper that runs the routine and then lets the controller move the highlight and choose
// (patches/menunav.cpp).
// ---------------------------------------------------------------------------------------------
const DWORD kMenuInput = 0x00437CA0;
const DWORD kMenuInputCalls[] = {0x00402189, 0x0041D01C, 0x0041D170, 0x0042E040, 0x00433897};

int __fastcall MenuInputHook(int* out) {
    int result = ((int(__fastcall*)(int*))(DWORD_PTR)kMenuInput)(out);
    return menunav::AfterMenuInput(out, result);
}

// ---------------------------------------------------------------------------------------------
// The game's cloud layers. Its routine for them (00406DA0) starts by reading the game's own
// switch, "mov eax, [00514C04]"; [graphics] clouds decides instead: that instruction becomes
// "mov eax, 0" (off) or "mov eax, 1" (game, and volumetric, where the renderer leaves the
// game's layers out when it draws its own clouds and shows them when it cannot). Where the
// settings say nothing about clouds (a file from before they had a choice), the game's switch
// stays in charge.
// ---------------------------------------------------------------------------------------------
const DWORD kDrawCloudsEntry = 0x00406DA0;
const BYTE kCloudSwitchRead[5] = {0xA1, 0x04, 0x4C, 0x51, 0x00};

}  // namespace

void Apply() {
    if (!g_rt.knownBuild) return;
    g_widescreen = g_rt.ini.GetBool(L"display", L"widescreen_fix", true);
    g_fov = g_rt.ini.GetFloat(L"display", L"fov", 1.0);
    if (!(g_fov >= 0.5 && g_fov <= 2.0)) g_fov = 1.0;
    if (g_widescreen || g_fov != 1.0) {
        if (RedirectCall(kSetViewScaleCall, kSetViewScale, (void*)ViewScaleHook, "wide-screen field of view"))
            LOGI("patch: wide-screen field of view %s, field-of-view factor %.2f", g_widescreen ? "on" : "off", g_fov);
    }
    if (pad::Enabled() && RedirectCall(kFlightInputCall, kClearControls, (void*)FlightInputHook, "controller as flight stick"))
        LOGI("patch: controller as flight stick on");
    if (pad::Enabled()) {
        int done = 0;
        for (DWORD site : kMenuInputCalls)
            if (RedirectCall(site, kMenuInput, (void*)MenuInputHook, "menus by controller")) ++done;
        if (done) LOGI("patch: menus by controller on (%d of %d places)", done, (int)(sizeof(kMenuInputCalls) / sizeof(kMenuInputCalls[0])));
    }
    {
        const std::wstring clouds = g_rt.ini.GetStr(L"graphics", L"clouds", L"");
        const bool off = _wcsicmp(clouds.c_str(), L"off") == 0;
        const BYTE with[5] = {0xB8, (BYTE)(off ? 0 : 1), 0x00, 0x00, 0x00};
        if (clouds.empty())
            LOGI("patch: the game's cloud layers as the game's own option says");
        else if (ReplaceCode(kDrawCloudsEntry, kCloudSwitchRead, with, sizeof(with), "cloud layers as the launcher says"))
            LOGI("patch: the game's cloud layers %s", off ? "off" : "on");
    }
}

}  // namespace hw::patches
