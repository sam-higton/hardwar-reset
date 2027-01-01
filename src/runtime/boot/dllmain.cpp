// Entry point of the runtime DLL (installed as dinput8.dll beside HardwarW.exe).
//
// The game imports DINPUT8.dll, so Windows loads this DLL before the game's WinMain runs.
// At load we decide whether to be active (host is the known HardwarW.exe build) and, if so,
// redirect the game's LoadLibrary("DDRAW.DLL") to this module, which also exports
// DirectDrawCreate and DirectDrawEnumerateA. In any other host we only forward to the system DLLs.
#include <windows.h>
#include <algorithm>
#include <map>
#include <mutex>
#include <string>

#include "runtime.h"
#include "boot/crash.h"
#include "boot/iat.h"
#include "patches/patches.h"
#include "scene/scene.h"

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

// [debug] mute=1 (test runs): the game loads DirectSound by name when it starts its sound
// system, menu clicks included; without it the game runs silent, as on a machine with no
// sound card. Nothing outside this process changes, so nothing is left muted afterwards.
static bool s_mute = false;

static bool BlockedForMute(LPCSTR name) {
    if (!s_mute || !name) return false;
    if (_stricmp(name, "dsound.dll") != 0 && _stricmp(name, "dsound") != 0) return false;
    LOGI("mute: the game's request for %s is refused, so it runs without sound", name);
    SetLastError(ERROR_MOD_NOT_FOUND);
    return true;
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
    if (BlockedForMute(name)) return nullptr;
    return s_realLoadLibraryA(name);
}

static HMODULE WINAPI HookLoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags) {
    if (IsBareDdraw(name)) {
        LOGI("LoadLibraryExA(\"%s\") redirected to the runtime", name);
        return SelfAddRef();
    }
    if (BlockedForMute(name)) return nullptr;
    return s_realLoadLibraryExA(name, file, flags);
}

// ---- test runs: the game's settings without the registry ------------------------------------
// The game keeps its settings (resolution, sound, videos) in the registry, and writes some back.
// A test run needs its own values, and must not put them where the player's game would read
// them: the player may be playing, or starting the game, while a test runs. So in a test run
// ([testreg] enabled=1 in the test settings file, see tools/run-game.ps1) the game is handed the
// values of that section in place of the registry's, and whatever it writes stays in this
// process. Everything not listed there it still reads from the registry as usual.
static bool s_testReg = false;
static std::mutex s_testRegMutex;
static std::map<std::string, DWORD> s_testRegWritten;
static LSTATUS(WINAPI* s_realRegQueryValueExA)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD) = nullptr;

static std::string LowerName(LPCSTR name) {
    std::string s(name);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

static bool TestRegValue(LPCSTR name, DWORD* out) {
    if (!name || !*name) return false;
    {
        std::lock_guard<std::mutex> lock(s_testRegMutex);
        auto it = s_testRegWritten.find(LowerName(name));
        if (it != s_testRegWritten.end()) {
            *out = it->second;
            return true;
        }
    }
    std::wstring v = g_rt.ini.GetStr(L"testreg", Widen(name).c_str(), L"");
    if (v.empty()) return false;
    *out = (DWORD)wcstoul(v.c_str(), nullptr, 0);
    return true;
}

static LSTATUS WINAPI HookRegQueryValueExA(HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size) {
    DWORD v;
    if (!TestRegValue(name, &v)) {
        // a text (the game's folders), where the launcher of a test run wrote one
        std::wstring text = name && *name ? g_rt.ini.GetStr(L"testreg.text", Widen(name).c_str(), L"") : L"";
        if (text.empty()) return s_realRegQueryValueExA(key, name, reserved, type, data, size);
        std::string bytes = Narrow(text);
        DWORD need = (DWORD)bytes.size() + 1;
        if (type) *type = REG_SZ;
        LSTATUS found = ERROR_SUCCESS;
        if (data) {
            if (size && *size >= need) memcpy(data, bytes.c_str(), need);
            else found = ERROR_MORE_DATA;
        }
        if (size) *size = need;
        return found;
    }
    if (type) *type = REG_DWORD;
    LSTATUS result = ERROR_SUCCESS;
    if (data) {
        if (size && *size >= sizeof(DWORD)) memcpy(data, &v, sizeof(DWORD));
        else result = ERROR_MORE_DATA;
    }
    if (size) *size = sizeof(DWORD);
    return result;
}

static LSTATUS WINAPI HookRegSetValueExA(HKEY, LPCSTR name, DWORD, DWORD type, const BYTE* data, DWORD size) {
    if (name && *name && type == REG_DWORD && data && size >= sizeof(DWORD)) {
        DWORD v;
        memcpy(&v, data, sizeof(DWORD));
        std::lock_guard<std::mutex> lock(s_testRegMutex);
        s_testRegWritten[LowerName(name)] = v;   // the game reads back what it wrote
    }
    return ERROR_SUCCESS;   // nothing reaches the registry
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
    LOGI("renderer=%s trace=%d", g_rt.ownRenderer ? Narrow(renderer).c_str() : "system", (int)g_rt.trace);
    crash::Install();
    patches::Apply();
    scene::ProbeApply();
    scene::CaptureApply();

    if (g_rt.ownRenderer && g_rt.ini.GetBool(L"display", L"dpi_aware", true)) {
        // use real pixels: must happen before the game creates its window
        if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
            LOGE("SetProcessDpiAwarenessContext failed (%u)", (unsigned)GetLastError());
    }

    s_mute = g_rt.ini.GetBool(L"debug", L"mute", false);
    if (g_rt.ownRenderer || g_rt.trace || s_mute) {
        s_realLoadLibraryA = (HMODULE(WINAPI*)(LPCSTR))PatchImport(exeMod, "KERNEL32.dll", "LoadLibraryA", HookLoadLibraryA);
        s_realLoadLibraryExA =
            (HMODULE(WINAPI*)(LPCSTR, HANDLE, DWORD))PatchImport(exeMod, "KERNEL32.dll", "LoadLibraryExA", HookLoadLibraryExA);
        LOGI("import hooks: LoadLibraryA=%s LoadLibraryExA=%s", s_realLoadLibraryA ? "ok" : "MISSING",
             s_realLoadLibraryExA ? "ok" : "MISSING");
        if (!s_realLoadLibraryA) s_realLoadLibraryA = LoadLibraryA;
        if (!s_realLoadLibraryExA) s_realLoadLibraryExA = LoadLibraryExA;
    }

    // only a test run's own settings file can ask for this
    s_testReg = got > 0 && got < MAX_PATH && g_rt.ini.GetBool(L"testreg", L"enabled", false);
    if (s_testReg) {
        s_realRegQueryValueExA =
            (LSTATUS(WINAPI*)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD))PatchImport(exeMod, "ADVAPI32.dll", "RegQueryValueExA", HookRegQueryValueExA);
        void* set = PatchImport(exeMod, "ADVAPI32.dll", "RegSetValueExA", HookRegSetValueExA);
        LOGI("test run: the game's settings come from [testreg] (read=%s), and its registry writes are kept in this process (write=%s)",
             s_realRegQueryValueExA ? "ok" : "MISSING", set ? "ok" : "MISSING");
        if (!s_realRegQueryValueExA) s_realRegQueryValueExA = RegQueryValueExA;
        // the runtime's own reads of the game's settings get the same values as the game does
        gamereg::SetTestValues([](const wchar_t* name, int& out) {
            DWORD v;
            if (!TestRegValue(Narrow(name).c_str(), &v)) return false;
            out = (int)v;
            return true;
        });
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
