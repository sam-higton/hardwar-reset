// [debug] scene_probe=1: a research tool, not part of play. It watches the game's own 3D
// pipeline (see game.h) and writes what passes through it to the log: which routines feed points
// to the transform, for which shapes, and whether this runtime's idea of the transform and the
// projection gives the numbers the game itself computes.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "patches/hook.h"
#include "runtime.h"
#include "scene/game.h"
#include "scene/scene.h"

namespace hw::scene {

namespace {

using namespace game;

bool g_on = false;
unsigned g_frame = 0;

struct Chain {
    DWORD at[6];
    bool operator<(const Chain& o) const { return memcmp(at, o.at, sizeof(at)) < 0; }
};
struct ChainStat {
    unsigned sets = 0, points = 0, frames = 0, lastFrame = 0xFFFFFFFF;
    WORD shape = 0;       // a shape handle seen with it
    unsigned shapes = 0;  // how many of its sets were inside a shape routine
    unsigned checked = 0, viewOff = 0, screenOff = 0, polygons = 0;
};
std::map<Chain, ChainStat> g_chains;
std::map<Chain, unsigned> g_loosePolygons;   // polygons made while no set of points was open, by where from
unsigned long long g_polygons = 0, g_polygonsInSets = 0, g_painted = 0, g_paintedInSets = 0;

// a shape drawn with the camera's own matrix: where it stands in the world, over the frames
struct Still {
    double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
    unsigned seen = 0;
};
std::map<WORD, Still> g_still;

struct ShapeStat {
    unsigned draws = 0, routine[3] = {0, 0, 0};
};
std::map<WORD, ShapeStat> g_shapes;
std::map<DWORD, unsigned> g_shapeCallers;

struct Open {
    const float* points;   // null: a set this probe knows no more about
    int count;
    float m[9];
    float pos[3];
    WORD shape;
    ChainStat* stat;
};
std::vector<Open> g_open;
Open g_pending = {};
bool g_havePending = false;
WORD g_shape = 0;   // the shape routine we are inside, if any
int g_routine = 0;

// how well the transform and the projection are understood
struct Fit {
    double worstView = 0, worstScreen = 0;
    unsigned long long points = 0, projected = 0, screenOff = 0, viewOff = 0;
} g_fit;
unsigned g_dumped = 0;

bool InCode(DWORD v) { return v >= kCodeBegin && v < kCodeEnd; }

// The return addresses on the stack above `sp`, nearest first: values that point into the
// game's code just after a call instruction. A guess (a stale value can look like one), good
// enough to tell the paths apart.
void Callers(const DWORD* sp, Chain* out) {
    memset(out, 0, sizeof(*out));
    int n = 0;
    for (int i = 0; i < 96 && n < 6; ++i) {
        DWORD v = sp[i];
        if (!InCode(v)) continue;
        const BYTE* c = (const BYTE*)(DWORD_PTR)v;
        bool call = c[-5] == 0xE8 || (c[-2] == 0xFF && (c[-1] & 0x38) == 0x10) || (c[-3] == 0xFF && (c[-2] & 0x38) == 0x10) || (c[-6] == 0xFF && (c[-5] & 0x38) == 0x10);
        if (call) out->at[n++] = v;
    }
}

const char* ShapeName(WORD handle) {
    const BYTE* table = *(const BYTE**)(DWORD_PTR)kShapeTable;
    return table ? (const char*)(table + handle * kShapeEntryBytes) : "?";
}

void __stdcall OnTransform(const int* pos, int count, const float* points, const DWORD* sp) {
    (void)sp;
    Open o = {};
    o.points = points;
    o.count = count;
    const BYTE* ctx = *(const BYTE**)(DWORD_PTR)kTransformContext;
    memcpy(o.m, ctx + 0x18, sizeof(o.m));
    for (int i = 0; i < 3; ++i) o.pos[i] = (float)pos[i];
    o.shape = g_shape;
    g_pending = o;
    g_havePending = true;

    if (g_routine == 1 && g_shape) {
        // drawn with the camera's own matrix: a thing that stands still in the world?
        const short* c = (const short*)(DWORD_PTR)kCameraMatrix;
        const int* cp = (const int*)(DWORD_PTR)kCameraPosition;
        Still& s = g_still[g_shape];
        ++s.seen;
        for (int i = 0; i < 3; ++i) {
            double w = cp[i] + (c[i] * (double)pos[0] + c[3 + i] * (double)pos[1] + c[6 + i] * (double)pos[2]) / 16384.0;
            s.lo[i] = std::min(s.lo[i], w);
            s.hi[i] = std::max(s.hi[i], w);
        }
    }
}

// every set of points starts here, whichever routine fills it
void __stdcall OnAlloc(int count, const DWORD* sp) {
    Chain chain;
    Callers(sp, &chain);
    ChainStat& st = g_chains[chain];
    ++st.sets;
    st.points += (unsigned)std::max(count, 0);
    if (st.lastFrame != g_frame) {
        st.lastFrame = g_frame;
        ++st.frames;
    }
    if (g_shape) {
        st.shape = g_shape;
        ++st.shapes;
    }
    Open o = {};
    if (g_havePending && g_pending.count == count) o = g_pending;
    g_havePending = false;
    o.count = count;
    o.stat = &st;
    g_open.push_back(o);
}

void __stdcall OnPolygon(const DWORD* sp) {
    ++g_polygons;
    if (!g_open.empty()) {
        ++g_polygonsInSets;
        ++g_open.back().stat->polygons;
    } else {
        Chain chain;
        Callers(sp, &chain);
        ++g_loosePolygons[chain];
    }
}

void __stdcall OnPaint() {
    ++g_painted;
    if (!g_open.empty()) ++g_paintedInSets;
}

void __stdcall OnRelease() {
    if (g_open.empty()) return;
    Open o = g_open.back();
    g_open.pop_back();
    const float* t = *(const float**)(DWORD_PTR)kPointsBase;
    if (!o.points) return;
    if (!t || o.count <= 0 || IsBadReadPtr(o.points, (UINT_PTR)o.count * 12) || IsBadReadPtr(t, (UINT_PTR)o.count * 32)) return;
    const float sx = *(const float*)(DWORD_PTR)kScaleX, sy = *(const float*)(DWORD_PTR)kScaleYNeg;
    const float cx = *(const float*)(DWORD_PTR)kCentreX, cy = *(const float*)(DWORD_PTR)kCentreY;
    bool dump = g_dumped < 6 && o.count >= 4 && g_frame > 200;
    if (dump) {
        ++g_dumped;
        LOGI("probe: set of %d points, shape %u '%s', m = %.4f %.4f %.4f / %.4f %.4f %.4f / %.4f %.4f %.4f, pos %.0f %.0f %.0f; scale %.2f %.2f centre %.2f %.2f", o.count,
             o.shape, o.shape ? ShapeName(o.shape) : "", o.m[0], o.m[1], o.m[2], o.m[3], o.m[4], o.m[5], o.m[6], o.m[7], o.m[8], o.pos[0], o.pos[1], o.pos[2], sx, sy, cx,
             cy);
    }
    for (int i = 0; i < o.count; ++i) {
        const float* p = o.points + i * 3;
        const float* v = t + i * 8;
        DWORD code = *(const DWORD*)(v + 6);
        float e[3];
        for (int k = 0; k < 3; ++k) e[k] = p[0] * o.m[k] + p[1] * o.m[3 + k] + p[2] * o.m[6 + k] + o.pos[k];
        double dv = std::max({std::fabs(e[0] - v[0]), std::fabs(e[1] - v[1]), std::fabs(e[2] - v[2])});
        ++g_fit.points;
        ++o.stat->checked;
        g_fit.worstView = std::max(g_fit.worstView, dv);
        if (dv > 0.01 * std::max(1.0f, std::fabs(v[2]))) {
            ++g_fit.viewOff;
            ++o.stat->viewOff;
        }
        if (code & 0x100) {
            ++g_fit.projected;
            double px = cx + sx * e[0] / e[2], py = cy + sy * e[1] / e[2];
            double ds = std::max(std::fabs(px - v[3]), std::fabs(py - v[4]));
            g_fit.worstScreen = std::max(g_fit.worstScreen, ds);
            if (ds > 1.0) {
                ++g_fit.screenOff;
                ++o.stat->screenOff;
            }
        }
        if (dump && i < 4)
            LOGI("probe:   point %d model %.1f %.1f %.1f -> game view %.2f %.2f %.2f, screen %.2f %.2f, 1/z %.6g, code %03X, +1C %.3f | mine view %.2f %.2f %.2f", i, p[0],
                 p[1], p[2], v[0], v[1], v[2], v[3], v[4], v[5], (unsigned)code, v[7], e[0], e[1], e[2]);
    }
}

void __stdcall OnShape(unsigned handle, int routine, DWORD caller) {
    g_shape = (WORD)handle;
    g_routine = routine;
    ShapeStat& s = g_shapes[(WORD)handle];
    ++s.draws;
    ++s.routine[routine];
    ++g_shapeCallers[caller];
}
void __stdcall OnShapeDone() {
    g_shape = 0;
}

void* g_transform = nullptr;
void* g_alloc = nullptr;
void* g_polygon = nullptr;
void* g_paint = nullptr;

// 004AA2F0: ecx = count
__declspec(naked) void AllocHook() {
    __asm {
        push ecx
        push edx
        lea eax, [esp + 8]
        push eax
        push ecx
        call OnAlloc
        pop edx
        pop ecx
        jmp dword ptr [g_alloc]
    }
}

// 004A58E0: no arguments
__declspec(naked) void PolygonHook() {
    __asm {
        push ecx
        push edx
        lea eax, [esp + 8]
        push eax
        call OnPolygon
        pop edx
        pop ecx
        jmp dword ptr [g_polygon]
    }
}

// 004A5870: ecx = polygon
__declspec(naked) void PaintHook() {
    __asm {
        push ecx
        push edx
        call OnPaint
        pop edx
        pop ecx
        jmp dword ptr [g_paint]
    }
}
void* g_draw = nullptr;
void* g_drawCamera = nullptr;
void* g_drawPlain = nullptr;

// 004AF900: ecx = position, edx = count; on the stack: points, radius, flag
__declspec(naked) void TransformHook() {
    __asm {
        push ecx
        push edx
        lea eax, [esp + 8]
        push eax                    // where the return address is
        push dword ptr [esp + 16]   // points
        push edx
        push ecx
        call OnTransform
        pop edx
        pop ecx
        jmp dword ptr [g_transform]
    }
}

// 004AA4D0, whole: gives the points of the current set back
__declspec(naked) void ReleaseHook() {
    __asm {
        pushad
        call OnRelease
        popad
        mov eax, kPopPointMark
        call eax
        mov ecx, kPointsTop
        mov dword ptr [ecx], eax
        ret
    }
}

// 00481970: cx = shape, edx = matrix; on the stack: position. Returns with "ret 4".
__declspec(naked) void DrawHook() {
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 8]
        push 0
        push ecx
        call OnShape
        pop edx
        pop ecx
        push dword ptr [esp + 4]
        call dword ptr [g_draw]
        push eax
        call OnShapeDone
        pop eax
        ret 4
    }
}

// 004819F0: cx = shape, edx = position
__declspec(naked) void DrawCameraHook() {
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 8]
        push 1
        push ecx
        call OnShape
        pop edx
        pop ecx
        call dword ptr [g_drawCamera]
        push eax
        call OnShapeDone
        pop eax
        ret
    }
}

// 00481240: cx = shape, edx = matrix; on the stack: position, shade. Returns with "ret 8".
__declspec(naked) void DrawPlainHook() {
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 8]
        push 2
        push ecx
        call OnShape
        pop edx
        pop ecx
        push dword ptr [esp + 8]
        push dword ptr [esp + 8]
        call dword ptr [g_drawPlain]
        push eax
        call OnShapeDone
        pop eax
        ret 8
    }
}

void Report() {
    LOGI("probe: after %u frames: %llu points transformed, %llu of them off by more than 1%% in view space (worst %.4f); %llu projected, %llu off by more than a pixel (worst %.3f)",
         g_frame, g_fit.points, g_fit.viewOff, g_fit.worstView, g_fit.projected, g_fit.screenOff, g_fit.worstScreen);
    std::vector<std::pair<Chain, ChainStat>> chains(g_chains.begin(), g_chains.end());
    std::sort(chains.begin(), chains.end(), [](const auto& a, const auto& b) { return a.second.sets > b.second.sets; });
    int shown = 0;
    for (const auto& c : chains) {
        if (++shown > 40) break;
        LOGI("probe: path %08X %08X %08X %08X %08X %08X: %u sets, %u points, in %u frames, %u polygons; checked %u, view off %u, screen off %u%s%s", (unsigned)c.first.at[0],
             (unsigned)c.first.at[1], (unsigned)c.first.at[2], (unsigned)c.first.at[3], (unsigned)c.first.at[4], (unsigned)c.first.at[5], c.second.sets, c.second.points,
             c.second.frames, c.second.polygons, c.second.checked, c.second.viewOff, c.second.screenOff, c.second.shapes ? ", shape e.g. " : "",
             c.second.shapes ? ShapeName(c.second.shape) : "");
    }
    LOGI("probe: %llu polygons made, %llu of them while a set of points was open; %llu handed to a painter, %llu of those while a set was open", g_polygons, g_polygonsInSets,
         g_painted, g_paintedInSets);
    std::vector<std::pair<Chain, unsigned>> loose(g_loosePolygons.begin(), g_loosePolygons.end());
    std::sort(loose.begin(), loose.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    shown = 0;
    for (const auto& c : loose) {
        if (++shown > 24) break;
        LOGI("probe: polygons without a set, from %08X %08X %08X %08X %08X %08X: %u", (unsigned)c.first.at[0], (unsigned)c.first.at[1], (unsigned)c.first.at[2],
             (unsigned)c.first.at[3], (unsigned)c.first.at[4], (unsigned)c.first.at[5], c.second);
    }
    for (const auto& s : g_still) {
        const BYTE* table = *(const BYTE**)(DWORD_PTR)kShapeTable;
        const BYTE* shape = table ? *(const BYTE**)(table + s.first * kShapeEntryBytes + kShapeEntryData) : nullptr;
        int points = shape ? *(const int*)(shape + 4) : 0, faces = shape ? *(const int*)(shape + 8) : 0, radius = shape ? *(const int*)(shape + 0x2C) : 0;
        LOGI("probe: still shape %u '%s': %d points, %d faces, radius %d; seen %u times; world position %.0f %.0f %.0f, moved by %.1f %.1f %.1f", s.first, ShapeName(s.first),
             points, faces, radius, s.second.seen, s.second.lo[0], s.second.lo[1], s.second.lo[2], s.second.hi[0] - s.second.lo[0], s.second.hi[1] - s.second.lo[1],
             s.second.hi[2] - s.second.lo[2]);
    }
    LOGI("probe: %u paths in all; %u different shapes drawn:", (unsigned)g_chains.size(), (unsigned)g_shapes.size());
    std::string line;
    for (const auto& s : g_shapes) {
        char one[128];
        snprintf(one, sizeof(one), "%s(%u: %u/%u/%u) ", ShapeName(s.first), s.first, s.second.routine[0], s.second.routine[1], s.second.routine[2]);
        line += one;
        if (line.size() > 160) {
            LOGI("probe:   %s", line.c_str());
            line.clear();
        }
    }
    if (!line.empty()) LOGI("probe:   %s", line.c_str());
    for (const auto& c : g_shapeCallers) LOGI("probe: shape routine called from %08X: %u times", (unsigned)c.first, c.second);
}

}  // namespace

void ProbeApply() {
    if (!g_rt.knownBuild || !g_rt.ini.GetBool(L"debug", L"scene_probe", false)) return;
    static const BYTE transform[] = {0x83, 0xEC, 0x0C, 0x53, 0x55};
    static const BYTE release[] = {0xE8, 0xFB, 0xFD, 0xFF, 0xFF};
    static const BYTE draw[] = {0x53, 0x56, 0x57, 0x8B, 0xDA};
    static const BYTE plain[] = {0x83, 0xEC, 0x60, 0x53, 0x55};
    static const BYTE alloc[] = {0xA1, 0xD8, 0x76, 0x54, 0x00};
    static const BYTE polygon[] = {0xA1, 0x3C, 0x77, 0x54, 0x00};
    static const BYTE paint[] = {0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x04};
    bool ok = patches::HookEntry(kTransformPoints, transform, 5, (void*)TransformHook, &g_transform, "scene probe (transform)");
    ok = ok && patches::HookEntry(kAllocPoints, alloc, 5, (void*)AllocHook, &g_alloc, "scene probe (points)");
    ok = ok && patches::HookEntry(kNewPolygon, polygon, 5, (void*)PolygonHook, &g_polygon, "scene probe (polygon)");
    ok = ok && patches::HookEntry(kPaintPolygon, paint, 6, (void*)PaintHook, &g_paint, "scene probe (painter)");
    ok = ok && patches::ReplaceEntry(kReleasePoints, release, 5, (void*)ReleaseHook, "scene probe (release)");
    ok = ok && patches::HookEntry(kDrawShape, draw, 5, (void*)DrawHook, &g_draw, "scene probe (shape)");
    ok = ok && patches::HookEntry(kDrawShapeCamera, draw, 5, (void*)DrawCameraHook, &g_drawCamera, "scene probe (shape, camera matrix)");
    ok = ok && patches::HookEntry(kDrawShapePlain, plain, 5, (void*)DrawPlainHook, &g_drawPlain, "scene probe (shape, plain)");
    g_on = ok;
    LOGI("probe: scene probe %s", ok ? "on" : "NOT on");
}

void ProbeFrame() {
    if (!g_on) return;
    ++g_frame;
    g_open.clear();
    g_havePending = false;
    if (g_frame % 900 == 0) Report();
}

void ProbeEnd() {
    if (g_on) Report();
}

}  // namespace hw::scene
