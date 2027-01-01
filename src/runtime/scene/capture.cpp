// Scene capture: reads what the game is about to draw out of its own 3D pipeline and sends it
// along the render stream (gfx/scene_records.h) beside the finished triangles.
//
// The game draws a model by transforming its corners into view space (one set of point
// records per model), walking its faces and queueing a polygon for each face that survives its
// culling and clipping; painters turn the queued polygons into Direct3D calls later, sorted by
// depth, at the end of the scene. The hooks here follow one model through that:
//
//   the shape routines (00481970, 004819F0, 00481240)   which model, and that it starts and ends
//   the transform (004AF900)                             its placement; the model's data
//   the face loop's call (00480E60)                      which face is being worked on
//   the polygon allocator (004A58E0)                     remember model and face for each polygon made
//   the painter dispatch (004A5870)                      ... and say so just before its triangles are drawn
//   the release of the point records (004AA4D0)          the game's own view and screen positions
//   the world's object routine (00495440)                which fixed thing of the world a model is
//
// Nothing of the game's is changed by any of it: every hook runs the game's own code as it was.
// Off unless [debug] scene_capture=1.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "ddraw/dd.h"
#include "gfx/backend.h"
#include "gfx/scene_records.h"
#include "patches/hook.h"
#include "runtime.h"
#include "scene/game.h"
#include "scene/scene.h"

namespace hw::scene {

namespace {

using namespace game;
namespace rec = gfx::scene;

bool g_on = false;
bool g_check = true;       // send the game's own points with every placement
int g_radiusCells = 4;     // how far around the eye the world's fixed things are listed
unsigned g_frame = 0;

template <class T>
inline T Peek(DWORD at) {
    T v;
    memcpy(&v, (const void*)(DWORD_PTR)at, sizeof(T));
    return v;
}

void Send(uint16_t kind, const void* data, size_t bytes) {
    if (gfx::Backend* be = dd::g_display.backend) be->Scene(kind, data, (uint32_t)bytes);
}

// ---- what is being drawn right now ----------------------------------------------------------

struct Context {
    WORD shape;
    int routine;           // rec::PlaceKind
    uint32_t place;        // rec::kNoPlace until the placement has been sent
    int face;              // counts the faces handed to the face routine
};
std::vector<Context> g_context;   // the shape routines nest (a shadow is drawn inside the ground's face loop)
WORD g_object = 0;                // the world's fixed thing being drawn, if any
uint32_t g_other = rec::kMarkNothing;   // what else is being drawn, when it is no model: rec::kMarkClouds

struct OpenSet {
    uint32_t place;        // whose points these are, or kNoPlace
    int count;
};
std::vector<OpenSet> g_open;
uint32_t g_pendingPlace = rec::kNoPlace;   // set by the transform for the allocation it makes

uint32_t g_places = 0;     // placements so far in this frame

struct Tag {
    uint32_t place, face;
    uint32_t texture;      // the game's number for the polygon's texture, known once it is painted
    bool operator!=(const Tag& o) const { return place != o.place || face != o.face || texture != o.texture; }
};
const Tag kNoTag = {rec::kNoPlace, 0, 0};

struct SkinSent {
    float v[4];
    bool sent;
};
std::vector<SkinSent> g_skins;           // by the game's texture number: what the helper was told
DWORD g_worldLightFrom = 0;              // who called the world-light routine, while it runs
std::unordered_map<DWORD, Tag> g_tags;   // polygon -> what it is part of
std::vector<Tag> g_painting;             // the polygons being painted (the dispatch can nest)
Tag g_sentTag = kNoTag;

struct Stats {
    unsigned long long places = 0, shadows = 0, models = 0, modelBytes = 0, points = 0, polygons = 0, tagged = 0, painted = 0, paintedTagged = 0;
    unsigned long long views = 0, marks = 0, notLoaded = 0, badModels = 0, worlds = 0, changed = 0, cloudPolygons = 0, skins = 0, lights = 0;
} g_stats;

// ---- the view -------------------------------------------------------------------------------

rec::View g_view = {};
bool g_viewThisFrame = false;
rec::Air g_air = {};
bool g_airSent = false;

void EnsureView() {
    rec::View v = {};
    const short* c = (const short*)(DWORD_PTR)kCameraMatrix;
    for (int i = 0; i < 9; ++i) v.cam[i] = c[i] / 16384.0f;
    memcpy(v.camPos, (const void*)(DWORD_PTR)kCameraPosition, sizeof(v.camPos));
    v.scaleX = Peek<float>(kScaleX);
    v.scaleY = Peek<float>(kScaleYNeg);
    v.centreX = Peek<float>(kCentreX);
    v.centreY = Peek<float>(kCentreY);
    v.nearZ = Peek<float>(kNearPlane);
    v.farZ = Peek<float>(kFarPlane);
    v.depthBias = Peek<float>(kDepthBias);
    v.depthScale = Peek<float>(kDepthScale);
    v.fogColour[0] = Peek<int>(kFogRed);
    v.fogColour[1] = Peek<int>(kFogGreen);
    v.fogColour[2] = Peek<int>(kFogBlue);
    v.fogStart = Peek<int>(kFogStart);
    v.fogEnd = Peek<int>(kFogEnd);
    v.timeOfDay = Peek<DWORD>(kTimeOfDay);
    v.day = Peek<DWORD>(kDay);
    v.daylight = Peek<int>(kDaylight);
    v.viewMode = Peek<int>(kViewMode);
    v.cloudsOn = Peek<int>(kCloudsOn);
    for (int i = 0; i < 4; ++i) v.cloudHeight[i] = Peek<int>(kCloudLayers + i * 0x10);
    v.id = g_view.id;
    if (g_viewThisFrame && memcmp(&v, &g_view, sizeof(v)) == 0) return;
    v.id = g_view.id + 1;
    g_view = v;
    g_viewThisFrame = true;
    ++g_stats.views;
    Send(rec::kView, &g_view, sizeof(g_view));
    const int clock = Peek<int>(kGameClock);
    if (!g_airSent || clock != g_air.clock) {
        g_air.clock = clock;
        g_airSent = true;
        Send(rec::kAir, &g_air, sizeof(g_air));
    }
}

// ---- models ---------------------------------------------------------------------------------

struct ModelKey {
    const BYTE* shape;
    const BYTE* points;
    const BYTE* faces;
    DWORD pointCount, faceCount;
    DWORD sum;             // of the points and of what is sent of the faces: some shapes are changed where they lie
};
std::unordered_map<WORD, ModelKey> g_sent;
const BYTE* g_materialsAt = nullptr;
DWORD g_materialCount = 0;
std::vector<BYTE> g_scratch;

const BYTE* ShapeEntry(WORD handle) {
    const BYTE* table = Peek<const BYTE*>(kShapeTable);
    if (!table || handle == 0 || handle > Peek<WORD>(kShapeCount)) return nullptr;
    return table + (size_t)handle * kShapeEntryBytes;
}

const DWORD kShapeMagic = 0x73687069;
const DWORD kFaceTri = 0xBC, kFaceQuad = 0x168, kFaceBlock = 0xAC;
const size_t kMaxModelBytes = 8u << 20;

// Reads a shape out of the game's memory into a Model record. The memory is the game's and may
// be anything, so every read is guarded. Returns the record's size, 0 if the shape makes no sense.
size_t ReadModel(WORD handle, const BYTE* entry, const BYTE* shape, BYTE* out, size_t capacity, ModelKey* key) {
    __try {
        if (Peek<DWORD>((DWORD)(DWORD_PTR)shape) != kShapeMagic) return 0;
        const DWORD pointCount = *(const DWORD*)(shape + 4), faceCount = *(const DWORD*)(shape + 8);
        const float* points = *(const float* const*)(shape + 0x24);
        const BYTE* faces = *(const BYTE* const*)(shape + 0x14);
        if (!points || pointCount == 0 || pointCount > 100000 || faceCount > 100000 || (faceCount && !faces)) return 0;
        key->shape = shape;
        key->points = (const BYTE*)points;
        key->faces = faces;
        key->pointCount = pointCount;
        key->faceCount = faceCount;

        size_t need = sizeof(rec::Model) + (size_t)pointCount * 12 + (size_t)faceCount * 2 * sizeof(rec::Tri);
        if (need > capacity) return 0;
        rec::Model m = {};
        m.id = handle;
        for (int i = 0; i < 31 && entry[i] > ' ' && entry[i] < 127; ++i) m.name[i] = (char)entry[i];
        m.pointCount = pointCount;
        m.faceCount = faceCount;
        m.radius = (float)*(const int*)(shape + 0x2C);
        for (int i = 0; i < 3; ++i) {
            m.boxMin[i] = (float)*(const int*)(shape + 0x30 + i * 4);
            m.boxMax[i] = (float)*(const int*)(shape + 0x3C + i * 4);
        }
        BYTE* w = out + sizeof(rec::Model);
        memcpy(w, points, (size_t)pointCount * 12);
        w += (size_t)pointCount * 12;

        const BYTE* f = faces;
        DWORD tris = 0;
        for (DWORD i = 0; i < faceCount; ++i) {
            const DWORD size = *(const DWORD*)f;
            if (size != kFaceTri && size != kFaceQuad) return 0;
            const DWORD faceFlags = *(const DWORD*)(f + 4);
            const short* fn = (const short*)(f + 8);
            for (const BYTE* b = f + 0x10; b + kFaceBlock <= f + size; b += kFaceBlock) {
                rec::Tri t = {};
                memcpy(t.p, b, 12);
                if (t.p[0] >= pointCount || t.p[1] >= pointCount || t.p[2] >= pointCount) return 0;
                memcpy(t.normal, b + 0x20, 36);
                memcpy(t.uv, b + 0x44, 24);
                for (int k = 0; k < 3; ++k) t.faceNormal[k] = fn[k] / 16384.0f;
                t.material = (uint16_t) * (const DWORD*)(b + 0x18);
                t.flags = (uint16_t) * (const DWORD*)(b + 0x1C);
                t.face = (uint16_t)i;
                t.faceFlags = (uint16_t)faceFlags;
                memcpy(w, &t, sizeof(t));
                w += sizeof(t);
                ++tris;
            }
            f += size;
        }
        m.triCount = tris;
        memcpy(out, &m, sizeof(m));
        return (size_t)(w - out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

inline DWORD Sum(DWORD h, const BYTE* p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

// A checksum over a shape's points and over the parts of its faces that go into a Model (the
// game keeps working values of its own in the rest of a face). 0 if the shape cannot be read.
DWORD SumModel(const BYTE* shape) {
    __try {
        const DWORD pointCount = *(const DWORD*)(shape + 4), faceCount = *(const DWORD*)(shape + 8);
        const BYTE* points = *(const BYTE* const*)(shape + 0x24);
        const BYTE* f = *(const BYTE* const*)(shape + 0x14);
        if (!points || pointCount > 100000 || faceCount > 100000) return 0;
        DWORD h = Sum(2166136261u, points, (size_t)pointCount * 12);
        for (DWORD i = 0; i < faceCount; ++i) {
            const DWORD size = *(const DWORD*)f;
            if (size != kFaceTri && size != kFaceQuad) return 0;
            h = Sum(h, f, 0x10);
            for (const BYTE* b = f + 0x10; b + kFaceBlock <= f + size; b += kFaceBlock) {
                h = Sum(h, b, 12);
                h = Sum(h, b + 0x18, 0x44);
            }
            f += size;
        }
        return h ? h : 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void SendMaterials() {
    const BYTE* at = Peek<const BYTE*>(kMaterialTable);
    DWORD count = Peek<DWORD>(kMaterialCount);
    if (!at || count == 0 || count > 4096 || (at == g_materialsAt && count == g_materialCount)) return;
    if (IsBadReadPtr(at, (size_t)count * rec::kMaterialBytes)) return;
    g_materialsAt = at;
    g_materialCount = count;
    std::vector<BYTE> out(sizeof(rec::Materials) + (size_t)count * rec::kMaterialBytes);
    rec::Materials m = {count, 0};
    memcpy(out.data(), &m, sizeof(m));
    memcpy(out.data() + sizeof(m), at, (size_t)count * rec::kMaterialBytes);
    Send(rec::kMaterials, out.data(), out.size());
}

// Makes sure the helper has this model. `points`, when given, is what the game is transforming
// right now: it has to be the shape's own points, or the shape is not what it is taken for.
bool EnsureModel(WORD handle, const float* points, int count) {
    static unsigned changedLogged = 0;
    const BYTE* entry = ShapeEntry(handle);
    if (!entry) return false;
    const BYTE* shape = Peek<const BYTE*>((DWORD)(DWORD_PTR)(entry + kShapeEntryData));
    if (!shape || IsBadReadPtr(shape, 0x48)) {
        ++g_stats.notLoaded;
        return false;
    }
    auto it = g_sent.find(handle);
    DWORD sum = 0;
    if (it != g_sent.end() && it->second.shape == shape && it->second.points == *(const BYTE* const*)(shape + 0x24) &&
        it->second.faces == *(const BYTE* const*)(shape + 0x14) && it->second.pointCount == *(const DWORD*)(shape + 4) &&
        it->second.faceCount == *(const DWORD*)(shape + 8)) {
        if (!points) return true;   // only listed, not being drawn: taken as it was sent
        if ((const BYTE*)points != it->second.points || (DWORD)count != it->second.pointCount) return false;
        sum = SumModel(shape);
        if (sum == it->second.sum) return true;
        if (changedLogged++ < 12) LOGI("scene: shape %u '%.31s' has changed where it lies; it is sent again", handle, (const char*)entry);
        ++g_stats.changed;
    }
    if (g_scratch.size() < kMaxModelBytes) g_scratch.resize(kMaxModelBytes);
    ModelKey key = {};
    size_t bytes = ReadModel(handle, entry, shape, g_scratch.data(), g_scratch.size(), &key);
    if (bytes == 0 || (points && ((const BYTE*)points != key.points || (DWORD)count != key.pointCount))) {
        if (g_stats.badModels++ < 8) LOGI("scene: shape %u could not be read as a model (%s)", handle, bytes ? "the points being drawn are not its own" : "its data makes no sense");
        return false;
    }
    key.sum = sum ? sum : SumModel(shape);
    SendMaterials();
    Send(rec::kModel, g_scratch.data(), bytes);
    g_sent[handle] = key;
    ++g_stats.models;
    g_stats.modelBytes += bytes;
    return true;
}

// ---- the hooks' work ------------------------------------------------------------------------

void __stdcall OnShape(DWORD shape, int routine) {
    Context c = {(WORD)shape, routine, rec::kNoPlace, -1};
    if (routine == rec::kPlaceShadow) {
        // the game's flat shadow: only said to exist, so that its triangles can be told apart
        EnsureView();
        rec::Place p = {};
        p.index = g_places++;
        p.view = g_view.id;
        p.model = c.shape;
        p.kind = rec::kPlaceShadow;
        Send(rec::kPlace, &p, sizeof(p));
        c.place = p.index;
        ++g_stats.shadows;
    }
    g_context.push_back(c);
}

void __stdcall OnShapeDone() {
    if (!g_context.empty()) g_context.pop_back();
}

// 004AF900 is about to transform `count` points: the start of a model, when a shape routine is at work.
void __stdcall OnTransform(const int* pos, int count, const float* points) {
    g_pendingPlace = rec::kNoPlace;
    if (g_context.empty()) return;
    Context& c = g_context.back();
    if (c.routine == rec::kPlaceShadow || c.place != rec::kNoPlace) return;
    const BYTE* ctx = Peek<const BYTE*>(kTransformContext);
    if (!ctx || !pos || !points || count <= 0) return;
    if (!EnsureModel(c.shape, points, count)) return;
    EnsureView();
    rec::Place p = {};
    p.index = g_places++;
    p.view = g_view.id;
    p.model = c.shape;
    p.kind = (uint16_t)c.routine;
    p.flags = (uint16_t)((Peek<int>(kFaceSwitch4) ? rec::kPlaceShow4 : 0) | (Peek<int>(kFaceSwitch10) ? rec::kPlaceShow10 : 0) |
                         (Peek<int>(kFaceWhole) ? rec::kPlaceWhole : 0));
    p.object = g_object;
    memcpy(p.m, ctx + 0x18, sizeof(p.m));
    for (int i = 0; i < 3; ++i) p.pos[i] = (float)pos[i];
    Send(rec::kPlace, &p, sizeof(p));
    c.place = p.index;
    g_pendingPlace = p.index;
    ++g_stats.places;
}

// 004AA2F0: room for a set of point records is being made; every set starts here.
void __stdcall OnAlloc(int count) {
    OpenSet o = {g_pendingPlace, count};
    g_pendingPlace = rec::kNoPlace;
    g_open.push_back(o);
}

// 004AA4D0: the newest set is given back. Its records hold what the game made of the points.
void __stdcall OnRelease() {
    if (g_open.empty()) return;
    OpenSet o = g_open.back();
    g_open.pop_back();
    if (o.place == rec::kNoPlace || !g_check || o.count <= 0 || o.count > 100000) return;
    const BYTE* t = Peek<const BYTE*>(kPointsBase);
    if (!t || IsBadReadPtr(t, (size_t)o.count * 0x20)) return;
    size_t bytes = sizeof(rec::Points) + (size_t)o.count * sizeof(rec::GamePoint);
    if (g_scratch.size() < bytes) g_scratch.resize(bytes);
    rec::Points head = {o.place, (uint32_t)o.count};
    memcpy(g_scratch.data(), &head, sizeof(head));
    rec::GamePoint* out = (rec::GamePoint*)(g_scratch.data() + sizeof(head));
    for (int i = 0; i < o.count; ++i, t += 0x20) {
        memcpy(&out[i].x, t, 12);
        memcpy(&out[i].sx, t + 0x0C, 8);
        memcpy(&out[i].flags, t + 0x18, 4);
    }
    Send(rec::kPoints, g_scratch.data(), bytes);
    g_stats.points += (unsigned)o.count;
}

void __stdcall OnFace() {
    if (!g_context.empty()) ++g_context.back().face;
}

void __stdcall OnPolygon(DWORD polygon) {
    if (!polygon) return;
    ++g_stats.polygons;
    // (The pool the polygons come out of hands the same places out again within a scene, many
    // times: what is remembered for a place is simply overwritten here.)
    Tag t = kNoTag;
    if (!g_context.empty() && g_context.back().place != rec::kNoPlace) {
        t.place = g_context.back().place;
        t.face = (uint32_t)std::max(g_context.back().face, 0);
        ++g_stats.tagged;
    } else if (g_context.empty() && g_other != rec::kMarkNothing) {
        t.face = g_other;
        if (g_other == rec::kMarkClouds) ++g_stats.cloudPolygons;
    }
    g_tags[polygon] = t;
}

void __stdcall OnPaint(DWORD polygon) {
    ++g_stats.painted;
    Tag t = kNoTag;
    auto it = g_tags.find(polygon);
    if (it != g_tags.end()) t = it->second;
    if (t.place != rec::kNoPlace) ++g_stats.paintedTagged;
    t.texture = (Peek<DWORD>(polygon + 0x24) & 1) ? Peek<WORD>(polygon + 0x1C) : 0;
    g_painting.push_back(t);
}

// Tells the helper where a texture lies in its sheet, when that is news. Called when the game
// is about to draw with it, by which time the painter has loaded it.
void SendSkin(uint32_t texture) {
    if (!texture || texture > Peek<WORD>(kTextureCount)) return;
    const DWORD table = Peek<DWORD>(kTextureTable);
    if (!table) return;
    const DWORD loaded = Peek<DWORD>(table + texture * kTextureBytes + 0x40);
    if (!loaded || Peek<DWORD>(loaded) != kLoadedTextureTag) return;
    rec::Skin s;
    s.texture = texture;
    s.offset[0] = Peek<float>(loaded + 0x54);
    s.offset[1] = Peek<float>(loaded + 0x58);
    s.scale[0] = Peek<float>(loaded + 0x5C);
    s.scale[1] = Peek<float>(loaded + 0x60);
    if (g_skins.size() <= texture) g_skins.resize(texture + 64, SkinSent{{0, 0, 0, 0}, false});
    SkinSent& was = g_skins[texture];
    if (was.sent && memcmp(was.v, s.offset, sizeof(was.v)) == 0) return;
    memcpy(was.v, s.offset, sizeof(was.v));
    was.sent = true;
    Send(rec::kSkin, &s, sizeof(s));
    ++g_stats.skins;
}

// The game adds a light to its list for the scene it is about to draw.
void __stdcall OnLight(const int* pos, int radius, const int* colour, DWORD from) {
    if (!g_on) return;
    EnsureView();
    rec::Light l = {};
    l.view = g_view.id;
    for (int i = 0; i < 3; ++i) {
        l.pos[i] = (float)pos[i];
        l.colour[i] = colour[i] / 16384.0f;
    }
    l.radius = (float)radius;
    l.source = from == kAddLightFromWorld ? g_worldLightFrom : from;
    Send(rec::kLight, &l, sizeof(l));
    ++g_stats.lights;
}

void __stdcall OnPaintDone() {
    if (!g_painting.empty()) g_painting.pop_back();
}

void __stdcall OnClouds() { g_other = rec::kMarkClouds; }
void __stdcall OnCloudsDone() { g_other = rec::kMarkNothing; }
void __stdcall OnObject(DWORD handle) { g_object = (WORD)handle; }
void __stdcall OnObjectDone() { g_object = 0; }

// ---- the world's fixed things ---------------------------------------------------------------

void SendWorld() {
    const BYTE* base = Peek<const BYTE*>(kWorldObjects);
    const int total = Peek<int>(kWorldObjectCount);
    if (!base || total <= 0 || total > 200000 || IsBadReadPtr(base, (size_t)total * kWorldObjectBytes)) return;
    rec::World head = {};
    head.total = (uint32_t)total;
    head.cellShift = Peek<int>(kWorldCellShift) + 14;
    head.cells[0] = Peek<int>(kWorldCellsX);
    head.cells[1] = Peek<int>(kWorldCellsY);
    head.cells[2] = Peek<int>(kWorldCellsZ);
    if (head.cellShift < 8 || head.cellShift > 30) return;
    const long long reach = (long long)g_radiusCells << head.cellShift;
    int eye[3];
    memcpy(eye, (const void*)(DWORD_PTR)kCameraPosition, sizeof(eye));

    std::vector<rec::WorldObject> list;
    for (int h = 1; h <= total; ++h) {
        const BYTE* o = base + (size_t)(h - 1) * kWorldObjectBytes;
        const WORD shape = *(const WORD*)(o + 0x50);
        if (!shape) continue;
        rec::WorldObject w = {};
        memcpy(w.pos, o + 0x18, 12);
        if (std::llabs((long long)w.pos[0] - eye[0]) > reach || std::llabs((long long)w.pos[2] - eye[2]) > reach) continue;
        w.object = (uint32_t)h;
        w.model = shape;
        w.yaw = *(const short*)(o + 0x3C);
        w.pitch = (short)*(const int*)(o + 0x40);
        w.flags = *(const DWORD*)(o + 0x48);
        w.custom = *(const DWORD*)o;
        list.push_back(w);
        if (list.size() >= 16384) break;
    }
    for (const auto& w : list) {
        if (!(w.flags & rec::kObjectHidden)) EnsureModel((WORD)w.model, nullptr, 0);
    }
    head.count = (uint32_t)list.size();
    std::vector<BYTE> out(sizeof(head) + list.size() * sizeof(rec::WorldObject));
    memcpy(out.data(), &head, sizeof(head));
    if (!list.empty()) memcpy(out.data() + sizeof(head), list.data(), list.size() * sizeof(rec::WorldObject));
    Send(rec::kWorld, out.data(), out.size());
    ++g_stats.worlds;
}

// ---- the hooks themselves -------------------------------------------------------------------

void* g_transform = nullptr;
void* g_alloc = nullptr;
void* g_polygon = nullptr;
void* g_paint = nullptr;
void* g_draw = nullptr;
void* g_drawFixed = nullptr;
void* g_drawShadow = nullptr;
void* g_objectRoutine = nullptr;
void* g_light = nullptr;
void* g_worldLight = nullptr;

// 004AF900: ecx = position, edx = count; on the stack: points, radius, flag
__declspec(naked) void TransformHook() {
    __asm {
        push ecx
        push edx
        push dword ptr [esp + 12]   // points
        push edx
        push ecx
        call OnTransform
        pop edx
        pop ecx
        jmp dword ptr [g_transform]
    }
}

// 004AA2F0: ecx = count
__declspec(naked) void AllocHook() {
    __asm {
        push ecx
        push edx
        push ecx
        call OnAlloc
        pop edx
        pop ecx
        jmp dword ptr [g_alloc]
    }
}

// 004AA4D0, whole: gives the points of the newest set back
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
__declspec(naked) void DrawFixedHook() {
    __asm {
        push ecx
        push edx
        push 1
        push ecx
        call OnShape
        pop edx
        pop ecx
        call dword ptr [g_drawFixed]
        push eax
        call OnShapeDone
        pop eax
        ret
    }
}

// 00481240: cx = shape, edx = matrix; on the stack: position, shade. Returns with "ret 8".
__declspec(naked) void DrawShadowHook() {
    __asm {
        push ecx
        push edx
        push 2
        push ecx
        call OnShape
        pop edx
        pop ecx
        push dword ptr [esp + 8]
        push dword ptr [esp + 8]
        call dword ptr [g_drawShadow]
        push eax
        call OnShapeDone
        pop eax
        ret 8
    }
}

// the face loops' "call 00480E60": ecx = face
__declspec(naked) void FaceHook() {
    __asm {
        push ecx
        push edx
        call OnFace
        pop edx
        pop ecx
        mov eax, kDrawFace
        jmp eax
    }
}

// 004A58E0: gives a new polygon in eax
__declspec(naked) void PolygonHook() {
    __asm {
        call dword ptr [g_polygon]
        push eax
        push ecx
        push edx
        push eax
        call OnPolygon
        pop edx
        pop ecx
        pop eax
        ret
    }
}

// 004A5870: ecx = polygon; hands it to its painter
__declspec(naked) void PaintHook() {
    __asm {
        push ecx
        push edx
        push ecx
        call OnPaint
        pop edx
        pop ecx
        call dword ptr [g_paint]
        push eax
        push ecx
        push edx
        call OnPaintDone
        pop edx
        pop ecx
        pop eax
        ret
    }
}

// 004A71F0: ecx = position in view space, edx = where the light ends, on the stack three colours
__declspec(naked) void LightHook() {
    __asm {
        push ecx
        push edx
        mov eax, [esp+8]         // where the call returns to
        push eax
        lea eax, [esp+16]        // the colours
        push eax
        push edx
        push ecx
        call OnLight
        pop edx
        pop ecx
        jmp dword ptr [g_light]
    }
}

// 004851F0: the same for a position in the world; only who called is noted
__declspec(naked) void WorldLightHook() {
    __asm {
        mov eax, [esp]
        mov dword ptr [g_worldLightFrom], eax
        jmp dword ptr [g_worldLight]
    }
}

// the one call of 00406DA0, which draws the cloud layers (no arguments)
__declspec(naked) void CloudHook() {
    __asm {
        call OnClouds
        mov eax, kDrawClouds
        call eax
        push eax
        call OnCloudsDone
        pop eax
        ret
    }
}

// 00495440: cx = one of the world's fixed things
__declspec(naked) void ObjectHook() {
    __asm {
        push ecx
        push edx
        push ecx
        call OnObject
        pop edx
        pop ecx
        call dword ptr [g_objectRoutine]
        push eax
        call OnObjectDone
        pop eax
        ret
    }
}

}  // namespace

bool LightingAsked() {
    if (_wcsicmp(g_rt.ini.GetStr(L"graphics", L"lighting", L"classic").c_str(), L"raytraced") != 0) return false;
    return _wcsicmp(g_rt.ini.GetStr(L"runtime", L"renderer", L"d3d11").c_str(), L"vulkan") == 0;
}

void CaptureApply() {
    const bool asked = g_rt.ini.GetBool(L"debug", L"scene_capture", false), lighting = LightingAsked();
    if (!lighting && _wcsicmp(g_rt.ini.GetStr(L"graphics", L"lighting", L"classic").c_str(), L"raytraced") == 0)
        LOGI("lighting: ray traced lighting needs the Vulkan renderer ([runtime] renderer=vulkan); the lighting stays the game's own");
    if (!g_rt.knownBuild || (!asked && !lighting)) return;
    if (g_rt.ini.GetBool(L"debug", L"scene_probe", false)) {
        LOGI("scene: the probe is on; capture stays off (they use the same places in the game)");
        return;
    }
    g_check = asked && g_rt.ini.GetBool(L"debug", L"scene_check", true);   // the lighting has no use for the check
    g_radiusCells = std::clamp(g_rt.ini.GetInt(L"debug", L"scene_radius", 4), 1, 64);

    static const BYTE transform[] = {0x83, 0xEC, 0x0C, 0x53, 0x55};
    static const BYTE alloc[] = {0xA1, 0xD8, 0x76, 0x54, 0x00};
    static const BYTE release[] = {0xE8, 0xFB, 0xFD, 0xFF, 0xFF};
    static const BYTE draw[] = {0x53, 0x56, 0x57, 0x8B, 0xDA};
    static const BYTE shadow[] = {0x83, 0xEC, 0x60, 0x53, 0x55};
    static const BYTE polygon[] = {0xA1, 0x3C, 0x77, 0x54, 0x00};
    static const BYTE paint[] = {0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x04};
    static const BYTE object[] = {0x83, 0xEC, 0x24, 0x53, 0x55};
    static const BYTE light[] = {0x51, 0x57, 0x8B, 0xF9, 0x8D, 0x04, 0x12};
    static const BYTE worldLight[] = {0x83, 0xEC, 0x10, 0x8B, 0x01};
    bool ok = patches::HookEntry(kTransformPoints, transform, 5, (void*)TransformHook, &g_transform, "scene capture (transform)");
    ok = ok && patches::HookEntry(kAllocPoints, alloc, 5, (void*)AllocHook, &g_alloc, "scene capture (points)");
    ok = ok && patches::ReplaceEntry(kReleasePoints, release, 5, (void*)ReleaseHook, "scene capture (release)");
    ok = ok && patches::HookEntry(kDrawShape, draw, 5, (void*)DrawHook, &g_draw, "scene capture (model)");
    ok = ok && patches::HookEntry(kDrawShapeCamera, draw, 5, (void*)DrawFixedHook, &g_drawFixed, "scene capture (fixed model)");
    ok = ok && patches::HookEntry(kDrawShapePlain, shadow, 5, (void*)DrawShadowHook, &g_drawShadow, "scene capture (shadow)");
    ok = ok && patches::RedirectCall(kFaceCall, kDrawFace, (void*)FaceHook, "scene capture (face)");
    ok = ok && patches::RedirectCall(kFaceCallFixed, kDrawFace, (void*)FaceHook, "scene capture (face of a fixed model)");
    ok = ok && patches::HookEntry(kNewPolygon, polygon, 5, (void*)PolygonHook, &g_polygon, "scene capture (polygon)");
    ok = ok && patches::HookEntry(kPaintPolygon, paint, 6, (void*)PaintHook, &g_paint, "scene capture (painter)");
    ok = ok && patches::HookEntry(kDrawWorldObject, object, 5, (void*)ObjectHook, &g_objectRoutine, "scene capture (world)");
    ok = ok && patches::RedirectCall(kCloudCall, kDrawClouds, (void*)CloudHook, "scene capture (clouds)");
    ok = ok && patches::HookEntry(kAddWorldLight, worldLight, 5, (void*)WorldLightHook, &g_worldLight, "scene capture (world lights)");
    ok = ok && patches::HookEntry(kAddLight, light, 7, (void*)LightHook, &g_light, "scene capture (lights)");
    g_on = ok;
    LOGI("scene: capture %s%s", ok ? "on" : "could not be set up completely; the scene is not sent", ok && g_check ? ", with the game's own points for checking" : "");
}

void CaptureBeforeDraw() {
    if (!g_on) return;
    const Tag t = g_painting.empty() ? kNoTag : g_painting.back();
    if (!(t != g_sentTag)) return;
    g_sentTag = t;
    SendSkin(t.texture);
    rec::Mark m = {t.place, t.face, t.texture};
    Send(rec::kMark, &m, sizeof(m));
    ++g_stats.marks;
}

void CaptureFrame() {
    if (!g_on) return;
    if (g_viewThisFrame && g_frame % 30 == 0) SendWorld();
    ++g_frame;
    g_places = 0;
    g_viewThisFrame = false;
    g_context.clear();
    g_open.clear();
    g_painting.clear();
    g_tags.clear();
    g_sentTag = kNoTag;
    g_pendingPlace = rec::kNoPlace;
    g_object = 0;
    g_other = rec::kMarkNothing;
    if (g_frame % 900 == 0) {
        LOGI("scene: %u frames: %llu models placed and %llu shadows, %llu views, %llu models sent (%llu KB), %llu points, %llu lists of the world", g_frame, g_stats.places,
             g_stats.shadows, g_stats.views, g_stats.models, g_stats.modelBytes >> 10, g_stats.points, g_stats.worlds);
        LOGI("scene: %llu polygons made, %llu of them part of a placed model; %llu painted, %llu of those part of one; %llu marks; %llu times a shape was not in memory, %llu unreadable, %llu sent again because changed; %llu polygons of the cloud layer",
             g_stats.polygons, g_stats.tagged, g_stats.painted, g_stats.paintedTagged, g_stats.marks, g_stats.notLoaded, g_stats.badModels, g_stats.changed, g_stats.cloudPolygons);
    }
}

}  // namespace hw::scene
