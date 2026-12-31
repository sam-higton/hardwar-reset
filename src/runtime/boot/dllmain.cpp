// Entry point of the runtime DLL (installed as dinput8.dll beside HardwarW.exe).
//
// The game imports DINPUT8.dll, so Windows loads this DLL before the game's WinMain runs.
// At load we decide whether to be active (host is the known HardwarW.exe build) and, if so,
// redirect the game's LoadLibrary("DDRAW.DLL") to this module, which also exports
// DirectDrawCreate and DirectDrawEnumerateA. In any other host we only forward to the system DLLs.
#include <windows.h>
#include <mutex>

#include "runtime.h"
#include "boot/crash.h"
#include "boot/iat.h"
#include "patches/patches.h"

namespace hw {

Runtime g_rt;

// UIM.06 HardwarW.exe: PE link timestamp and image size.
static const DWORD kGameTimestamp = 0x41D9814A;
static const DWORD kGameImageSize = 0x253000;

HMODULE SystemDll(const wchar_t* name) {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n > MAX_PATH - 32) return nullptr;
    wcscat(path, L"\\");
    wcscat(path, name);
    return LoadLibraryW(path);
}

// ---- frame capture requests ------------------------------------------------------------
static std::mutex s_capMutex;
static std::wstring s_capName;
static bool s_capPending = false;

void RequestCapture(const std::wstring& name) {
    std::lock_guard<std::mutex> lock(s_capMutex);
    s_capName = name;
    s_capPending = true;
}

bool TakeCaptureRequest(std::wstring& name) {
    std::lock_guard<std::mutex> lock(s_capMutex);
    if (!s_capPending) return false;
    name = s_capName;
    s_capPending = false;
    return true;
}

std::wstring CapturePath(const std::wstring& name) {
    std::wstring dir = g_rt.ini.GetStr(L"debug", L"capture_dir", L"");
    if (dir.empty()) dir = g_rt.dir;
    if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    return dir + name + L".png";
}

// ---- LoadLibrary redirection --------------------------------------------------------------
static HMODULE(WINAPI* s_realLoadLibraryA)(LPCSTR) = nullptr;
static HMODULE(WINAPI* s_realLoadLibraryExA)(LPCSTR, HANDLE, DWORD) = nullptr;

static bool IsBareDdraw(LPCSTR name) {
    if (!name) return false;
    return _stricmp(name, "ddraw.dll") == 0 || _stricmp(name, "ddraw") == 0;
}

static HMODULE SelfAddRef() {
    // hand out a counted reference so the game's FreeLibrary stays balanced
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_rt.self, path, MAX_PATH);
    return LoadLibraryW(path);
}

static HMODULE WINAPI HookLoadLibraryA(LPCSTR name) {
    if (IsBareDdraw(name)) {
        LOGI("LoadLibraryA(\"%s\") redirected to the runtime", name);
        return SelfAddRef();
    }
    return s_realLoadLibraryA(name);
}

static HMODULE WINAPI HookLoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
    if (IsBareDdraw(name)) {
        LOGI("LoadLibraryExA(\"%s\") redirected to the runtime", name);
        return SelfAddRef();
    }
    return s_realLoadLibraryExA(name, file, flags);
}

// ---- start-up -----------------------------------------------------------------------------
static void OnAttach(HMODULE self) {
    g_rt.self = self;
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring p(path);
    g_rt.dir = p.substr(0, p.find_last_of(L"\\/") + 1);

    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring exe(path);
    g_rt.exeName = exe.substr(exe.find_last_of(L"\\/") + 1);
    g_rt.isGame = _wcsicmp(g_rt.exeName.c_str(), L"HardwarW.exe") == 0;
    if (!g_rt.isGame) return;  // any other host (the original manager, tools): stay a plain forwarder

    // Settings and log live beside the game. Test runs name another settings file in the
    // environment (tools/run-game.ps1), so they never touch the player's own; the log then goes
    // beside that file.
    std::wstring iniPath = g_rt.dir + L"hardwar-reset.ini";
    std::wstring logPath = g_rt.dir + L"hardwar-reset.log";
    wchar_t testIni[MAX_PATH];
    DWORD got = GetEnvironmentVariableW(L"HARDWAR_RESET_TEST_INI", testIni, MAX_PATH);
    if (got > 0 && got < MAX_PATH) {
        iniPath = testIni;
        logPath = iniPath.substr(0, iniPath.find_last_of(L"\\/") + 1) + L"hardwar-reset.log";
    }
    g_rt.ini.SetPath(iniPath);
    int level = g_rt.ini.GetInt(L"runtime", L"log", LOG_INFO);
    LogInit(logPath.c_str(), level);

    HMODULE exeMod = GetModuleHandleW(nullptr);
    auto* dos = (IMAGE_DOS_HEADER*)exeMod;
    auto* nt = (IMAGE_NT_HEADERS*)((BYTE*)exeMod + dos->e_lfanew);
    g_rt.knownBuild = nt->FileHeader.TimeDateStamp == kGameTimestamp && nt->OptionalHeader.SizeOfImage == kGameImageSize;
    LOGI("Hardwar Reset loaded into %s (timestamp %08X, image size %X, %s build)", Narrow(g_rt.exeName).c_str(),
         (unsigned)nt->FileHeader.TimeDateStamp, (unsigned)nt->OptionalHeader.SizeOfImage,
         g_rt.knownBuild ? "known UIM.06" : "UNKNOWN");

    std::wstring renderer = g_rt.ini.GetStr(L"runtime", L"renderer", L"d3d11");
    g_rt.ownRenderer = g_rt.knownBuild && _wcsicmp(renderer.c_str(), L"system") != 0;
    g_rt.trace = !g_rt.ownRenderer && g_rt.ini.GetBool(L"debug", L"trace", false);
    LOGI("renderer=%s trace=%d", g_rt.ownRenderer ? "d3d11" : "system", (int)g_rt.trace);
    crash::Install();
    patches::Apply();

    if (g_rt.ownRenderer && g_rt.ini.GetBool(L"display", L"dpi_aware", true)) {
        // use real pixels: must happen before the game creates its window
        if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
            LOGE("SetProcessDpiAwarenessContext failed (%u)", (unsigned)GetLastError());
    }

    if (g_rt.ownRenderer || g_rt.trace) {
        s_realLoadLibraryA = (HMODULE(WINAPI*)(LPCSTR))PatchImport(exeMod, "KERNEL32.dll", "LoadLibraryA", HookLoadLibraryA);
        s_realLoadLibraryExA =
            (HMODULE(WINAPI*)(LPCSTR, HANDLE, DWORD))PatchImport(exeMod, "KERNEL32.dll", "LoadLibraryExA", HookLoadLibraryExA);
        LOGI("import hooks: LoadLibraryA=%s LoadLibraryExA=%s", s_realLoadLibraryA ? "ok" : "MISSING",
             s_realLoadLibraryExA ? "ok" : "MISSING");
        if (!s_realLoadLibraryA) s_realLoadLibraryA = LoadLibraryA;
        if (!s_realLoadLibraryExA) s_realLoadLibraryExA = LoadLibraryExA;
    }
}

}  // namespace hw

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        hw::OnAttach(inst);
    } else if (reason == DLL_PROCESS_DETACH) {
        hw::LogFlush();
    }
    return TRUE;
}
