// HardwarResetRender.exe: the render helper.
//
// Hardwar is a 32-bit program; this one is 64-bit, so that the renderer can use what graphics
// drivers keep for 64-bit programs (hardware ray tracing). The runtime inside the game starts
// it and hands it the game's drawing as a stream of commands (gfx/render_stream.h); it draws
// into the game's own window and ends when the game does.
//
//   --live <mapping> <data event> <reply event> <game process>   started by the game (handles, in hex)
//   --replay <file>                                               play a recording, without the game
//   --probe                                                       say whether Vulkan and ray tracing can be used here (for the launcher)
//
//   --backend d3d11|vulkan      the renderer to use (d3d11)
//   --log <file>  --loglevel n  where to log; a replay without --log logs to the console
//   replay only:
//   --shots <folder>            save the frames the game captured while recording, under their names
//   --shot <png> --frame n      save frame n (counted from 1) as it is just before it is shown
//   --frames n                  stop after n frames
//   --max-dim n                 scale saved pictures down to at most n pixels on the longer side (1600, as the game's captures; 0 = never)
//   --opt name=value            a picture setting to use instead of the recorded one (msaa, supersampling, glow, ...)
//   --show                      show the replay in a window
//   --window WxH                the replay's window, instead of the size the game's window had
//   --scene-view <which>        for a recording made with scene capture: a debug picture of the captured scene.
//                               clay: the captured models drawn by the helper itself, plain, under a test light;
//                               textured: the same with the game's textures; outside: the captured world from
//                               above and behind the eye, with what the game did not draw in blue
//   --scene-list <file>         write the captured list of the world's fixed things as text
//   --materials <file>          the ray-traced lighting's table of materials' properties, when it is not
//                               hardwar-reset-materials.ini beside this program
//   --resize n:WxH              change the window to that size as frame n is about to be shown (may be given more than once; 0x0 = no area, as when minimised)
// Exit codes: 0 done, 2 bad arguments, 3 file not usable, 4 damaged recording, 5 the renderer
// could not start, 6 pictures could not be saved, 7 the graphics card stopped answering, 8 the
// game ended while this program was stuck.
//
// In the environment, for tests of the Vulkan renderer (vk/vk_renderer.cpp):
//   HWRT_VK_DEVICE=<part of a card's name>       the graphics card to use
//   HWRT_VK_NONE=1                               as on a computer without Vulkan
//   HWRT_VK_NO_RAYS=1                            as with a graphics card that cannot trace rays
//   HWRT_VK_TIMES=1                              say at the end what each step of a frame took on the graphics card
//   HWRT_VK_WINDOW_SHOT=<path and start of a name>, HWRT_VK_WINDOW_SHOT_FRAMES=<n,n,...>
//                                                save what goes to the window itself at those frames
// and of what the game's runtime does when this program fails while the game runs:
//   HWRT_TEST_END_AT=<n>                         end without a word as frame n is to be shown
//   HWRT_TEST_STUCK_AT=<n>                       stop answering there instead
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "common/config.h"
#include "common/log.h"
#include "common/png.h"
#include "player.h"
#include "common/gamedata.h"

using namespace hw;
using namespace hw::gfx::stream;
using hw::render::Player;

namespace {

struct Args {
    bool live = false;
    HANDLE mapping = nullptr, dataEvent = nullptr, replyEvent = nullptr, game = nullptr;
    std::wstring replay, log, shots, shot, checkData;
    bool probe = false;
    int logLevel = LOG_INFO;
    int frame = 0, frames = 0, maxDim = 1600;
    struct Resize { int frame, w, h; };
    std::vector<Resize> resizes;
    hw::render::PlayerOptions player;
};

// "1280x720". A window may be given no area at all (0x0), which is how a minimised one looks to the renderer.
bool ParseSize(const wchar_t* text, int* w, int* h, bool mayBeEmpty) {
    if (swscanf(text, L"%dx%d", w, h) != 2 || *w > 16384 || *h > 16384) return false;
    return mayBeEmpty ? *w >= 0 && *h >= 0 : *w > 0 && *h > 0;
}

HANDLE HandleArg(const wchar_t* text) { return (HANDLE)(UINT_PTR)wcstoul(text, nullptr, 16); }

bool Parse(int argc, wchar_t** argv, Args& a) {
    for (int i = 1; i < argc; ++i) {
        std::wstring k = argv[i];
        auto value = [&]() -> const wchar_t* { return i + 1 < argc ? argv[++i] : L""; };
        if (k == L"--live" && i + 4 < argc) {
            a.live = true;
            a.mapping = HandleArg(argv[i + 1]);
            a.dataEvent = HandleArg(argv[i + 2]);
            a.replyEvent = HandleArg(argv[i + 3]);
            a.game = HandleArg(argv[i + 4]);
            i += 4;
        } else if (k == L"--replay") a.replay = value();
        else if (k == L"--probe") a.probe = true;
        else if (k == L"--backend") a.player.backend = value();
        else if (k == L"--log") a.log = value();
        else if (k == L"--loglevel") a.logLevel = _wtoi(value());
        else if (k == L"--shots") a.shots = value();
        else if (k == L"--shot") a.shot = value();
        else if (k == L"--frame") a.frame = _wtoi(value());
        else if (k == L"--frames") a.frames = _wtoi(value());
        else if (k == L"--max-dim") a.maxDim = _wtoi(value());
        else if (k == L"--show") a.player.show = true;
        else if (k == L"--scene-list") a.player.sceneList = value();
        else if (k == L"--materials") a.player.materials = value();
        else if (k == L"--scene-view") {
            const std::wstring v = value();
            if (v == L"clay") a.player.sceneView = hw::render::SceneViewMode::Clay;
            else if (v == L"textured") a.player.sceneView = hw::render::SceneViewMode::Textured;
            else if (v == L"outside") a.player.sceneView = hw::render::SceneViewMode::Outside;
            else if (v != L"off") return false;
        }
        else if (k == L"--window") {
            if (!ParseSize(value(), &a.player.windowW, &a.player.windowH, false)) return false;
        } else if (k == L"--resize") {
            Args::Resize r = {};
            const wchar_t* v = value();
            const wchar_t* colon = wcschr(v, L':');
            r.frame = _wtoi(v);
            if (r.frame <= 0 || !colon || !ParseSize(colon + 1, &r.w, &r.h, true)) return false;
            a.resizes.push_back(r);
        } else if (k == L"--check-data") a.checkData = value();
        else if (k == L"--opt") {
            std::wstring kv = value();
            size_t eq = kv.find(L'=');
            if (eq == std::wstring::npos) return false;
            a.player.overrides.push_back({kv.substr(0, eq), kv.substr(eq + 1)});
        } else return false;
    }
    if (!a.checkData.empty() || a.probe) return !a.live && a.replay.empty() && (a.checkData.empty() || !a.probe);
    return a.live != !a.replay.empty();   // one of the two
}

LONG WINAPI OnCrash(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    LOGE("the render helper stopped on a fault: exception %08X at %p", (unsigned)r->ExceptionCode, r->ExceptionAddress);
    LogFlush();
    TerminateProcess(GetCurrentProcess(), r->ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}

bool CommandLooksRight(const CmdHeader* h, size_t available) {
    return h->size >= sizeof(CmdHeader) && (h->size & 7) == 0 && h->size <= available && h->op < (uint16_t)Op::Count;
}

// ---- fed by the game ------------------------------------------------------------------------------

// This program must never outlive the game. The loop in RunLive ends it when the game ends;
// this is for when that loop is itself stuck (inside a graphics driver, say, with the game
// closed by hand meanwhile): a few seconds after the game has gone, the program ends whatever
// it is doing.
DWORD WINAPI EndWithGame(void* game) {
    WaitForSingleObject((HANDLE)game, INFINITE);
    Sleep(3000);
    LOGE("render helper: the game has ended and this program was still busy; it ends now");
    LogFlush();
    TerminateProcess(GetCurrentProcess(), 8);
    return 0;
}

int RunLive(const Args& a) {
    if (a.game) {
        if (HANDLE watch = CreateThread(nullptr, 0, EndWithGame, a.game, 0, nullptr)) CloseHandle(watch);
    }
    Shared* sh = (Shared*)MapViewOfFile(a.mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!sh) {
        LOGE("cannot open the memory shared with the game (error %u)", (unsigned)GetLastError());
        return 3;
    }
    if (sh->magic != kMagic || sh->version != kVersion || sh->headerBytes != sizeof(Shared) || sh->ringBytes != kRingBytes ||
        sh->sizeofSettings != sizeof(gfx::Settings) || sh->sizeofDrawState != sizeof(gfx::DrawState) || sh->sizeofVertex != sizeof(gfx::Vertex) ||
        sh->sizeofReply != sizeof(Reply)) {
        LOGE("the game's runtime and this render helper are from different versions of Hardwar Reset");
        return 3;
    }
    const uint8_t* ring = (const uint8_t*)sh + sizeof(Shared);
    Player player(a.player);
    // (for tests: see HWRT_TEST_END_AT and HWRT_TEST_STUCK_AT at the top)
    const auto number = [](const char* name) {
        char text[16] = "";
        return GetEnvironmentVariableA(name, text, sizeof(text)) > 0 ? atoi(text) : 0;
    };
    const int endAt = number("HWRT_TEST_END_AT"), stuckAt = number("HWRT_TEST_STUCK_AT");
    int shown = 0;
    LOGI("render helper: waiting for the game's commands");

    for (;;) {
        if ((uint32_t)sh->read == (uint32_t)sh->written) {
            // nothing yet: look again a few times (the game is usually in the middle of a frame), then sleep
            for (int i = 0; i < 4000 && (uint32_t)sh->read == (uint32_t)sh->written; ++i) YieldProcessor();
            if ((uint32_t)sh->read == (uint32_t)sh->written) {
                InterlockedExchange(&sh->readerWaits, 1);
                DWORD got = WAIT_TIMEOUT;
                if ((uint32_t)sh->read == (uint32_t)sh->written) {
                    HANDLE both[2] = {a.dataEvent, a.game};
                    got = WaitForMultipleObjects(2, both, FALSE, 250);
                }
                InterlockedExchange(&sh->readerWaits, 0);
                if (got == WAIT_OBJECT_0 + 1) {
                    LOGI("render helper: the game has ended");
                    return 0;
                }
                if (got == WAIT_FAILED) {
                    LOGE("render helper: lost touch with the game (error %u)", (unsigned)GetLastError());
                    return 3;
                }
            }
            continue;
        }
        const uint32_t at = (uint32_t)sh->read & (kRingBytes - 1);
        const CmdHeader* h = (const CmdHeader*)(ring + at);
        if (!CommandLooksRight(h, kRingBytes - at)) {
            LOGE("render helper: a command from the game makes no sense (size %u, kind %u); stopping", (unsigned)h->size, (unsigned)h->op);
            return 4;
        }
        const uint32_t size = h->size, answer = h->answer;
        if ((Op)h->op == Op::Present && (endAt > 0 || stuckAt > 0)) {
            ++shown;
            if (shown == endAt) {
                LOGI("render helper: [test] ending without a word as frame %d is to be shown", shown);
                LogFlush();
                TerminateProcess(GetCurrentProcess(), 0xE0000001);
            }
            if (shown == stuckAt) {
                LOGI("render helper: [test] no more answers from frame %d on", shown);
                LogFlush();
                Sleep(INFINITE);
            }
        }
        Player::Result result = Player::Result::Continue;
        if ((Op)h->op != Op::Wrap) {
            Reply reply;
            result = player.Execute(h, &reply);
            if (result == Player::Result::Bad) {
                LOGE("render helper: a command of kind %u from the game is malformed; stopping", (unsigned)h->op);
                return 4;
            }
            if (answer) {
                sh->reply = reply;
                InterlockedExchange(&sh->answered, (LONG)answer);
                SetEvent(a.replyEvent);
            }
        }
        InterlockedExchangeAdd(&sh->read, (LONG)size);
        if (sh->writerWaits) SetEvent(a.replyEvent);
        if (result == Player::Result::Quit) {
            LOGI("render helper: the game said to end");
            return 0;
        }
    }
}

// ---- playing a recording --------------------------------------------------------------------------

bool SaveFrame(Player& player, const std::wstring& path, int maxDim) {
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    bool ok = player.backend() && player.backend()->ReadFrame(px, w, h) && SavePngBGRA(path.c_str(), w, h, px.data(), w * 4, maxDim);
    LOGI("replay: frame %d (%dx%d) saved as %s (%s)", player.presents() + 1, w, h, Narrow(path).c_str(), ok ? "ok" : "FAILED");
    return ok;
}

int RunReplay(const Args& a) {
    FILE* f = _wfopen(a.replay.c_str(), L"rb");
    if (!f) {
        LOGE("replay: cannot open %s", Narrow(a.replay).c_str());
        return 3;
    }
    setvbuf(f, nullptr, _IOFBF, 1 << 20);
    FileHeader fh = {};
    if (fread(&fh, sizeof(fh), 1, f) != 1 || fh.magic != kFileMagic) {
        LOGE("replay: %s is not a recording of Hardwar Reset's", Narrow(a.replay).c_str());
        fclose(f);
        return 3;
    }
    if (fh.version != kVersion || (fh.sizeofSettings != sizeof(gfx::Settings) && fh.sizeofSettings != gfx::kSettingsBytesBeforeLighting && fh.sizeofSettings != gfx::kSettingsBytesBeforeQuality && fh.sizeofSettings != gfx::kSettingsBytesBeforeAir) ||
        fh.sizeofDrawState != sizeof(gfx::DrawState) ||
        fh.sizeofVertex != sizeof(gfx::Vertex)) {
        LOGE("replay: %s was recorded by another version of Hardwar Reset", Narrow(a.replay).c_str());
        fclose(f);
        return 3;
    }

    hw::render::PlayerOptions options = a.player;
    options.replay = true;
    Player player(options);
    std::vector<uint8_t> buffer;
    int saved = 0, failed = 0;
    bool initSeen = false, truncated = false;
    DWORD t0 = GetTickCount();
    for (;;) {
        CmdHeader head;
        if (fread(&head, sizeof(head), 1, f) != 1) break;   // the end
        if (!CommandLooksRight(&head, kMaxFileCommandBytes)) {
            LOGE("replay: the recording is damaged at frame %d", player.presents() + 1);
            fclose(f);
            return 4;
        }
        buffer.resize(head.size);
        memcpy(buffer.data(), &head, sizeof(head));
        if (head.size > sizeof(head) && fread(buffer.data() + sizeof(head), 1, head.size - sizeof(head), f) != head.size - sizeof(head)) {
            truncated = true;   // the game ended in the middle of writing a command
            break;
        }
        const CmdHeader* h = (const CmdHeader*)buffer.data();
        const Op op = (Op)h->op;
        if (op == Op::Present && a.frame > 0 && player.presents() + 1 == a.frame && !a.shot.empty()) (SaveFrame(player, a.shot, a.maxDim) ? saved : failed)++;
        if (op == Op::Present && player.window())
            for (const Args::Resize& r : a.resizes)
                if (player.presents() + 1 == r.frame) SetWindowPos(player.window(), nullptr, 0, 0, r.w, r.h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (op == Op::ReadFrame && !a.shots.empty() && !player.label().empty())
            (SaveFrame(player, a.shots + L"\\" + Widen(player.label()) + L".png", a.maxDim) ? saved : failed)++;

        Reply reply;
        Player::Result result = player.Execute(h, &reply);
        if (result == Player::Result::Bad) {
            LOGE("replay: a command of kind %u is malformed at frame %d", (unsigned)h->op, player.presents() + 1);
            fclose(f);
            return 4;
        }
        if (op == Op::Init) {
            initSeen = true;
            if (!player.backend()) {
                fclose(f);
                return 5;   // said why in the log
            }
        }
        if (result == Player::Result::Quit) break;
        if (a.player.show) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        }
        if (a.frames > 0 && player.presents() >= a.frames) break;
        if (a.frame > 0 && !a.shot.empty() && a.shots.empty() && player.presents() >= a.frame) break;   // got the one frame asked for
    }
    fclose(f);
    if (!initSeen) {
        LOGE("replay: the recording holds no renderer start; nothing was drawn");
        return 4;
    }
    double secs = (GetTickCount() - t0) / 1000.0;
    printf("replayed %d frames in %.1f s (%.0f a second) with %s; %d picture%s saved%s%s\n", player.presents(), secs,
           secs > 0 ? player.presents() / secs : 0.0, player.backend() ? player.backend()->Name() : "no renderer", saved, saved == 1 ? "" : "s",
           failed ? "; SOME PICTURES FAILED" : "", truncated ? "; the recording ends in the middle of a command" : "");
    return failed ? 6 : 0;
}

// "--check-data <file.res>": reads one of the game's archives and every model in it, and says
// how much of it was understood. Nothing is drawn.
int CheckData(const std::wstring& path) {
    gamedata::ResArchive res;
    std::string why;
    if (!res.Open(path, &why)) {
        printf("%ls: %s\n", path.c_str(), why.c_str());
        return 3;
    }
    size_t models = 0, read = 0, points = 0, faces = 0, corners = 0, withDirections = 0;
    std::vector<uint8_t> bytes;
    std::vector<std::pair<std::string, std::string>> unread;   // reason, then the models it holds for
    for (const gamedata::ResEntry& e : res.Entries()) {
        const size_t n = e.name.size();
        if (n < 4 || _stricmp(e.name.c_str() + n - 4, ".SHP") != 0) continue;
        ++models;
        gamedata::ShpModel m;
        if (!res.Read(e, bytes)) why = "its bytes cannot be read";
        else if (gamedata::ParseShp(bytes.data(), bytes.size(), m, &why)) {
            ++read;
            points += m.points.size();
            faces += m.faces.size();
            for (const gamedata::ShpFace& f : m.faces) {
                corners += f.corners.size();
                if (f.flags & 0x40) ++withDirections;
            }
            continue;
        }
        auto at = unread.begin();
        while (at != unread.end() && at->first != why) ++at;
        if (at == unread.end()) at = unread.insert(at, {why, ""});
        at->second += " " + e.name;
    }
    printf("%zu files in the archive; %zu models, %zu of them read: %zu points, %zu faces (%zu with a direction at each corner), %zu corners\n",
           res.Entries().size(), models, read, points, faces, withDirections, corners);
    for (const auto& u : unread) printf("not read (%s):%s\n", u.first.c_str(), u.second.c_str());
    return 0;
}

// What the launcher asks before it offers ray-traced lighting. The answer goes to the standard
// output, one "name=value" to a line: vulkan (1 = the Vulkan renderer can be used), rays (1 =
// the card can trace rays), card (its name), why (the reason for a 0).
int Probe() {
    std::string card, why;
    bool rays = false;
    const bool vulkan = hw::render::ProbeGraphics(&card, &rays, &why);
    printf("vulkan=%d\nrays=%d\ncard=%s\nwhy=%s\n", vulkan ? 1 : 0, rays ? 1 : 0, card.c_str(), vulkan && rays ? "" : why.c_str());
    fflush(stdout);
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Args a;
    if (!Parse(argc, argv, a)) {
        fprintf(stderr,
                "Hardwar Reset's render helper. The game starts it; by hand it plays back a recording:\n"
                "  HardwarResetRender.exe --replay <file> [--backend d3d11|vulkan] [--shots <folder>] [--shot <png> --frame n]\n"
                "                         [--frames n] [--max-dim n] [--opt name=value ...] [--show] [--log <file>]\n"
                "                         [--window WxH] [--resize n:WxH ...] [--scene-view clay|textured|outside]\n"
                "or says whether Vulkan and ray tracing can be used on this computer:\n"
                "  HardwarResetRender.exe --probe\n"
                "or checks how much of one of the game's data archives it can read:\n"
                "  HardwarResetRender.exe --check-data <file.res>\n");
        return 2;
    }
    if (!a.checkData.empty()) return CheckData(a.checkData);
    if (a.probe) return Probe();
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(OnCrash);
    // real pixels, as in the game's process
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    LogInit(a.log.empty() ? nullptr : a.log.c_str(), a.logLevel);
    if (!a.live && a.log.empty()) LogToConsole(true);
    LOGI("Hardwar Reset render helper (%d-bit), renderer '%ls', %s", (int)(sizeof(void*) * 8), a.player.backend.c_str(),
         a.live ? "fed by the game" : "playing a recording");

    int code = a.live ? RunLive(a) : RunReplay(a);
    LogFlush();
    return code;
}
