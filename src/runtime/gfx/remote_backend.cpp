// The rendering backend as seen from inside the game when the renderer itself runs in the render
// helper (see render_stream.h): every call becomes a command in shared memory.
//
// The helper is a program of our own, started here and ended with the game. If it cannot be
// started, Init is false and the caller uses the renderer inside the game. If it stops later (a
// fault in the renderer or its driver), this backend starts the Direct3D 11 renderer inside the
// game in its place and carries on: Generation() changes, which makes the owners of textures
// hand them over again.
#include <windows.h>

#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "gfx/backend.h"
#include "gfx/stream_encode.h"
#include "runtime.h"

namespace hw::gfx {

namespace {

using namespace stream;

const wchar_t kHelperExe[] = L"HardwarResetRender.exe";
const TextureId kFallbackIds = 0x40000000u;   // marks the ids of textures created after a change of renderer

// How long the game waits for the helper before giving it up as stuck.
const DWORD kInitWaitMs = 60000;     // starting the graphics device, first of all
const DWORD kAnswerWaitMs = 20000;
const DWORD kRoomWaitMs = 20000;

class RemoteBackend : public Backend, private Sink {
public:
    explicit RemoteBackend(const wchar_t* helperBackend) : helperBackend_(helperBackend) {}
    ~RemoteBackend() override {
        delete fallback_;
        StopHelper(true);
    }

    bool Init(HWND window, const Settings& settings) override;
    bool SetFrameSize(int width, int height) override;
    int FrameWidth() const override { return fallback_ ? fallback_->FrameWidth() : fw_; }
    int FrameHeight() const override { return fallback_ ? fallback_->FrameHeight() : fh_; }
    int RenderWidth() const override { return fallback_ ? fallback_->RenderWidth() : rw_; }
    int RenderHeight() const override { return fallback_ ? fallback_->RenderHeight() : rh_; }

    TextureId CreateTexture(int width, int height) override;
    void UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) override;
    void DestroyTexture(TextureId id) override;

    void Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) override;
    void SetSceneBox(const FrameRectF* box) override;
    void Draw(const DrawState& state, const Vertex* vertices, int count) override;
    void Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) override;
    PresentRect Present() override;
    bool ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) override;

    const char* Name() const override { return fallback_ ? fallback_->Name() : name_; }
    unsigned Generation() const override { return generation_; }
    void Scene(uint16_t kind, const void* data, uint32_t bytes) override {
        if (!fallback_) PutScene(*this, kind, data, bytes);
    }

private:
    // Sink: commands go into the ring
    uint8_t* Begin(Op op, uint32_t payloadBytes, uint32_t answer) override;
    void End() override;

    bool StartHelper();
    void StopHelper(bool ask);
    bool Answer(uint32_t number, DWORD waitMs, const char* what);
    void Lost(const char* what);
    bool Up() const { return sh_ && !lost_; }
    // a texture id of the game's as the fallback renderer knows it (0 = one from before the change)
    static TextureId ForFallback(TextureId id) { return (id & kFallbackIds) ? (id & ~kFallbackIds) : 0; }

    std::wstring helperBackend_;
    char name_[64] = "render helper";

    HANDLE map_ = nullptr, dataEvent_ = nullptr, replyEvent_ = nullptr, proc_ = nullptr;
    Shared* sh_ = nullptr;
    uint8_t* ring_ = nullptr;
    CmdHeader* cur_ = nullptr;
    uint32_t answers_ = 0;       // number of the last command that asked for an answer

    bool started_ = false;       // Init succeeded
    bool lost_ = false;          // the helper is gone
    Backend* fallback_ = nullptr;
    unsigned generation_ = 0;

    HWND hwnd_ = nullptr;
    Settings set_;
    int fw_ = 0, fh_ = 0, rw_ = 0, rh_ = 0;
    bool hasBox_ = false;
    FrameRectF box_;
    PresentRect lastRect_;
    TextureId nextId_ = 0;
    std::unordered_map<TextureId, SIZE> textures_;
};

// ---- the helper process ------------------------------------------------------------------------

bool RemoteBackend::StartHelper() {
    std::wstring exe = g_rt.dir + kHelperExe;
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOGE("render helper: %s is not beside the game", Narrow(kHelperExe).c_str());
        return false;
    }

    SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
    map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, (DWORD)(sizeof(Shared) + kRingBytes), nullptr);
    dataEvent_ = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    replyEvent_ = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    HANDLE self = nullptr;   // the helper watches this to end when the game does
    DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, SYNCHRONIZE, TRUE, 0);
    if (map_) sh_ = (Shared*)MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!sh_ || !dataEvent_ || !replyEvent_ || !self) {
        LOGE("render helper: cannot set up the shared memory (error %u)", (unsigned)GetLastError());
        if (self) CloseHandle(self);
        return false;
    }
    memset(sh_, 0, sizeof(Shared));
    sh_->magic = kMagic;
    sh_->version = kVersion;
    sh_->headerBytes = (uint32_t)sizeof(Shared);
    sh_->ringBytes = kRingBytes;
    sh_->sizeofSettings = (uint32_t)sizeof(Settings);
    sh_->sizeofDrawState = (uint32_t)sizeof(DrawState);
    sh_->sizeofVertex = (uint32_t)sizeof(Vertex);
    sh_->sizeofReply = (uint32_t)sizeof(Reply);
    ring_ = (uint8_t*)sh_ + sizeof(Shared);

    // its log goes beside ours
    std::wstring log = g_rt.ini.Path();
    log = log.substr(0, log.find_last_of(L"\\/") + 1) + L"hardwar-reset-render.log";
    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"\"%s\" --live %X %X %X %X --backend %s --log \"%s\" --loglevel %d", exe.c_str(), (unsigned)(UINT_PTR)map_,
             (unsigned)(UINT_PTR)dataEvent_, (unsigned)(UINT_PTR)replyEvent_, (unsigned)(UINT_PTR)self, helperBackend_.c_str(), log.c_str(),
             g_rt.ini.GetInt(L"runtime", L"log", LOG_INFO));

    // The helper inherits these four handles and nothing else of the game's. It starts on the
    // desktop the game is on, so a test run's helper is as unseen as its game.
    HANDLE handles[4] = {map_, dataEvent_, replyEvent_, self};
    SIZE_T listBytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &listBytes);
    std::vector<uint8_t> listMemory(listBytes);
    auto* list = (LPPROC_THREAD_ATTRIBUTE_LIST)listMemory.data();
    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    bool ok = InitializeProcThreadAttributeList(list, 1, 0, &listBytes) &&
              UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr);
    if (ok) {
        si.lpAttributeList = list;
        ok = CreateProcessW(exe.c_str(), cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, g_rt.dir.c_str(),
                            &si.StartupInfo, &pi) != FALSE;
        DeleteProcThreadAttributeList(list);
    }
    DWORD error = GetLastError();
    CloseHandle(self);
    for (HANDLE h : {map_, dataEvent_, replyEvent_}) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);   // not for anything else the game starts
    if (!ok) {
        LOGE("render helper: cannot start %s (error %u)", Narrow(exe).c_str(), (unsigned)error);
        return false;
    }
    CloseHandle(pi.hThread);
    proc_ = pi.hProcess;
    LOGI("render helper: started %s (process %u) for the %s renderer", Narrow(kHelperExe).c_str(), (unsigned)pi.dwProcessId, Narrow(helperBackend_).c_str());
    return true;
}

// ask: tell it to end and give it a moment; it is a process of our own, so one that does not
// end by itself is ended.
void RemoteBackend::StopHelper(bool ask) {
    if (proc_) {
        if (ask && Up() && WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT) {
            PutEmpty(*this, Op::Quit);
            WaitForSingleObject(proc_, 3000);
        }
        if (WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT) {
            TerminateProcess(proc_, 1);
            WaitForSingleObject(proc_, 3000);
        }
        CloseHandle(proc_);
        proc_ = nullptr;
    }
    if (sh_) UnmapViewOfFile(sh_);
    sh_ = nullptr;
    ring_ = nullptr;
    for (HANDLE* h : {&map_, &dataEvent_, &replyEvent_}) {
        if (*h) CloseHandle(*h);
        *h = nullptr;
    }
}

// The helper is gone or stuck. Before Init has succeeded that only fails the call; afterwards
// the renderer inside the game takes its place.
void RemoteBackend::Lost(const char* what) {
    if (lost_) return;
    lost_ = true;
    DWORD code = 0;
    bool ended = proc_ && WaitForSingleObject(proc_, 0) == WAIT_OBJECT_0;
    if (ended) GetExitCodeProcess(proc_, &code);
    if (ended) LOGE("render helper: it ended while %s (exit code %08X); see hardwar-reset-render.log", what, (unsigned)code);
    else LOGE("render helper: no answer while %s; it is taken to be stuck and is stopped", what);
    StopHelper(false);
    if (!started_) return;

    Backend* inside = CreateD3D11Backend();
    if (inside->Init(hwnd_, set_) && inside->SetFrameSize(fw_, fh_)) {
        inside->SetSceneBox(hasBox_ ? &box_ : nullptr);
        fallback_ = inside;
        ++generation_;
        textures_.clear();
        LOGE("render helper: the Direct3D 11 renderer inside the game has taken over");
    } else {
        delete inside;
        LOGE("render helper: the Direct3D 11 renderer inside the game could not take over either; there is no picture from here on");
    }
}

// ---- the ring -----------------------------------------------------------------------------------

uint8_t* RemoteBackend::Begin(Op op, uint32_t payloadBytes, uint32_t answer) {
    if (!Up()) return nullptr;
    const uint32_t size = CommandSize(payloadBytes);
    if (size > kMaxCommandBytes) return nullptr;
    DWORD t0 = GetTickCount();
    for (;;) {
        uint32_t written = (uint32_t)sh_->written, used = written - (uint32_t)sh_->read;
        uint32_t at = written & (kRingBytes - 1), tail = kRingBytes - at;
        uint32_t need = size <= tail ? size : tail + size;   // a command is never split over the ring's end
        if (kRingBytes - used >= need) {
            if (size > tail) {
                // tail is a whole number of headers (CommandSize), so the marker fits
                auto* wrap = (CmdHeader*)(ring_ + at);
                wrap->size = tail;
                wrap->op = (uint16_t)Op::Wrap;
                wrap->reserved = 0;
                wrap->answer = 0;
                wrap->pad = 0;
                InterlockedExchangeAdd(&sh_->written, (LONG)tail);
                at = 0;
            }
            cur_ = (CmdHeader*)(ring_ + at);
            cur_->size = size;
            cur_->op = (uint16_t)op;
            cur_->reserved = 0;
            cur_->answer = answer;
            cur_->pad = 0;
            return (uint8_t*)(cur_ + 1);
        }
        // full: the helper is behind. Wait for it to take something out.
        InterlockedExchange(&sh_->writerWaits, 1);
        SetEvent(dataEvent_);
        HANDLE both[2] = {replyEvent_, proc_};
        DWORD got = WaitForMultipleObjects(2, both, FALSE, 20);
        InterlockedExchange(&sh_->writerWaits, 0);
        if (got == WAIT_OBJECT_0 + 1 || GetTickCount() - t0 > kRoomWaitMs) {
            Lost("it had commands waiting");
            return nullptr;
        }
    }
}

void RemoteBackend::End() {
    if (!cur_ || !sh_) return;
    InterlockedExchangeAdd(&sh_->written, (LONG)cur_->size);
    bool wake = cur_->answer != 0 || sh_->readerWaits != 0;
    cur_ = nullptr;
    if (wake) SetEvent(dataEvent_);
}

// Waits until the helper has answered command `number`; its answer is then in sh_->reply.
bool RemoteBackend::Answer(uint32_t number, DWORD waitMs, const char* what) {
    if (!Up()) return false;
    DWORD t0 = GetTickCount();
    for (;;) {
        if ((uint32_t)sh_->answered == number) return true;
        HANDLE both[2] = {replyEvent_, proc_};
        DWORD got = WaitForMultipleObjects(2, both, FALSE, 100);
        if ((uint32_t)sh_->answered == number) return true;
        if (got == WAIT_OBJECT_0 + 1 || GetTickCount() - t0 > waitMs) {
            Lost(what);
            return false;
        }
    }
}

// ---- gfx::Backend --------------------------------------------------------------------------------

bool RemoteBackend::Init(HWND window, const Settings& settings) {
    hwnd_ = window;
    set_ = settings;
    if (!StartHelper()) return false;
    RECT rc = {};
    GetClientRect(window, &rc);
    uint32_t n = ++answers_;
    if (!PutInit(*this, window, rc.right - rc.left, rc.bottom - rc.top, settings, n) || !Answer(n, kInitWaitMs, "starting the renderer")) return false;
    if (!sh_->reply.ok) {
        LOGE("render helper: the %s renderer could not be started in it; see hardwar-reset-render.log", Narrow(helperBackend_).c_str());
        return false;
    }
    char inner[32];
    memcpy(inner, sh_->reply.name, sizeof(inner));
    inner[sizeof(inner) - 1] = 0;
    snprintf(name_, sizeof(name_), "%s in the render helper", inner);
    started_ = true;
    return true;
}

bool RemoteBackend::SetFrameSize(int width, int height) {
    if (fallback_) return fallback_->SetFrameSize(width, height);
    fw_ = width;   // kept even if this fails, for the renderer that takes over
    fh_ = height;
    uint32_t n = ++answers_;
    if (!PutFrameSize(*this, width, height, n) || !Answer(n, kAnswerWaitMs, "setting the frame's size"))
        return fallback_ ? fallback_->SetFrameSize(width, height) : false;
    rw_ = sh_->reply.renderW;
    rh_ = sh_->reply.renderH;
    return sh_->reply.ok != 0;
}

TextureId RemoteBackend::CreateTexture(int width, int height) {
    if (fallback_) {
        TextureId id = fallback_->CreateTexture(width, height);
        return id ? (id | kFallbackIds) : 0;
    }
    if (!Up()) return 0;
    TextureId id = ++nextId_;
    textures_[id] = SIZE{width, height};
    PutTexture(*this, Op::CreateTexture, id, width, height);
    return id;
}

void RemoteBackend::UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) {
    if (fallback_) {
        if (TextureId f = ForFallback(id)) fallback_->UpdateTexture(f, bgra, pitchBytes);
        return;
    }
    auto it = textures_.find(id);
    if (it == textures_.end()) return;
    if (!PutUpdateTexture(*this, id, it->second.cx, it->second.cy, bgra, pitchBytes) && Up())
        LOGE("render helper: a %dx%d texture is too large to hand over", (int)it->second.cx, (int)it->second.cy);
}

void RemoteBackend::DestroyTexture(TextureId id) {
    if (fallback_) {
        if (TextureId f = ForFallback(id)) fallback_->DestroyTexture(f);
        return;
    }
    if (textures_.erase(id)) PutTexture(*this, Op::DestroyTexture, id, 0, 0);
}

void RemoteBackend::Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) {
    if (fallback_) return fallback_->Clear(rect, color, argb, depth, z);
    PutClear(*this, rect, color, argb, depth, z);
}

void RemoteBackend::SetSceneBox(const FrameRectF* box) {
    hasBox_ = box != nullptr;
    if (box) box_ = *box;
    if (fallback_) return fallback_->SetSceneBox(box);
    PutSceneBox(*this, box);
}

void RemoteBackend::Draw(const DrawState& state, const Vertex* vertices, int count) {
    if (fallback_) {
        DrawState s = state;
        s.texture = ForFallback(state.texture);
        return fallback_->Draw(s, vertices, count);
    }
    if (count > 0) PutDraw(*this, state, vertices, count);
}

void RemoteBackend::Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) {
    if (fallback_) return fallback_->Overlay(pixels, pitchBytes, rects, count, place);
    if (count > 0) PutOverlay(*this, pixels, pitchBytes, fw_, fh_, rects, count, place);
}

PresentRect RemoteBackend::Present() {
    if (fallback_) return fallback_->Present();
    uint32_t n = ++answers_;
    if (!PutEmpty(*this, Op::Present, n) || !Answer(n, kAnswerWaitMs, "showing a frame")) return fallback_ ? fallback_->Present() : lastRect_;
    const Reply& r = sh_->reply;
    lastRect_.x = r.x;
    lastRect_.y = r.y;
    lastRect_.w = r.w;
    lastRect_.h = r.h;
    rw_ = r.renderW;
    rh_ = r.renderH;
    return lastRect_;
}

// The picture comes back in a block of shared memory made for the occasion.
bool RemoteBackend::ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) {
    if (fallback_) return fallback_->ReadFrame(bgra, width, height);
    if (!Up() || rw_ <= 0 || rh_ <= 0) return false;
    const uint32_t capacity = (uint32_t)rw_ * (uint32_t)rh_ * 4;
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, capacity, nullptr);
    HANDLE theirs = nullptr;
    if (!mapping || !DuplicateHandle(GetCurrentProcess(), mapping, proc_, &theirs, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        if (mapping) CloseHandle(mapping);
        return false;
    }
    bool ok = false;
    uint32_t n = ++answers_;
    if (PutReadFrame(*this, (uint32_t)(UINT_PTR)theirs, capacity, n) && Answer(n, kAnswerWaitMs, "reading a frame back")) {
        const Reply& r = sh_->reply;
        if (r.ok && r.readW > 0 && r.readH > 0 && (uint64_t)r.readW * r.readH * 4 <= capacity) {
            if (void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) {
                bgra.resize((size_t)r.readW * r.readH);
                memcpy(bgra.data(), view, bgra.size() * 4);
                UnmapViewOfFile(view);
                width = r.readW;
                height = r.readH;
                ok = true;
            }
        }
    }
    CloseHandle(mapping);
    if (!ok && fallback_) return fallback_->ReadFrame(bgra, width, height);
    return ok;
}

}  // namespace

Backend* CreateRemoteBackend(const wchar_t* helperBackend) { return new RemoteBackend(helperBackend); }

}  // namespace hw::gfx
