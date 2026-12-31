// dplayx.dll, placed beside the game.
//
// HardwarW.exe imports DPLAYX.dll in its import table, so Windows must load it before the game
// can start. On Windows 10 and 11 DirectPlay is an optional "legacy component". When it is not
// installed, the dplayx.dll in the system folder is only a placeholder ("DirectPlay Stub"): it
// has none of the DirectPlay functions and its only job is to stop the program and show the
// "Windows Features" install prompt. The game then never reaches its first line of code.
//
// The game only calls DirectPlay for multiplayer. This DLL satisfies the import and
//   - passes every call through to the real DirectPlay when the feature is installed
//     (multiplayer keeps working exactly as before);
//   - otherwise answers "DirectPlay is not available", so single-player starts normally.
//
// It never loads the placeholder: whether the system file is the real one is decided by reading
// its export table as data, without running any of its code.
#include <windows.h>
#include <unknwn.h>

namespace {

const HRESULT kDpErrUnavailable = (HRESULT)0x887700B4;   // DPERR_UNAVAILABLE

INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
HMODULE g_real = nullptr;

void SystemPath(wchar_t* out, size_t cap) {
    UINT n = GetSystemDirectoryW(out, (UINT)cap);          // SysWOW64 for this 32-bit process
    if (n == 0 || n + 12 >= cap) { out[0] = 0; return; }
    lstrcatW(out, L"\\dplayx.dll");
}

// True when the file exports DirectPlayCreate, i.e. it is the real library and not the placeholder.
bool HasRealExports(const wchar_t* path) {
    HMODULE img = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE);
    if (!img) return false;
    bool found = false;
    const BYTE* base = (const BYTE*)((ULONG_PTR)img & ~(ULONG_PTR)3);
    __try {
        auto dos = (const IMAGE_DOS_HEADER*)base;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            auto nt = (const IMAGE_NT_HEADERS32*)(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
                const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
                if (dir.VirtualAddress && dir.Size >= sizeof(IMAGE_EXPORT_DIRECTORY)) {
                    auto exp = (const IMAGE_EXPORT_DIRECTORY*)(base + dir.VirtualAddress);
                    auto names = (const DWORD*)(base + exp->AddressOfNames);
                    for (DWORD i = 0; i < exp->NumberOfNames && !found; ++i)
                        found = lstrcmpA((const char*)(base + names[i]), "DirectPlayCreate") == 0;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = false;
    }
    FreeLibrary(img);
    return found;
}

BOOL CALLBACK LoadReal(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t path[MAX_PATH + 16];
    SystemPath(path, MAX_PATH);
    if (path[0] && HasRealExports(path)) g_real = LoadLibraryW(path);
    return TRUE;
}

FARPROC Real(const char* name) {
    InitOnceExecuteOnce(&g_once, LoadReal, nullptr, nullptr);
    return g_real ? GetProcAddress(g_real, name) : nullptr;
}

}  // namespace

extern "C" {

HRESULT WINAPI DirectPlayCreate(GUID* guid, void** out, IUnknown* outer) {
    typedef HRESULT(WINAPI* Fn)(GUID*, void**, IUnknown*);
    if (auto f = (Fn)Real("DirectPlayCreate")) return f(guid, out, outer);
    if (out) *out = nullptr;
    return kDpErrUnavailable;
}

HRESULT WINAPI DirectPlayEnumerateA(void* callback, void* context) {
    typedef HRESULT(WINAPI* Fn)(void*, void*);
    if (auto f = (Fn)Real("DirectPlayEnumerateA")) return f(callback, context);
    return kDpErrUnavailable;
}

HRESULT WINAPI DirectPlayEnumerateW(void* callback, void* context) {
    typedef HRESULT(WINAPI* Fn)(void*, void*);
    if (auto f = (Fn)Real("DirectPlayEnumerateW")) return f(callback, context);
    return kDpErrUnavailable;
}

HRESULT WINAPI DirectPlayEnumerate(void* callback, void* context) {
    typedef HRESULT(WINAPI* Fn)(void*, void*);
    if (auto f = (Fn)Real("DirectPlayEnumerate")) return f(callback, context);
    return kDpErrUnavailable;
}

HRESULT WINAPI DirectPlayLobbyCreateA(GUID* guid, void** out, IUnknown* outer, void* data, DWORD size) {
    typedef HRESULT(WINAPI* Fn)(GUID*, void**, IUnknown*, void*, DWORD);
    if (auto f = (Fn)Real("DirectPlayLobbyCreateA")) return f(guid, out, outer, data, size);
    if (out) *out = nullptr;
    return kDpErrUnavailable;
}

HRESULT WINAPI DirectPlayLobbyCreateW(GUID* guid, void** out, IUnknown* outer, void* data, DWORD size) {
    typedef HRESULT(WINAPI* Fn)(GUID*, void**, IUnknown*, void*, DWORD);
    if (auto f = (Fn)Real("DirectPlayLobbyCreateW")) return f(guid, out, outer, data, size);
    if (out) *out = nullptr;
    return kDpErrUnavailable;
}

// Asked by the runtime (dinput8.dll) and the launcher: 1 when real DirectPlay is installed.
int WINAPI HwrtDirectPlayInstalled() {
    InitOnceExecuteOnce(&g_once, LoadReal, nullptr, nullptr);
    return g_real ? 1 : 0;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(self);
    return TRUE;
}

}  // extern "C"
