// Writes every call to the renderer to a file on its way to the real backend ([debug] record).
// The file holds the commands of the render stream (render_stream.h); the render helper plays it
// back without the game:  HardwarResetRender.exe --replay <file> ...
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "common/config.h"
#include "common/log.h"
#include "gfx/backend.h"
#include "gfx/stream_encode.h"

namespace hw::gfx {

namespace {

using namespace stream;

class RecordingBackend : public Backend, private Sink {
public:
    RecordingBackend(Backend* inner, const wchar_t* file, int maxFrames, HWND window, const Settings& settings)
        : inner_(inner), maxFrames_(maxFrames), hwnd_(window) {
        file_ = _wfopen(file, L"wb");
        if (!file_) {
            LOGE("record: cannot write %s; nothing is recorded", Narrow(file).c_str());
            return;
        }
        setvbuf(file_, nullptr, _IOFBF, 1 << 20);
        FileHeader h = {};
        h.magic = kFileMagic;
        h.version = kVersion;
        h.sizeofSettings = (uint32_t)sizeof(Settings);
        h.sizeofDrawState = (uint32_t)sizeof(DrawState);
        h.sizeofVertex = (uint32_t)sizeof(Vertex);
        fwrite(&h, sizeof(h), 1, file_);
        // the renderer's start, with the window's size for the window a replay makes for itself
        RECT rc = {};
        GetClientRect(window, &rc);
        cw_ = rc.right - rc.left;
        ch_ = rc.bottom - rc.top;
        PutInit(*this, window, cw_, ch_, settings, 0);
        LOGI("record: the renderer's calls are written to %s%s", Narrow(file).c_str(), maxFrames > 0 ? " (a limited number of frames)" : "");
    }
    ~RecordingBackend() override {
        Close();
        delete inner_;
    }

    bool Init(HWND, const Settings&) override { return true; }   // the backend inside was started before this one was put round it
    bool SetFrameSize(int width, int height) override {
        if (file_) PutFrameSize(*this, width, height, 0);
        bool ok = inner_->SetFrameSize(width, height);
        if (ok && (width != bufW_ || height != bufH_)) {   // as the replay does: a new frame size starts the 2D buffer afresh
            bufW_ = width;
            bufH_ = height;
            shadow_.assign((size_t)width * height, kOverlayUntouched);
        }
        return ok;
    }
    int FrameWidth() const override { return inner_->FrameWidth(); }
    int FrameHeight() const override { return inner_->FrameHeight(); }
    int RenderWidth() const override { return inner_->RenderWidth(); }
    int RenderHeight() const override { return inner_->RenderHeight(); }

    TextureId CreateTexture(int width, int height) override {
        TextureId id = inner_->CreateTexture(width, height);
        if (file_ && id) {
            sizes_.push_back({id, width, height});
            PutTexture(*this, Op::CreateTexture, id, width, height);
        }
        return id;
    }
    void UpdateTexture(TextureId id, const uint32_t* bgra, int pitchBytes) override {
        if (file_) {
            for (const TextureCmd& t : sizes_)
                if (t.id == id) {
                    PutUpdateTexture(*this, id, t.width, t.height, bgra, pitchBytes);
                    break;
                }
        }
        inner_->UpdateTexture(id, bgra, pitchBytes);
    }
    void DestroyTexture(TextureId id) override {
        if (file_) {
            for (size_t i = 0; i < sizes_.size(); ++i)
                if (sizes_[i].id == id) {
                    sizes_[i] = sizes_.back();
                    sizes_.pop_back();
                    PutTexture(*this, Op::DestroyTexture, id, 0, 0);
                    break;
                }
        }
        inner_->DestroyTexture(id);
    }

    void Clear(const RECT* rect, bool color, uint32_t argb, bool depth, float z) override {
        if (file_) PutClear(*this, rect, color, argb, depth, z);
        inner_->Clear(rect, color, argb, depth, z);
    }
    void SetSceneBox(const FrameRectF* box) override {
        if (file_) PutSceneBox(*this, box);
        inner_->SetSceneBox(box);
    }
    void Draw(const DrawState& state, const Vertex* vertices, int count) override {
        if (file_ && count > 0) PutDraw(*this, state, vertices, count);
        inner_->Draw(state, vertices, count);
    }
    void Overlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) override {
        if (file_ && count > 0 && !shadow_.empty()) RecordOverlay(pixels, pitchBytes, rects, count, place);
        inner_->Overlay(pixels, pitchBytes, rects, count, place);
    }
    PresentRect Present() override {
        if (file_) {
            RECT rc = {};
            GetClientRect(hwnd_, &rc);
            if (rc.right - rc.left != cw_ || rc.bottom - rc.top != ch_) {
                cw_ = rc.right - rc.left;
                ch_ = rc.bottom - rc.top;
                PutWindowSize(*this, cw_, ch_);
            }
            PutEmpty(*this, Op::Present);
            fflush(file_);   // the game may end without telling anyone
            if (maxFrames_ > 0 && ++frames_ >= maxFrames_) {
                LOGI("record: %d frames recorded; the recording ends here", frames_);
                Close();
            }
        }
        return inner_->Present();
    }
    bool ReadFrame(std::vector<uint32_t>& bgra, int& width, int& height) override {
        if (file_) PutReadFrame(*this, 0, 0, 0);   // marks where the game captured a frame
        return inner_->ReadFrame(bgra, width, height);
    }
    const char* Name() const override { return inner_->Name(); }
    void Label(const char* text) override {
        if (file_) PutLabel(*this, text);
        inner_->Label(text);
    }
    unsigned Generation() const override { return inner_->Generation(); }
    void Scene(uint16_t kind, const void* data, uint32_t bytes) override {
        if (file_) PutScene(*this, kind, data, bytes);
        inner_->Scene(kind, data, bytes);
    }

private:
    // Packs one row of the 2D buffer against what it held when last recorded (render_stream.h).
    void PackRow(const uint32_t* now, uint32_t* before, int n) {
        int i = 0, literal = -1;   // literal: where an open stretch of plain pixels began
        auto closeLiteral = [&]() {
            if (literal < 0) return;
            packed_.push_back(((uint32_t)(i - literal) << 2) | kLiteral);
            packed_.insert(packed_.end(), now + literal, now + i);
            literal = -1;
        };
        while (i < n) {
            int same = 0;
            while (i + same < n && now[i + same] == before[i + same]) ++same;
            if (same > 0 && (same >= 3 || i + same == n || literal < 0)) {
                closeLiteral();
                packed_.push_back(((uint32_t)same << 2) | kSkip);
                i += same;
                continue;
            }
            int run = 1;
            while (i + run < n && now[i + run] == now[i]) ++run;
            if (run >= 3) {
                closeLiteral();
                packed_.push_back(((uint32_t)run << 2) | kRun);
                packed_.push_back(now[i]);
                i += run;
                continue;
            }
            if (literal < 0) literal = i;
            ++i;
        }
        closeLiteral();
        memcpy(before, now, (size_t)n * 4);
    }

    void RecordOverlay(const uint32_t* pixels, int pitchBytes, const RECT* rects, int count, const FrameRectF* place) {
        packed_.clear();
        clamped_.resize(count);
        for (int i = 0; i < count; ++i) {
            RECT r = rects[i];
            r.left = std::clamp<LONG>(r.left, 0, bufW_);
            r.right = std::clamp<LONG>(r.right, r.left, bufW_);
            r.top = std::clamp<LONG>(r.top, 0, bufH_);
            r.bottom = std::clamp<LONG>(r.bottom, r.top, bufH_);
            clamped_[i] = r;
            for (LONG y = r.top; y < r.bottom; ++y)
                PackRow((const uint32_t*)((const uint8_t*)pixels + (size_t)y * pitchBytes) + r.left, &shadow_[(size_t)y * bufW_ + r.left], r.right - r.left);
        }
        size_t bytes = sizeof(OverlayCmd) + (size_t)count * sizeof(RECT) + packed_.size() * 4;
        if (bytes + sizeof(CmdHeader) > kMaxFileCommandBytes) return;   // cannot happen at the game's resolutions
        uint8_t* p = Begin(Op::OverlayPacked, (uint32_t)bytes, 0);
        if (!p) return;
        OverlayCmd c = {};
        c.count = count;
        c.hasPlace = place ? 1 : 0;
        if (place) c.place = *place;
        memcpy(p, &c, sizeof(c));
        memcpy(p + sizeof(c), clamped_.data(), (size_t)count * sizeof(RECT));
        if (!packed_.empty()) memcpy(p + sizeof(c) + (size_t)count * sizeof(RECT), packed_.data(), packed_.size() * 4);
        End();
    }

    uint8_t* Begin(Op op, uint32_t payloadBytes, uint32_t answer) override {
        if (!file_) return nullptr;
        buffer_.resize(CommandSize(payloadBytes));
        memset(buffer_.data() + buffer_.size() - 8, 0, 8);   // the bytes that round the size up are nobody's to fill
        auto* h = (CmdHeader*)buffer_.data();
        h->size = (uint32_t)buffer_.size();
        h->op = (uint16_t)op;
        h->reserved = 0;
        h->answer = answer;
        h->pad = 0;
        return buffer_.data() + sizeof(CmdHeader);
    }
    void End() override {
        if (file_ && fwrite(buffer_.data(), 1, buffer_.size(), file_) != buffer_.size()) {
            LOGE("record: writing failed (disk full?); the recording ends here");
            Close();
        }
    }
    void Close() {
        if (file_) fclose(file_);
        file_ = nullptr;
    }

    Backend* inner_;
    FILE* file_ = nullptr;
    int maxFrames_ = 0, frames_ = 0;
    HWND hwnd_ = nullptr;
    int cw_ = 0, ch_ = 0;
    std::vector<uint8_t> buffer_;
    std::vector<TextureCmd> sizes_;   // live textures and their sizes (UpdateTexture does not say)
    int bufW_ = 0, bufH_ = 0;
    std::vector<uint32_t> shadow_;    // the game's 2D buffer as last recorded, pixel for pixel
    std::vector<uint32_t> packed_;
    std::vector<RECT> clamped_;
};

}  // namespace

Backend* CreateRecordingBackend(Backend* inner, const wchar_t* file, int maxFrames, HWND window, const Settings& settings) {
    return new RecordingBackend(inner, file, maxFrames, window, settings);
}

}  // namespace hw::gfx
