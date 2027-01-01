#pragma once
// The command stream between the game and the render helper.
//
// Hardwar is a 32-bit program, and graphics drivers offer some things (hardware ray tracing) to
// 64-bit programs only. So the renderer can live in a program of its own, HardwarResetRender.exe,
// and the runtime inside the game hands it the calls of gfx::Backend as a stream of commands:
//
//   game (32-bit)                                   render helper (64-bit)
//   RemoteBackend --> commands in shared memory --> Player --> a real gfx::Backend
//                 <-- answers to the few calls that return something
//
// The same commands written to a file are a recording, which the helper can play back without
// the game (HardwarResetRender.exe --replay).
//
// Everything here is plain data with the same layout in a 32-bit and a 64-bit program: no
// pointers, no handles wider than 32 bits (window and kernel handles are 32 bits significant).
#include <windows.h>
#include <cstdint>

#include "gfx/backend.h"
#include "gfx/scene_records.h"

namespace hw::gfx::stream {

const uint32_t kMagic = 0x53525748;       // "HWRS": the shared block
const uint32_t kFileMagic = 0x46525748;   // "HWRF": a recording
const uint32_t kVersion = 1;
const uint32_t kRingBytes = 32u << 20;    // a power of two; a whole frame's commands fit many times over

enum class Op : uint16_t {
    Wrap = 0,        // filler to the end of the ring; the next command is at its start
    Init,            // InitCmd                                   answered
    SetFrameSize,    // FrameSizeCmd                              answered
    CreateTexture,   // TextureCmd
    UpdateTexture,   // TextureCmd, then width*height BGRA pixels
    DestroyTexture,  // TextureCmd (id only)
    Clear,           // ClearCmd
    SetSceneBox,     // SceneBoxCmd
    Draw,            // DrawCmd, then count vertices
    Overlay,         // OverlayCmd, then count RECTs, then each rectangle's pixels row by row
    Present,         // nothing                                   answered
    ReadFrame,       // ReadFrameCmd                              answered
    WindowSize,      // WindowSizeCmd: the window's client area changed (recordings only use it)
    Label,           // text: the name of the capture that follows (recordings only use it)
    Quit,            // nothing: the helper ends
    OverlayPacked,   // OverlayCmd, then count RECTs, then the rectangles' pixels packed (recordings only; see below)
    Scene,           // scene::SceneCmd, then the record (gfx/scene_records.h)
    Count
};

// Every command starts with this. size counts the header and is a multiple of 8, so commands
// stay aligned in the ring. answer is 0, or the number the helper repeats in Shared::answered
// once it has carried the command out and filled in Shared::reply.
struct CmdHeader {
    uint32_t size;
    uint16_t op;
    uint16_t reserved;
    uint32_t answer;
    uint32_t pad;
};
static_assert(sizeof(CmdHeader) == 16, "CmdHeader layout");

struct InitCmd {
    uint32_t hwnd;               // the game's window, which the helper draws into
    int32_t clientW, clientH;    // its client area at the time (a replay makes a window of this size)
    uint32_t settingsBytes;      // sizeof(Settings), checked by the helper
    Settings settings;
};
struct FrameSizeCmd { int32_t width, height; };
struct TextureCmd { uint32_t id; int32_t width, height; };
struct ClearCmd { RECT rect; uint32_t hasRect, color, depth, argb; float z; };
struct SceneBoxCmd { uint32_t has; FrameRectF box; };
struct DrawCmd { DrawState state; int32_t count; };
struct OverlayCmd { int32_t count; uint32_t hasPlace; FrameRectF place; };
struct ReadFrameCmd { uint32_t mapping; uint32_t capacityBytes; };   // a file mapping handle valid in the helper
struct WindowSizeCmd { int32_t width, height; };

// What the helper answers with.
struct Reply {
    int32_t ok;
    int32_t x, y, w, h;          // Present: where the frame landed in the window
    int32_t frameW, frameH;      // the game's resolution
    int32_t renderW, renderH;    // the resolution the frame is kept at
    int32_t readW, readH;        // ReadFrame: size of the picture written to the mapping
    char name[32];               // Init: the backend's name
};

// The shared block: this, then the ring.
struct Shared {
    uint32_t magic, version;
    uint32_t headerBytes, ringBytes;
    uint32_t sizeofSettings, sizeofDrawState, sizeofVertex, sizeofReply;
    volatile LONG written;       // bytes put into the ring so far (wraps at 2^32): the game's
    volatile LONG read;          // bytes taken out so far: the helper's
    volatile LONG readerWaits;   // the helper is asleep waiting for commands
    volatile LONG writerWaits;   // the game is asleep waiting for room
    volatile LONG answered;      // CmdHeader::answer of the last command answered
    LONG pad[3];
    Reply reply;
    uint8_t reserved[256 - 64 - sizeof(Reply)];
};
static_assert(sizeof(Shared) == 256, "Shared layout");

struct FileHeader {
    uint32_t magic, version;
    uint32_t sizeofSettings, sizeofDrawState, sizeofVertex;
    uint32_t reserved[3];
};
static_assert(sizeof(FileHeader) == 32, "FileHeader layout");

// OverlayPacked. The game's 2D drawing is most of what a frame sends (a megabyte or more of
// pixels), and nearly all of it repeats: the same pixels as in the frame before, or long runs of
// one value. A recording holds it packed against what the same pixels of the 2D buffer held
// the last time they were recorded (all kOverlayUntouched at first and after a change of frame
// size). Row by row through each rectangle, as 32-bit tokens, none reaching past its row:
//   count << 2 | kSkip      the next `count` pixels are as they were
//   count << 2 | kLiteral   `count` pixels follow
//   count << 2 | kRun       one pixel follows, repeated `count` times
enum : uint32_t { kSkip = 0, kLiteral = 1, kRun = 2 };

// The largest command a recording may hold (the ring's limit is kMaxCommandBytes, below).
const uint32_t kMaxFileCommandBytes = 64u << 20;

// A command's size is a whole number of headers. The ring depends on that: whatever is left
// before its end is then never smaller than the Wrap marker that has to go there. (With sizes
// in steps of 8 the ring could be left with 8 bytes, half a header, once in a long while.)
inline uint32_t CommandSize(uint32_t payloadBytes) { return (uint32_t)((sizeof(CmdHeader) + payloadBytes + 15) & ~15u); }
inline const uint8_t* Payload(const CmdHeader* h) { return (const uint8_t*)(h + 1); }
inline uint32_t PayloadBytes(const CmdHeader* h) { return h->size - (uint32_t)sizeof(CmdHeader); }

// The largest command the ring takes in one piece. Larger ones (a very large overlay or batch)
// are split by whoever writes them.
const uint32_t kMaxCommandBytes = kRingBytes / 2;

}  // namespace hw::gfx::stream
