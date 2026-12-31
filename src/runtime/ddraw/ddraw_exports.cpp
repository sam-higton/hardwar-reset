// DirectDrawCreate / DirectDrawEnumerateA as the game finds them after its LoadLibrary("DDRAW.DLL")
// has been redirected to this module.
//
// With renderer=d3d11 the game gets our own DirectDraw (ddraw/dd.h). With renderer=system, or if
// Direct3D 11 cannot be used, the calls go to Windows' DirectDraw untouched (optionally traced).
#include <windows.h>
#include <ddraw.h>

#include "ddraw/dd.h"
#include "runtime.h"
#include "trace/trace.h"

namespace hw {

static HMODULE s_sysDdraw = nullptr;

static FARPROC SysDdrawProc(const char* name) {
    if (!s_sysDdraw) s_sysDdraw = SystemDll(L"ddraw.dll");
    return s_sysDdraw ? GetProcAddress(s_sysDdraw, name) : nullptr;
}

// Decided once, at the game's first DirectDraw call.
static bool UseOwnRenderer() {
    static int decided = -1;
    if (decided < 0) {
        decided = g_rt.ownRenderer && dd::BackendAvailable() ? 1 : 0;
        if (g_rt.ownRenderer && !decided) {
            LOGE("renderer: falling back to Windows' DirectDraw");
            g_rt.ownRenderer = false;
        }
    }
    return decided == 1;
}

}  // namespace hw

extern "C" HRESULT WINAPI DirectDrawCreate(GUID* guid, LPDIRECTDRAW* out, IUnknown* outer) {
    if (hw::UseOwnRenderer()) {
        if (!out) return DDERR_INVALIDPARAMS;
        HRESULT hr = hw::dd::CreateDirectDraw((void**)out);
        LOGI("DirectDrawCreate (own renderer) -> %08X", (unsigned)hr);
        return hr;
    }
    using Fn = HRESULT(WINAPI*)(GUID*, LPDIRECTDRAW*, IUnknown*);
    Fn real = (Fn)hw::SysDdrawProc("DirectDrawCreate");
    if (!real) return DDERR_GENERIC;
    HRESULT hr = real(guid, out, outer);
    LOGI("DirectDrawCreate (system) -> %08X", (unsigned)hr);
    if (SUCCEEDED(hr) && hw::g_rt.trace && out && *out) hw::trace::HookDirectDraw(*out);
    return hr;
}

extern "C" HRESULT WINAPI DirectDrawEnumerateA(LPDDENUMCALLBACKA callback, LPVOID context) {
    if (hw::UseOwnRenderer()) {
        if (!callback) return DDERR_INVALIDPARAMS;
        char desc[] = "Primary Display Driver", name[] = "display";
        callback(nullptr, desc, name, context);
        return DD_OK;
    }
    using Fn = HRESULT(WINAPI*)(LPDDENUMCALLBACKA, LPVOID);
    Fn real = (Fn)hw::SysDdrawProc("DirectDrawEnumerateA");
    if (!real) return DDERR_GENERIC;
    HRESULT hr = real(callback, context);
    LOGI("DirectDrawEnumerateA (system) -> %08X", (unsigned)hr);
    return hr;
}
