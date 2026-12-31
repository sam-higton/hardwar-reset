#pragma once
// Process-wide state of the runtime DLL.
#include <windows.h>
#include <string>

#include "common/config.h"
#include "common/log.h"

namespace hw {

struct Runtime {
    HMODULE self = nullptr;
    std::wstring dir;          // folder this DLL lives in (the game folder), with trailing backslash
    std::wstring exeName;      // host executable file name
    bool isGame = false;       // host is HardwarW.exe
    bool knownBuild = false;   // host matches the UIM.06 build the patches were written for
    bool ownRenderer = false;  // our DirectDraw/Direct3D implementation is active
    bool trace = false;        // log the game's calls into the system DirectDraw (system renderer only)
    HWND gameWindow = nullptr; // the game's main window (learned from its SetCooperativeLevel calls)
    // Frame counters kept by whichever renderer presents (the tracer or our own); read by the test script.
    volatile LONG framesPresented = 0;
    volatile LONG lastFrameHadScene = 0;   // 1 when the most recently presented frame contained 3D drawing
    Ini ini;
};

extern Runtime g_rt;

// Loads a DLL from the Windows system directory by full path (never our own copy beside the exe).
HMODULE SystemDll(const wchar_t* name);

// Frame capture requests (from the input script or a hotkey); consumed by whichever renderer presents.
void RequestCapture(const std::wstring& name);
bool TakeCaptureRequest(std::wstring& name);
std::wstring CapturePath(const std::wstring& name);

}  // namespace hw
