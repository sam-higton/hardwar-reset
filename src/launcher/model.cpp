#include "launcher/model.h"

#include <shlwapi.h>

#include "launcher/resource.h"

#include <algorithm>
#include <cwctype>
#include <numeric>

namespace hw::launcher {

Model g_m;

namespace {

const DWORD kGameTimestamp = 0x41D9814A;   // HardwarW.exe, UIM.06
const DWORD kGameImageSize = 0x00253000;

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring OwnDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

std::wstring NoTrailingSlash(std::wstring p) {
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

bool IsKnownExe(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BYTE head[1024] = {};
    DWORD got = 0;
    ReadFile(f, head, sizeof(head), &got, nullptr);
    CloseHandle(f);
    if (got < sizeof(IMAGE_DOS_HEADER)) return false;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)head;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || (DWORD)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) > got) return false;
    const IMAGE_NT_HEADERS32* nt = (const IMAGE_NT_HEADERS32*)(head + dos->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp == kGameTimestamp && nt->OptionalHeader.SizeOfImage == kGameImageSize;
}

std::wstring OwnPath() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, n);
}

bool SameDir(const std::wstring& a, const std::wstring& b) { return _wcsicmp(NoTrailingSlash(a).c_str(), NoTrailingSlash(b).c_str()) == 0; }

// A test run names its own settings file in the environment (HARDWAR_RESET_TEST_INI), and a game
// started from here inherits that. With "[testreg] enabled=1" in it, the file also stands in for
// the registry: what the launcher would write there goes to the file instead, and the runtime
// hands it to the game (dllmain.cpp). A test then changes nothing of the player's.
std::wstring g_testIni;   // the test run's settings file, if this is one
bool g_testReg = false;   // ... and it stands in for the registry
void TestSetup() {
    static bool done = false;
    if (done) return;
    done = true;
    wchar_t path[MAX_PATH];
    DWORD got = GetEnvironmentVariableW(L"HARDWAR_RESET_TEST_INI", path, MAX_PATH);
    if (got == 0 || got >= MAX_PATH) return;
    g_testIni = path;
    g_testReg = GetPrivateProfileIntW(L"testreg", L"enabled", 0, path) != 0;
    if (g_testReg) gamereg::SetTestFile(g_testIni);
}

// Our own settings key: only where the game is.
const wchar_t kOwnKey[] = L"Software\\Hardwar Reset";
std::wstring StoredGameDir() {
    TestSetup();
    if (g_testReg) {
        wchar_t chosen[MAX_PATH * 2];
        GetPrivateProfileStringW(L"testreg.own", L"GameDir", L"<unset>", chosen, MAX_PATH * 2, g_testIni.c_str());
        if (wcscmp(chosen, L"<unset>") != 0) return NoTrailingSlash(chosen);
    }
    wchar_t buf[MAX_PATH * 2];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kOwnKey, L"GameDir", RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return L"";
    return NoTrailingSlash(buf);
}
void StoreGameDir(const std::wstring& dir) {
    TestSetup();
    if (g_testReg) {
        WritePrivateProfileStringW(L"testreg.own", L"GameDir", dir.c_str(), g_testIni.c_str());
        return;
    }
    if (dir.empty()) RegDeleteKeyValueW(HKEY_CURRENT_USER, kOwnKey, L"GameDir");
    else RegSetKeyValueW(HKEY_CURRENT_USER, kOwnKey, L"GameDir", REG_SZ, dir.c_str(), (DWORD)((dir.size() + 1) * sizeof(wchar_t)));
}

std::wstring LastErrorText(DWORD code) {
    wchar_t buf[256] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buf, 256, nullptr);
    std::wstring s = buf;
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s;
}

bool IsOurProduct(const std::wstring& product) { return product == L"Hardwar Reset" || product == L"Hardwar Runtime"; }   // the second: its name before 0.2

// ProductName and ProductVersion from a file's version resource
bool VersionStrings(const std::wstring& path, std::wstring& product, std::wstring& version) {
    DWORD handle = 0, size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size) return false;
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
    wchar_t* text = nullptr;
    UINT len = 0;
    if (VerQueryValueW(data.data(), L"\\StringFileInfo\\040904b0\\ProductName", (void**)&text, &len) && text) product = text;
    if (VerQueryValueW(data.data(), L"\\StringFileInfo\\040904b0\\ProductVersion", (void**)&text, &len) && text) version = text;
    return true;
}

void ListDisplays() {
    g_m.displays.clear();
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM) -> BOOL {
        MONITORINFOEXW mi;
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(m, &mi)) return TRUE;
        Display d;
        d.device = mi.szDevice;
        d.w = mi.rcMonitor.right - mi.rcMonitor.left;
        d.h = mi.rcMonitor.bottom - mi.rcMonitor.top;
        d.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        if (d.primary) g_m.displays.insert(g_m.displays.begin(), d);
        else g_m.displays.push_back(d);
        return TRUE;
    }, 0);
    if (g_m.displays.empty()) {
        Display d;
        d.w = GetSystemMetrics(SM_CXSCREEN);
        d.h = GetSystemMetrics(SM_CYSCREEN);
        d.primary = true;
        g_m.displays.push_back(d);
    }
}

}  // namespace

void Locate() {
    TestSetup();
    // 1. the folder the player chose, 2. beside this program (the normal case), 3. where the
    // game's own settings say, 4. the usual Steam folder
    struct Candidate {
        std::wstring dir;
        int by;
    };
    std::vector<Candidate> candidates;
    g_m.chosenDir = StoredGameDir();
    if (!g_m.chosenDir.empty()) candidates.push_back({g_m.chosenDir, 1});
    candidates.push_back({OwnDir(), 2});
    std::wstring reg;
    if (gamereg::GetStr(L"RunPath", reg)) candidates.push_back({NoTrailingSlash(reg), 3});
    if (gamereg::GetStr(L"SourcePath", reg)) candidates.push_back({NoTrailingSlash(reg), 3});
    candidates.push_back({L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Hardwar", 4});
    g_m.gameDir.clear();
    g_m.foundBy = 0;
    for (const Candidate& c : candidates)
        if (FileExists(c.dir + L"\\HardwarW.exe")) {
            g_m.gameDir = c.dir;
            g_m.foundBy = c.by;
            break;
        }
    g_m.chosenMissing = !g_m.chosenDir.empty() && g_m.foundBy != 1;
    g_m.exeFound = !g_m.gameDir.empty();
    g_m.exeKnown = g_m.exeFound && IsKnownExe(g_m.gameDir + L"\\HardwarW.exe");
    // settings live in the game folder; a test run names another file in the environment
    std::wstring iniPath = (g_m.exeFound ? g_m.gameDir : OwnDir()) + L"\\hardwar-reset.ini";
    if (!g_testIni.empty()) iniPath = g_testIni;
    g_m.ini.SetPath(iniPath);

    g_m.runtimeInstalled = false;
    g_m.runtimeCurrent = false;
    g_m.runtimeVersion.clear();
    std::wstring own = OwnVersion();
    if (g_m.exeFound) {
        std::wstring product, version;
        if (VersionStrings(g_m.gameDir + L"\\dinput8.dll", product, version) && IsOurProduct(product)) {
            g_m.runtimeInstalled = true;
            g_m.runtimeVersion = version;
            g_m.runtimeCurrent = product == L"Hardwar Reset" && version == own;
        }
    }
    {
        std::wstring product, version;
        g_m.canInstall = g_m.exeFound && !SameDir(OwnDir(), g_m.gameDir) && VersionStrings(OwnDir() + L"\\dinput8.dll", product, version) &&
                         product == L"Hardwar Reset" && FileExists(OwnDir() + L"\\dplayx.dll");
    }

    std::wstring data;
    g_m.pathsOk = gamereg::GetStr(L"DataPath", data) && DirExists(NoTrailingSlash(data));
    g_m.pathsDir.clear();
    if (gamereg::GetStr(L"RunPath", reg)) g_m.pathsDir = NoTrailingSlash(reg);
    g_m.pathsMatch = g_m.exeFound && !g_m.pathsDir.empty() && SameDir(g_m.pathsDir, g_m.gameDir) && SameDir(data, g_m.gameDir + L"\\DATA");

    // Our dplayx.dll in the game folder knows whether Windows' real DirectPlay is there.
    g_m.directPlay = -1;
    if (g_m.exeFound) {
        std::wstring product, version, path = g_m.gameDir + L"\\dplayx.dll";
        if (VersionStrings(path, product, version) && IsOurProduct(product)) {
            if (HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) {
                typedef int(WINAPI * Fn)();
                if (Fn fn = (Fn)GetProcAddress(m, "HwrtDirectPlayInstalled")) g_m.directPlay = fn() ? 1 : 0;
                FreeLibrary(m);
            }
        }
    }
    ListDisplays();
}

std::wstring OwnVersion() {
    std::wstring product, version;
    VersionStrings(OwnPath(), product, version);
    return version;
}

// ---------------------------------------------------------------------------------------------
// The game folder.
// ---------------------------------------------------------------------------------------------
// The game finds its own files through these settings (the same ones its installer writes).
bool PointGameAtFolder(std::wstring& error) {
    if (!g_m.exeFound) {
        error = L"The game has not been found yet.";
        return false;
    }
    const std::wstring& d = g_m.gameDir;
    bool ok = gamereg::SetStr(L"SourcePath", d) && gamereg::SetStr(L"RunPath", d) && gamereg::SetStr(L"DataPath", d + L"\\DATA") &&
              gamereg::SetStr(L"DataPath2", d + L"\\DATA") && gamereg::SetStr(L"GDVPath", d + L"\\GDV") && gamereg::SetStr(L"GDVPath2", d + L"\\GDV") &&
              gamereg::SetStr(L"GDVPath3", d + L"\\GDV") && gamereg::SetStr(L"SavePath", d + L"\\Savegames");
    if (!ok) error = L"The game's settings could not be written.";
    Locate();
    return ok;
}

bool SetGameDir(const std::wstring& typed, std::wstring& error) {
    if (typed.empty()) {
        StoreGameDir(L"");
        Locate();
        return true;
    }
    std::wstring dir = typed;
    while (!dir.empty() && (dir.front() == L'"' || dir.front() == L' ')) dir.erase(dir.begin());
    while (!dir.empty() && (dir.back() == L'"' || dir.back() == L' ')) dir.pop_back();
    dir = NoTrailingSlash(dir);
    if (dir.size() > 12 && _wcsicmp(dir.c_str() + dir.size() - 12, L"HardwarW.exe") == 0) dir = NoTrailingSlash(dir.substr(0, dir.size() - 12));   // the program itself was named
    wchar_t full[MAX_PATH];
    DWORD n = GetFullPathNameW(dir.c_str(), MAX_PATH, full, nullptr);
    if (n > 0 && n < MAX_PATH) dir = NoTrailingSlash(full);
    if (!FileExists(dir + L"\\HardwarW.exe")) {
        error = L"HardwarW.exe is not in " + dir + L". Choose the folder the game is installed in.";
        return false;
    }
    StoreGameDir(dir);
    Locate();
    if (!g_m.pathsMatch) return PointGameAtFolder(error);
    return true;
}

namespace {

bool WriteDefaultSettings(const std::wstring& path) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_DEFAULT_INI), RT_RCDATA);
    if (!res) return false;
    HGLOBAL mem = LoadResource(nullptr, res);
    DWORD size = SizeofResource(nullptr, res);
    const void* data = mem ? LockResource(mem) : nullptr;
    if (!data || !size) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    bool ok = WriteFile(f, data, size, &wrote, nullptr) && wrote == size;
    CloseHandle(f);
    return ok;
}

}  // namespace

// ---- what the graphics can do ----------------------------------------------------------------

namespace {
GraphicsAnswered g_graphics;
HANDLE g_graphicsHelper = nullptr, g_graphicsSays = nullptr;
}  // namespace

void AskGraphics() {
    if (g_graphics.state != 0 && g_graphics.state != 3) return;
    std::wstring helper;
    for (const std::wstring& dir : {OwnDir(), g_m.gameDir}) {
        std::wstring product, version;
        if (helper.empty() && !dir.empty() && VersionStrings(dir + L"\\HardwarResetRender.exe", product, version) && product == L"Hardwar Reset")
            helper = dir + L"\\HardwarResetRender.exe";
    }
    if (helper.empty()) {
        g_graphics.state = 3;
        return;
    }
    g_graphics.state = 4;
    // its answer comes through a pipe; it has no window and makes no sound
    SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &inherit, 0)) return;
    SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write;
    PROCESS_INFORMATION pi = {};
    std::wstring command = L"\"" + helper + L"\" --probe";
    const BOOL started = CreateProcessW(helper.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(write);
    if (!started) {
        CloseHandle(read);
        return;
    }
    CloseHandle(pi.hThread);
    g_graphicsHelper = pi.hProcess;
    g_graphicsSays = read;
    g_graphics.state = 1;
}

const GraphicsAnswered& GraphicsAnswer() {
    AskGraphics();   // (again when there was no helper to ask: it may have been put in place since)
    if (g_graphics.state != 1) return g_graphics;
    g_graphics.state = 4;
    // The helper needs a fraction of a second; a graphics driver that is slow to load gets a few.
    if (WaitForSingleObject(g_graphicsHelper, 4000) == WAIT_OBJECT_0) {
        std::string text;
        char piece[512];
        DWORD got = 0;
        while (text.size() < 8192 && ReadFile(g_graphicsSays, piece, sizeof(piece), &got, nullptr) && got > 0) text.append(piece, got);
        bool any = false;
        for (size_t at = 0; at < text.size();) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(at, end - at);
            at = end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string name = line.substr(0, eq), value = line.substr(eq + 1);
            const std::wstring wide(value.begin(), value.end());
            if (name == "vulkan") {
                g_graphics.vulkan = value == "1";
                any = true;
            } else if (name == "rays") {
                g_graphics.rays = value == "1";
            } else if (name == "card") {
                g_graphics.card = wide;
            } else if (name == "why") {
                g_graphics.why = wide;
            }
        }
        if (any) g_graphics.state = 2;
    } else {
        TerminateProcess(g_graphicsHelper, 1);
    }
    CloseHandle(g_graphicsHelper);
    CloseHandle(g_graphicsSays);
    g_graphicsHelper = g_graphicsSays = nullptr;
    return g_graphics;
}

bool InstallRuntime(std::wstring& error) {
    if (!g_m.exeFound) {
        error = L"The game has not been found yet.";
        return false;
    }
    // The render helper goes along when it is here; the game runs without it (the renderer
    // inside the runtime is used then).
    std::vector<const wchar_t*> files = {L"dinput8.dll", L"dplayx.dll"};
    std::wstring from = OwnDir(), to = g_m.gameDir;
    if (!SameDir(from, to)) {
        {
            std::wstring product, version;
            if (VersionStrings(from + L"\\HardwarResetRender.exe", product, version) && product == L"Hardwar Reset") files.push_back(L"HardwarResetRender.exe");
        }
        // look before touching anything: ours must be here, and nobody else's file may be in the way there
        for (const wchar_t* f : files) {
            std::wstring product, version;
            if (!VersionStrings(from + L"\\" + f, product, version) || product != L"Hardwar Reset") {
                error = std::wstring(f) + L" is not beside HardwarReset.exe, so there is nothing to copy. Keep HardwarReset.exe, dinput8.dll and dplayx.dll together.";
                return false;
            }
            if (FileExists(to + L"\\" + f) && (!VersionStrings(to + L"\\" + f, product, version) || !IsOurProduct(product))) {
                error = std::wstring(f) + L" in the game folder belongs to something else (another fix or wrapper). Nothing was changed; move that file away first if you want Hardwar Reset there.";
                return false;
            }
        }
        for (const wchar_t* f : files) {
            if (!CopyFileW((from + L"\\" + f).c_str(), (to + L"\\" + f).c_str(), FALSE)) {
                error = std::wstring(f) + L" could not be copied into the game folder: " + LastErrorText(GetLastError()) + L".";
                Locate();
                return false;
            }
        }
    }
    std::wstring ini = to + L"\\hardwar-reset.ini", before = to + L"\\hardwar-rt.ini";
    if (!FileExists(ini)) {
        if (FileExists(before)) MoveFileW(before.c_str(), ini.c_str());   // settings from before the rename
        else WriteDefaultSettings(ini);                                    // not essential: without the file the defaults apply
    }
    Locate();
    if (!g_m.runtimeInstalled) {
        error = L"The files are not in the game folder. Copy dinput8.dll and dplayx.dll there by hand.";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// The wordmark. Bitmap 157 in Hardman.exe is the manager's side picture: flat cream letters and
// an orange bracket on tan, with nothing else in those two colours in its upper part.
// ---------------------------------------------------------------------------------------------
bool LoadWordmark(Wordmark& out) {
    if (!g_m.exeFound) return false;
    HMODULE m = LoadLibraryExW((g_m.gameDir + L"\\Hardman.exe").c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!m) return false;
    bool ok = false;
    HRSRC res = FindResourceW(m, MAKEINTRESOURCEW(157), RT_BITMAP);
    DWORD size = res ? SizeofResource(m, res) : 0;
    const BYTE* data = res ? (const BYTE*)LockResource(LoadResource(m, res)) : nullptr;
    if (data && size > sizeof(BITMAPINFOHEADER)) {
        const BITMAPINFOHEADER* bi = (const BITMAPINFOHEADER*)data;
        int w = bi->biWidth, h = std::abs(bi->biHeight);
        bool bottomUp = bi->biHeight > 0;
        DWORD colours = bi->biClrUsed ? bi->biClrUsed : 256;
        DWORD stride = ((DWORD)w + 3) & ~3u;
        DWORD pixelsAt = bi->biSize + colours * 4;
        if (bi->biBitCount == 8 && bi->biCompression == BI_RGB && w >= 100 && w <= 1024 && h >= 60 && h <= 1024 && colours <= 256 &&
            pixelsAt + stride * (DWORD)h <= size) {
            const RGBQUAD* palette = (const RGBQUAD*)(data + bi->biSize);
            auto is = [&](BYTE index, int r, int g, int b) {
                if (index >= colours) return false;
                const RGBQUAD& c = palette[index];
                return std::abs(c.rgbRed - r) <= 8 && std::abs(c.rgbGreen - g) <= 8 && std::abs(c.rgbBlue - b) <= 8;
            };
            int top = h * 70 / 190;   // the wordmark sits in the upper part; the emblem below it is left out
            std::vector<BYTE> kind((size_t)w * top, 0);
            int x0 = w, y0 = top, x1 = -1, y1 = -1;
            for (int y = 0; y < top; ++y) {
                const BYTE* row = data + pixelsAt + stride * (DWORD)(bottomUp ? h - 1 - y : y);
                for (int x = 0; x < w; ++x) {
                    BYTE k = is(row[x], 255, 251, 240) ? 1 : is(row[x], 247, 132, 33) ? 2 : 0;
                    kind[(size_t)y * w + x] = k;
                    if (k) {
                        x0 = std::min(x0, x);
                        x1 = std::max(x1, x);
                        y0 = std::min(y0, y);
                        y1 = std::max(y1, y);
                    }
                }
            }
            if (x1 - x0 >= 80 && y1 - y0 >= 16) {
                out.w = x1 - x0 + 1;
                out.h = y1 - y0 + 1;
                out.letters.assign((size_t)out.w * out.h, 0);
                out.bracket.assign((size_t)out.w * out.h, 0);
                for (int y = 0; y < out.h; ++y)
                    for (int x = 0; x < out.w; ++x) {
                        BYTE k = kind[(size_t)(y + y0) * w + (x + x0)];
                        if (k == 1) out.letters[(size_t)y * out.w + x] = 255;
                        if (k == 2) out.bracket[(size_t)y * out.w + x] = 255;
                    }
                ok = true;
            }
        }
    }
    FreeLibrary(m);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// Saved worlds.
// ---------------------------------------------------------------------------------------------
std::wstring SaveDir() {
    std::wstring dir;
    if (gamereg::GetStr(L"SavePath", dir) && !dir.empty()) return NoTrailingSlash(dir);
    return g_m.gameDir + L"\\Savegames";
}

std::vector<SaveFile> ListSaves() {
    std::vector<SaveFile> out;
    std::wstring dir = SaveDir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.sav").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring file = fd.cFileName;
        if (file.size() < 5 || file[0] == L'~') continue;   // "~Net.sav" is the game's own network scratch file
        SaveFile s;
        s.path = dir + L"\\" + file;
        s.name = file.substr(0, file.size() - 4);
        s.time = fd.ftLastWriteTime;
        out.push_back(s);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const SaveFile& a, const SaveFile& b) { return CompareFileTime(&a.time, &b.time) > 0; });
    return out;
}

std::wstring NextWorldName() {
    std::wstring dir = SaveDir();
    for (int i = 1; i < 1000; ++i) {
        std::wstring name = L"World " + std::to_wstring(i);
        if (!FileExists(dir + L"\\" + name + L".sav")) return name;
    }
    return L"World";
}

std::wstring CleanWorldName(const std::wstring& typed) {
    std::wstring out;
    for (wchar_t c : typed) {
        if (c < 32 || c > 126) continue;                      // the game's file handling is plain ASCII
        if (wcschr(L"\\/:*?\"<>|", c)) continue;
        out.push_back(c);
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    size_t start = out.find_first_not_of(L' ');
    out = start == std::wstring::npos ? L"" : out.substr(start);
    if (out.size() > 4 && _wcsicmp(out.c_str() + out.size() - 4, L".sav") == 0) out.resize(out.size() - 4);
    if (out.size() > 40) out.resize(40);
    return out;
}

// ---------------------------------------------------------------------------------------------
// Starting the game and the original manager.
// ---------------------------------------------------------------------------------------------
static bool Start(const std::wstring& exe, const std::wstring& arguments, HANDLE* process, std::wstring& error) {
    if (!g_m.exeFound) {
        error = L"The game was not found.";
        return false;
    }
    std::wstring path = g_m.gameDir + L"\\" + exe;
    if (!FileExists(path)) {
        error = exe + L" is not in the game folder.";
        return false;
    }
    std::wstring cmd = L"\"" + path + L"\"";
    if (!arguments.empty()) cmd += L" " + arguments;
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(path.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_m.gameDir.c_str(), &si, &pi)) {
        DWORD code = GetLastError();
        wchar_t msg[256] = L"";
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, msg, 256, nullptr);
        error = L"Could not start " + exe + L": " + msg;
        return false;
    }
    CloseHandle(pi.hThread);
    if (process) *process = pi.hProcess;
    else CloseHandle(pi.hProcess);
    return true;
}

bool StartGame(const std::wstring& arguments, HANDLE* process, std::wstring& error) { return Start(L"HardwarW.exe", arguments, process, error); }
bool StartManager(std::wstring& error) { return Start(L"Hardman.exe", L"", nullptr, error); }

// ---------------------------------------------------------------------------------------------
// Display choices.
// ---------------------------------------------------------------------------------------------
const Display& ChosenDisplay() {
    std::wstring want = g_m.ini.GetStr(L"display", L"monitor", L"");
    for (const Display& d : g_m.displays)
        if (!want.empty() && _wcsicmp(d.device.c_str(), want.c_str()) == 0) return d;
    return g_m.displays.front();   // the primary one
}

std::wstring ShapeSetting() {
    std::wstring s = g_m.ini.GetStr(L"launcher", L"shape", L"auto");
    for (const wchar_t* known : {L"4:3", L"16:10", L"16:9", L"21:9", L"32:9"})
        if (s == known) return s;
    return L"auto";
}

void PictureShape(int& p, int& q) {
    std::wstring s = ShapeSetting();
    if (s == L"4:3") p = 4, q = 3;
    else if (s == L"16:10") p = 8, q = 5;
    else if (s == L"16:9") p = 16, q = 9;
    else if (s == L"21:9") p = 64, q = 27;   // what "21:9" screens really are (2560x1080, 5120x2160)
    else if (s == L"32:9") p = 32, q = 9;
    else {
        const Display& d = ChosenDisplay();
        int g = std::gcd(d.w, d.h);
        p = d.w / (g ? g : 1);
        q = d.h / (g ? g : 1);
        // 3440x1440 and similar: close enough to 21:9 that the simple fraction is too coarse to be useful
        if (q > 200) {
            p = d.w;
            q = d.h;
        }
    }
}

// The game takes any size up to 2048 wide. Offered: sizes of exactly the wanted shape (so the
// picture fills the screen with nothing left over) near a set of familiar heights.
std::vector<Size> GameSizes(int p, int q) {
    static const int targets[] = {432, 480, 540, 600, 720, 810, 864, 900, 1080, 1200, 1440, 1536};
    const int maxW = 2048, maxH = 1536, minW = 640, minH = 400;
    std::vector<Size> out;
    auto add = [&](int w, int h) {
        if (w < minW || w > maxW || h < minH || h > maxH) return;
        for (const Size& s : out)
            if (s.w == w && s.h == h) return;
        out.push_back({w, h});
    };
    const int unit = (p % 2 || q % 2) ? 2 : 1;   // keep both numbers even
    for (int t : targets) {
        int k = (int)((double)t / (q * unit) + 0.5) * unit;
        if (k > 0 && std::abs(k * q - t) * 20 <= t) add(k * p, k * q);        // within 5% of the familiar height
        else if (q > 200) add((int)((double)t * p / q / 2 + 0.5) * 2, t);     // odd shapes: nearest even width
    }
    int k = std::min(maxW / p, maxH / q) / unit * unit;   // and the largest the game can do
    if (k > 0) add(k * p, k * q);
    if (out.empty()) add(1024, 768);
    std::sort(out.begin(), out.end(), [](const Size& a, const Size& b) { return a.h < b.h; });
    return out;
}

std::vector<Size> WindowSizes(int p, int q) {
    const Display& d = ChosenDisplay();
    std::vector<Size> out;
    for (int h : {480, 540, 720, 900, 1080, 1200, 1440, 1620, 1800, 2160}) {
        int w = (int)((double)h * p / q + 0.5);
        int k = (int)((double)h / q + 0.5);   // exactly the picture's shape when a size close by is
        if (k > 0 && std::abs(k * q - h) * 20 <= h) {
            w = k * p;
            h = k * q;
        }
        if (w > d.w || h > d.h) continue;
        if (!out.empty() && out.back().w == w && out.back().h == h) continue;
        out.push_back({w, h});
    }
    if (out.empty()) out.push_back({d.w * 3 / 4, d.h * 3 / 4});
    return out;
}

int NearestByHeight(const std::vector<Size>& sizes, int height) {
    int best = 0;
    for (int i = 1; i < (int)sizes.size(); ++i)
        if (std::abs(sizes[i].h - height) < std::abs(sizes[best].h - height)) best = i;
    return best;
}

void ApplyDisplay() {
    int p, q;
    PictureShape(p, q);
    std::vector<Size> game = GameSizes(p, q);
    const Size& g = game[NearestByHeight(game, g_m.ini.GetInt(L"launcher", L"game_height", 720))];
    gamereg::SetInt(L"ResolutionX", g.w);
    gamereg::SetInt(L"ResolutionY", g.h);

    std::vector<Size> wins = WindowSizes(p, q);
    const Size& w = wins[NearestByHeight(wins, g_m.ini.GetInt(L"launcher", L"window_height", 720))];
    g_m.ini.SetInt(L"display", L"window_width", w.w);
    g_m.ini.SetInt(L"display", L"window_height", w.h);

    // With the runtime's renderer the window is the runtime's business and the game is told
    // "full screen" (its own windowed mode draws through GDI). The fallback uses the game's own modes.
    bool window = g_m.ini.GetStr(L"display", L"mode", L"borderless") == L"window";
    bool own = _wcsicmp(g_m.ini.GetStr(L"runtime", L"renderer", L"d3d11").c_str(), L"system") != 0;
    gamereg::SetInt(L"Windowed", own ? 0 : (window ? 1 : 0));
}

}  // namespace hw::launcher
