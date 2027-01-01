// The ray-traced lighting, on the scene's side: hands the captured scene (scene_view.h) to a
// renderer that can trace rays (gfx/ray_scene.h) and decides, draw by draw, what of the game's
// own triangles is still drawn.
//
// A frame goes like this. The game first places everything it is going to draw (the Place
// records), then paints: the faces of the placed models, then its cloud layers, then smoke,
// shots, glows and the like. At the first painted face of a placed model the whole captured
// scene is traced in one go (Relight), into the 3D view and its depth buffer. From then on the
// faces of the models that were traced are left out, as are the game's flat shadows; everything
// else the game paints (glass, clouds, effects) is drawn as the game draws it, on top.
//
// What lights the scene:
//   the sun     which the game does not have: it only brightens and dims its world with the
//               clock. Here it crosses the sky with that clock and is as strong as the game's
//               own measure of daylight says.
//   the sky     light from all around, in the colour of the game's haze
//   glows       parts of models whose material shines (lamps, signs, lit windows): each becomes
//               a light where it is, and shines itself
//   the game's own lights for a frame (shots, explosions, lightning)
// How rough or metallic a material is, and how strongly it shines, the game's data does not
// say: that is the table of properties below, which a file (materials.ini) can add to.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>

#include "common/log.h"
#include "scene_view.h"

namespace hw::render {

using namespace gfx;
namespace rec = gfx::scene;

namespace {

const uint32_t kNone = 0xFFFFFFFFu;
const float kPi = 3.14159265f;

// The look, in numbers. Light is measured so that a white wall facing a light of strength 1 is
// as bright as 1; the exposure then brings the picture into what a screen can show.
const float kSunStrength = 3.0f;      // the sun at full daylight
const float kSunWarmth = 0.35f;       // how far its colour goes from white toward the haze's
const float kSkyFill = 0.25f;         // the share of the sky's light that reaches even where the sky cannot be seen (outdoors)
const float kSunWidth = 0.03f;        // the tangent of half its width: through haze it is wide, and its shadows soft
const float kSkyStrength = 1.5f;      // the sky's light against the haze colour as the game shows it
const float kSkyGrey = 0.55f;          // how far the sky's light goes from the haze's colour toward grey
const float kSkyBelow = 0.3f;         // how much of it also comes from below (haze, ground)
const float kAmbient[3] = {0.011f, 0.011f, 0.013f};   // light that is everywhere, so nothing is ever black
// The craft the eye sits in: the game gives it only the frame round the view, with nothing behind
// the pilot for light to come in by or bounce off. So it gets a share of the light outside.
const float kCabinFill = 1.2f;        // as much light as a view as bright as 1 sends in, in the colour of the light outside
const float kCabinRadius = 40000.0f;  // a model larger than this is not a craft (a moth's is about 10,000)
const float kCabinMargin = 40.0f;
// Indoors (a hangar is a scene of its own) there is no sky. In its place: the light that a room's
// lamps leave everywhere by bouncing about, with less of it in corners and under things.
const float kIndoorLight[3] = {0.050f, 0.048f, 0.044f};
const float kIndoorReach = 6000.0f;   // how far something has to be to no longer be in that light's way (a moth is about 15,000 long)
const float kIndoorBelow = 0.7f;
const float kIndoorFill = 0.35f;
const float kGlowStrength = 6.0f;     // how bright a material that shines fully is
// Light that reaches a surface by way of another, where it is traced (the quality levels from
// "medium" up). What the fills above stand in for is then worked out, but for one bounce only:
// a smaller fill stays for the light that bounces more than once.
const float kBounceStrength = 1.0f;   // how much of the bounced light counts
const float kBounceFill = 0.08f;      // kSkyFill then
const float kIndoorBounceFill = 0.15f;   // kIndoorFill then
const float kIndoorBounced = 0.45f;   // and kIndoorLight times this
// What each quality level asks for: rays through a pixel, toward the sun and into the sky; rays
// for bounced light and for reflections; how many times smaller than the screen's their picture
// is each way; how often that picture is smoothed.
// And for the air: samples through the clouds along a pixel's ray, from each of those toward
// the sun, and through the haze.
struct Quality {
    const char* name;
    int pixelRays, sunRays, skyRays, bounceRays, mirrorRays, divide, smooth;
    int cloudSteps, cloudSunSteps, hazeSteps;
};
const Quality kQuality[4] = {
    {"low", 1, 1, 2, 0, 0, 1, 0, 24, 3, 6},
    {"medium", 1, 2, 3, 1, 1, 2, 3, 32, 4, 8},
    {"high", 1, 2, 3, 1, 1, 1, 3, 48, 4, 12},
    {"ultra", 2, 4, 4, 2, 1, 1, 3, 72, 6, 20},
};

// The air. The game has four flat layers of cloud, the lowest 488000 units up and the next as
// far above it again; only the lowest two are ever near enough to show through the haze. The
// volume starts at the lowest layer's height and is a good part of that gap thick. The game
// draws its layers from a texture laid out in tiles 976000 units across, which it slides along
// x and z alike, one tile for every 40000 ticks of a clock of its own (00406C60); the pattern
// here drifts the same way at the same speed.
const float kCloudThick = 0.5f;        // the volume's thickness, against the gap between the game's two lowest layers
const float kCloudCover = 0.36f;       // how much of the layer is cloud
const float kCloudDim = 1.0f / 14000.0f;   // a cloud this many units thick dims what is behind it to about a third
const double kCloudPattern = 976000.0;   // the pattern repeats as the game's does, once a tile
const double kCloudDrift = 976000.0 / 40000.0; // units along x, and along z, for each tick of the game's cloud clock
const double kClockPerTick = 268435456.0 / 1440000.0;   // that clock counts thousandths of a second, and the game's day (2^28 of its time of day) lasts 24 minutes: measured in a run, 186.3 of the one for each of the other
const float kCloudSunShown = 4.4f;     // a cloud in full sun, against the brightness of the game's sky
const float kCloudSkyGrey = 0.35f;
const float kCloudSkyShown = 0.85f;     // a cloud in the sky's light alone, against the game's sky
const float kCloudShade = 0.35f;       // how much of the sun's light still reaches the ground under the thickest cloud
const float kHazeCatch = 1.0f / 2.5e6f;    // the light the air catches from the sun, per unit of length (see relight_air_ps.hlsl)
const float kHazeSunShown = 1.0f;      // that light's colour: the sun's, gone this far to the haze's hue
const float kHazeHue = 0.6f;
const float kLampHalo = 0.22f;         // how bright the air right beside a lamp is, against the lamp
const float kLampReach = 6.0f;         // and how many of the lamp's own sizes that glow reaches
const float kLampNear = 12000.0f;      // a lamp nearer the eye than this has no glow in the air (a craft is some 20000 units long); one four times as far has all of it
const float kLampHaloIndoors = 0.4f;   // the glow indoors, against the glow out in the haze
const float kCloudNight = 0.022f;      // clouds are never darker than this (as the screen shows it, linear): they show faintly at night
const float kLampGlow = 0.3f;         // a material that shines at least this much by the table also lights what is around it
const float kFaintLight = 0.004f;     // a light reaches as far as it is at least this bright
const float kMaxLightReach = 700000.0f;
const int kMaxGlowsPerModel = 12;
const size_t kMaxLights = 4096;
const float kGameLightStrength = 1.5f;
const float kGameLightSize = 0.3f;    // a light of the game's as a thing, against how far it reaches: the game's lights fade evenly, not with the square of the distance
const uint32_t kMaxSkins = 8192;     // the game's texture numbers run to a little over a thousand

// Places in the game's code that add lights the ray-traced picture has no use for: the
// "daylight" high over each crater (the sun and the sky stand in for it), and the light the
// small target view sets up for itself. The others seen so far: 004343B7, a lamp under every
// face of tunnel roof where daylight does not reach (reddish, reaching 244,000 units), and
// 00420D50, lightning (blue-white, reaching across the crater).
const uint32_t kCraterLights = 0x0043680C, kTargetViewLightA = 0x0043A1D5, kTargetViewLightB = 0x0043A273;

// The table of properties the renderer starts from: a material's name (* = any run of
// characters), roughness (0 mirror .. 1 dull), metal (0 .. 1), and how strongly it shines when
// the game marks it as lit by itself (-1 = not said; later lines win). The game marks many
// things that way only so that they can be seen in the dark; those shine a little. Lamps,
// signs and lit windows shine properly.
struct BuiltIn {
    const char* pattern;
    float rough, metal, glow;
};
const BuiltIn kBuiltIn[] = {
    {"*", 0.85f, 0.0f, 0.12f},
    {"*METAL*", 0.5f, 0.6f, -1},
    {"SHINY METAL*", 0.3f, 0.7f, -1},
    {"GLOSS*", 0.3f, 0.0f, -1},
    {"MATT*", 0.95f, 0.0f, -1},
    {"*PLASTIC*", 0.5f, 0.0f, -1},
    {"MOTH*", 0.5f, 0.35f, -1},          // hulls: painted metal
    {"R1*", 0.5f, 0.35f, -1},
    {"POD*", 0.55f, 0.3f, -1},
    {"MOTHPIT*", 0.8f, 0.0f, 0.1f},      // the cockpit around the pilot
    {"MOTH?CON*", 0.8f, 0.0f, 0.25f},    // its consoles
    {"MOTHSEAT*", 0.9f, 0.0f, -1},
    {"STRUTS*", 0.6f, 0.5f, 0.03f},
    {"MFDISP*", 0.4f, 0.0f, 0.5f},
    {"MONOTRAM*", 0.5f, 0.4f, -1},
    {"RAIL_*", 0.5f, 0.6f, -1},
    {"CRATER*", 0.95f, 0.0f, -1},
    {"GROUND*", 0.95f, 0.0f, -1},
    {"TUN*", 0.9f, 0.0f, -1},
    {"HANG*", 0.7f, 0.0f, -1},
    {"HANGFLOO*", 0.2f, 0.4f, -1},       // a steel deck worn smooth: it shows what stands on it
    {"AIRLOCK*", 0.6f, 0.3f, 0.08f},
    {"ALOCK*", 0.6f, 0.3f, 0.08f},
    {"UCBAY*", 0.8f, 0.0f, 0.1f},
    {"PODBAY*", 0.8f, 0.0f, 0.3f},
    {"WELL*", 0.8f, 0.0f, 0.6f},         // the lightwells
    {"TESTSKY*", 1.0f, 0.0f, 0.3f},
    {"LAMP*", 0.6f, 0.0f, 1.0f},
    {"GLIGHT*", 0.6f, 0.0f, 1.0f},
    {"RAIL_LIGHT*", 0.6f, 0.0f, 1.0f},
    {"LOCKLIGHT*", 0.6f, 0.0f, 0.06f},      // the striped panels of an airlock's doors: lit, but no lamps
    {"AIRLOCKSIGNAL*", 0.6f, 0.0f, 0.8f},
    {"ILLUM WINDOW*", 0.3f, 0.0f, 0.55f},
    {"LOGO_*", 0.5f, 0.0f, 0.5f},
    {"EXPLODE*", 0.8f, 0.0f, 1.0f},
};

// Does a name fit a pattern in which * stands for any run of characters and ? for any one?
// Upper and lower case are the same.
bool Fits(const char* pattern, const char* name) {
    if (!*pattern) return !*name;
    if (*pattern == '*') {
        for (const char* n = name;; ++n) {
            if (Fits(pattern + 1, n)) return true;
            if (!*n) return false;
        }
    }
    if (!*name) return false;
    if (*pattern != '?' && toupper((unsigned char)*pattern) != toupper((unsigned char)*name)) return false;
    return Fits(pattern + 1, name + 1);
}

inline float Linear(float c) { return std::pow(std::max(c, 0.0f), 2.2f); }

// The same for the strength of one of the game's lights, which may be more than 1 (full):
// beyond 1 it goes on in a straight line.
inline float LinearLight(float c) { return c <= 1.0f ? Linear(c) : 1.0f + (c - 1.0f) * 2.2f; }

inline void Cross3(const float* a, const float* b, float* out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

// scene = m . (p, 1), with m three rows of four
inline void ToScene(const float* m, const float* p, float* out) {
    for (int j = 0; j < 3; ++j) out[j] = m[j * 4] * p[0] + m[j * 4 + 1] * p[1] + m[j * 4 + 2] * p[2] + m[j * 4 + 3];
}

double Seconds() {
    static LARGE_INTEGER freq = {};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)freq.QuadPart;
}

}  // namespace

void SceneView::SetLighting(const Settings& settings, const std::wstring& materialsFile) {
    light_ = settings;
    relightAsked_ = settings.lighting != 0;
    rules_.clear();
    for (const BuiltIn& b : kBuiltIn) {
        MaterialRule r;
        r.pattern = b.pattern;
        r.rough = b.rough;
        r.metal = b.metal;
        r.glow = b.glow;
        rules_.push_back(r);
    }
    if (relightAsked_ && !materialsFile.empty()) LoadMaterialRules(materialsFile);
    ApplyMaterialRules();
}

// materials.ini: one material to a line,
//     name = roughness, metal, glow
// where the name may hold * and ?, and - leaves a value as it is. Lines starting with ; or #
// and section headings are passed over.
void SceneView::LoadMaterialRules(const std::wstring& file) {
    FILE* f = _wfopen(file.c_str(), L"r");
    if (!f) return;
    char line[512];
    int taken = 0, bad = 0;
    while (fgets(line, sizeof(line), f)) {
        char* s = line;
        while (*s == ' ' || *s == '\t') ++s;
        if (!*s || *s == ';' || *s == '#' || *s == '[' || *s == '\r' || *s == '\n') continue;
        char* eq = strrchr(s, '=');
        if (!eq) {
            ++bad;
            continue;
        }
        *eq = 0;
        std::string name(s);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
        MaterialRule r;
        r.pattern = name;
        float* into[3] = {&r.rough, &r.metal, &r.glow};
        const char* p = eq + 1;
        bool ok = !name.empty();
        for (int i = 0; i < 3 && ok; ++i) {
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == '-' && (p[1] == ',' || p[1] == ' ' || p[1] == '\t' || p[1] == 0 || p[1] == '\r' || p[1] == '\n')) {
                ++p;
            } else if (*p && *p != '\r' && *p != '\n') {
                char* end = nullptr;
                const double v = strtod(p, &end);
                if (end == p) ok = false;
                else *into[i] = (float)std::clamp(v, 0.0, i == 2 ? 8.0 : 1.0);
                p = end;
            }
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == ',') ++p;
        }
        if (!ok) {
            ++bad;
            continue;
        }
        rules_.push_back(r);
        ++taken;
    }
    fclose(f);
    LOGI("lighting: %d lines of materials' properties read from %ls%s", taken, file.c_str(), bad ? " (some lines could not be read and were passed over)" : "");
}

// Gives every material its properties by the table. When that changes which materials are left
// to the game, which have holes or which are lamps, the meshes and glows made from them are
// made again (look_ says so).
void SceneView::ApplyMaterialRules() {
    bool changed = false;
    for (Material& m : materials_) {
        float rough = 0.85f, metal = 0.0f, glow = 0.12f;
        for (const MaterialRule& r : rules_) {
            if (!Fits(r.pattern.c_str(), m.name)) continue;
            if (r.rough >= 0.0f) rough = r.rough;
            if (r.metal >= 0.0f) metal = r.metal;
            if (r.glow >= 0.0f) glow = r.glow;
        }
        const bool lamp = glow >= kLampGlow, glass = m.clearness > 0.0f || m.seeThroughSeen;
        if (lamp != m.lamp || glass != m.seeThrough) changed = true;
        m.rough = rough;
        m.metal = metal;
        m.shine = glow;
        m.glow = glow * m.emissive;
        m.lamp = lamp;
        m.seeThrough = glass;
    }
    if (changed) ++look_;
    materialsDirty_ = true;
}

// A texture was filled: a small copy is kept, from which the colour of any part of it can be
// had later (a lamp's light has the colour of its texture).
void SceneView::TextureFilled(TextureId id, const uint32_t* bgra, int width, int height) {
    if (!relightAsked_ || !id || width <= 0 || height <= 0) return;
    Thumb& t = thumbs_[id];
    const int bw = std::max(1, width / 64), bh = std::max(1, height / 64);
    t.w = width / bw;
    t.h = height / bh;
    t.px.assign((size_t)t.w * t.h, 0);
    for (int ty = 0; ty < t.h; ++ty) {
        for (int tx = 0; tx < t.w; ++tx) {
            unsigned sum[3] = {0, 0, 0}, n = 0;
            for (int y = ty * bh; y < (ty + 1) * bh; ++y) {
                for (int x = tx * bw; x < (tx + 1) * bw; ++x) {
                    const uint32_t c = bgra[(size_t)y * width + x];
                    if ((c >> 24) < 128) continue;   // left out by the game
                    sum[0] += (c >> 16) & 0xFF;
                    sum[1] += (c >> 8) & 0xFF;
                    sum[2] += c & 0xFF;
                    ++n;
                }
            }
            if (n) t.px[(size_t)ty * t.w + tx] = (uint32_t)(n * 255 / (unsigned)(bw * bh)) << 24 | (sum[0] / n) << 16 | (sum[1] / n) << 8 | (sum[2] / n);
        }
    }
    for (SkinData& k : skins_)
        if (k.sheet == id) k.colourKnown = false;
}

SceneView::SkinData* SceneView::SkinFor(uint32_t number) {
    if (!number || number >= kMaxSkins) return nullptr;
    if (skins_.size() <= number) skins_.resize((size_t)number + 64);
    return &skins_[number];
}

// The game says where one of its textures lies in its sheet.
void SceneView::PlaceSkin(const rec::Skin& s) {
    SkinData* k = SkinFor(s.texture);
    if (!k) return;
    memcpy(k->offset, s.offset, sizeof(k->offset));
    memcpy(k->scale, s.scale, sizeof(k->scale));
    k->colourKnown = false;
    skinsDirty_ = true;
    ++rl_.skins;
}

// The average colour of one of the game's textures, once it has been drawn with.
bool SceneView::SkinColour(uint32_t number, uint32_t* rgb) {
    if (!number || number >= skins_.size()) return false;
    SkinData& k = skins_[number];
    if (!k.sheet) return false;
    if (!k.colourKnown) {
        auto it = thumbs_.find(k.sheet);
        if (it == thumbs_.end() || it->second.px.empty()) return false;
        const Thumb& t = it->second;
        const float u0 = std::min(k.offset[0], k.offset[0] + k.scale[0]), u1 = std::max(k.offset[0], k.offset[0] + k.scale[0]);
        const float v0 = std::min(k.offset[1], k.offset[1] + k.scale[1]), v1 = std::max(k.offset[1], k.offset[1] + k.scale[1]);
        const int x0 = std::clamp((int)std::floor(u0 * t.w + 0.5f), 0, t.w - 1), x1 = std::clamp((int)std::floor(u1 * t.w + 0.5f), x0 + 1, t.w);
        const int y0 = std::clamp((int)std::floor(v0 * t.h + 0.5f), 0, t.h - 1), y1 = std::clamp((int)std::floor(v1 * t.h + 0.5f), y0 + 1, t.h);
        unsigned long long sum[3] = {0, 0, 0}, weight = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const uint32_t c = t.px[(size_t)y * t.w + x];
                const unsigned a = c >> 24;
                sum[0] += (unsigned long long)((c >> 16) & 0xFF) * a;
                sum[1] += (unsigned long long)((c >> 8) & 0xFF) * a;
                sum[2] += (unsigned long long)(c & 0xFF) * a;
                weight += a;
            }
        }
        k.colour = weight ? (uint32_t)(sum[0] / weight) << 16 | (uint32_t)(sum[1] / weight) << 8 | (uint32_t)(sum[2] / weight) : 0x808080u;
        k.colourKnown = true;
    }
    *rgb = k.colour;
    return true;
}

// ---- what the game's own draws tell ------------------------------------------------------------

// The game painted a face of a placed model: with which texture, and does it leave texels out?
//
// Most faces are painted once. Some surfaces (crater walls, hangar floors) in three layers: a
// texture of fine grain repeated many times over the face, a second one added to it (neither
// written into the depth buffer), and then the face's own texture multiplied into that and
// doubled. The layer that writes depth is the face itself.
void SceneView::LearnFace(Backend* be, ModelData& m, const DrawState& state) {
    if (!relightAsked_) return;
    const uint32_t first = m.faceTri[mark_.face];
    const uint16_t mat = m.tris[first].material;
    if (!state.zWrite) {
        if (mat >= materials_.size() || !state.texture) return;
        Material& material = materials_[mat];
        const int layer = !state.blendEnable ? 0 : state.srcBlend == 2 && state.dstBlend == 2 ? 1 : -1;   // D3DBLEND_ONE, ONE: added
        if (layer < 0 || !material.detail[layer]) return;
        if (SkinData* k = SkinFor(material.detail[layer])) {
            if (k->sheet != state.texture) {
                k->sheet = state.texture;
                k->colourKnown = false;
                skinsDirty_ = true;
            }
        }
        // how many times the grain repeats: the largest coordinate of a face's corners in this
        // layer against the largest in the model (the same for a whole face; less where the game
        // cut the face off at the screen's edge, so the largest ever seen is it)
        float most = 0.0f;
        for (uint32_t i = first; i < m.tris.size() && m.tris[i].face == mark_.face; ++i)
            for (int k = 0; k < 3; ++k) most = std::max({most, std::fabs(m.tris[i].uv[k][0]), std::fabs(m.tris[i].uv[k][1])});
        if (most > 0.01f && lastDrawMostUv_ > 0.0f) {
            const float repeat = std::round(lastDrawMostUv_ / most);
            if (repeat > material.detailRepeat && repeat <= 1024.0f) {
                material.detailRepeat = repeat;
                materialsDirty_ = true;
            }
        }
        return;
    }
    if (state.blendEnable && state.srcBlend == 5 && state.dstBlend == 6) return;   // mixed with what is behind it: glass, not a face of its own
    // which of the game's textures: as the game says with the draw, or (older recordings) the material's own
    uint32_t skin = 0;
    if (state.texture) skin = mark_.texture ? mark_.texture : mat < materials_.size() ? materials_[mat].texture : 0;
    if (mat < materials_.size()) {
        Material& material = materials_[mat];
        material.drawnWith = state.texture;
        const bool cutout = state.texture && (state.colorKeyEnable || state.alphaTestEnable);
        if (cutout && !material.cutout) {
            material.cutout = true;
            materialsDirty_ = true;
            ++look_;
        }
    }
    if (SkinData* k = SkinFor(skin)) {
        if (k->sheet != state.texture) {   // first seen, or the game has moved it to another sheet
            k->sheet = state.texture;
            k->colourKnown = false;
            skinsDirty_ = true;
        }
    } else {
        skin = 0;
    }
    if (m.faceTexture.size() != m.faceTri.size()) m.faceTexture.assign(m.faceTri.size(), kNone);
    if (m.faceTexture[mark_.face] == skin) return;
    m.faceTexture[mark_.face] = skin;
    RayScene* rays = be->Rays();
    if (!rays || m.rayLook != look_) return;
    for (RayVariant& v : m.ray) {
        if (!v.mesh) continue;
        for (uint32_t i = first; i < m.tris.size() && m.tris[i].face == mark_.face; ++i)
            if (v.triOf[i] != kNone) rays->SetTriangleSkin(v.mesh, v.triOf[i], skin ? skin : kRayNoSkin);
    }
}

// One of the game's draws of a placed model's face (or of its flat shadow) while the ray-traced
// lighting is asked for. True when the ray-traced picture stands in this frame; *drop then says
// whether this draw is left out.
bool SceneView::RelightDraw(Backend* be, PlaceData& pl, const DrawState& state, bool* drop) {
    *drop = false;
    if (!relightAsked_) return false;
    RayScene* rays = be->Rays();
    if (!rays) {
        if (!relightSaid_) {
            relightSaid_ = true;
            LOGI("lighting: ray traced was asked for, but the renderer '%s' cannot trace rays here; the lighting is the game's own", be->Name());
        }
        return false;
    }
    if (pl.view < 0) return false;
    if (views_[pl.view].viewMode != 0) {   // the nightscope and the like: the game's own picture, which it tints itself
        ++rl_.tinted;
        return false;
    }
    if (!tracedThisFrame_ && !traceFailed_) {
        tracedThisFrame_ = Relight(be, pl.view);
        traceFailed_ = !tracedThisFrame_;
        tracedView_ = pl.view;
        if (!relightSaid_ && tracedThisFrame_) {
            relightSaid_ = true;
            LOGI("lighting: ray traced");
        }
        if (traceFailed_) ++rl_.failed;
    }
    if (!tracedThisFrame_) return false;
    if (pl.view != tracedView_) {   // a second view in one frame: the game's own
        ++rl_.otherViews;
        return false;
    }
    if (pl.p.kind == rec::kPlaceShadow) {   // the game's flat shadows: the rays cast real ones
        *drop = true;
        ++rl_.dropped;
        return true;
    }
    if (!pl.traced || !pl.model) {   // placed after the picture was traced, or a model that was never sent
        ++rl_.passedLate;
        return true;
    }
    const ModelData& m = *pl.model;
    if (mark_.face < m.faceTri.size() && m.faceTri[mark_.face] != kNone) {
        const uint16_t mat = m.tris[m.faceTri[mark_.face]].material;
        if (mat < materials_.size()) {
            Material& material = materials_[mat];
            // The game paints some faces in several layers (see LearnFace): all of them go with the
            // face. Only what it mixes with what is behind it (D3DBLEND_SRCALPHA, INVSRCALPHA) is glass.
            if (state.blendEnable && state.srcBlend == 5 && state.dstBlend == 6 && !material.seeThrough) {
                material.seeThroughSeen = true;
                LOGI("lighting: the game blends material %u '%s' with what is behind it (factors %u and %u); it is left to the game's own drawing", mat, material.name, state.srcBlend,
                     state.dstBlend);
                ApplyMaterialRules();
            }
            if (material.seeThrough) {   // glass is not in the ray-traced picture: the game draws it over it
                ++rl_.passedGlass;
                return true;
            }
        }
    }
    *drop = true;
    ++rl_.dropped;
    return true;
}

// ---- meshes ------------------------------------------------------------------------------------

// A model's triangles as the ray tracer takes them, for one setting of its face switches:
// without the faces switched off and without glass.
void SceneView::FillMesh(const ModelData& m, unsigned variant, RayVariant& v, std::vector<RayCorner>& corners, std::vector<RayTriangle>& tris) const {
    corners.clear();
    tris.clear();
    v.triOf.assign(m.tris.size(), kNone);
    v.holes = false;
    const bool known = m.faceTexture.size() == m.faceTri.size();
    for (uint32_t i = 0; i < m.tris.size(); ++i) {
        const rec::Tri& t = m.tris[i];
        if (((t.faceFlags & 4) && !(variant & 1)) || ((t.faceFlags & 0x10) && !(variant & 2))) continue;
        const uint16_t mat = t.material < materials_.size() ? t.material : 0;
        if (mat < materials_.size() && materials_[mat].seeThrough) continue;
        if (mat < materials_.size() && materials_[mat].cutout) v.holes = true;
        for (int k = 0; k < 3; ++k) {
            RayCorner c;
            memcpy(c.p, &m.points[(size_t)t.p[k] * 3], 12);
            memcpy(c.n, (t.flags & 2) ? t.normal[k] : t.faceNormal, 12);
            c.uv[0] = t.uv[k][0];
            c.uv[1] = t.uv[k][1];
            corners.push_back(c);
        }
        RayTriangle out;
        out.material = mat;
        const uint32_t seen = known && t.face < m.faceTexture.size() ? m.faceTexture[t.face] : kNone;
        if (seen == kNone) out.skin = (t.flags & 1) ? 0 : kRayNoSkin;   // not painted yet: the material's own, if the face has one at all
        else out.skin = seen ? seen : kRayNoSkin;
        v.triOf[i] = (uint32_t)tris.size();
        tris.push_back(out);
    }
    v.tris = (uint32_t)tris.size();
}

void SceneView::DropMeshes(RayScene* rays, ModelData& m) {
    for (RayVariant& v : m.ray) {
        if (v.mesh) {
            rays->RemoveMesh(v.mesh);
            --rl_.meshes;
        }
        v = RayVariant();
    }
}

// Sees to it that the ray tracer has this model for this setting of its face switches. False
// when it could not be made; a model of which nothing is left (all glass) counts as made.
bool SceneView::EnsureMesh(RayScene* rays, ModelData& m, unsigned variant) {
    if (m.rayLook != look_) {   // which faces are in, or which have holes, has changed
        DropMeshes(rays, m);
        m.rayLook = look_;
        m.rayStale = false;
    }
    if (m.rayStale) {   // the game changed the model: its meshes follow, in place where they can
        m.rayStale = false;
        for (unsigned i = 0; i < 4; ++i) {
            RayVariant& v = m.ray[i];
            if (!v.mesh) {
                v = RayVariant();
                continue;
            }
            const uint32_t mesh = v.mesh, before = v.tris;
            const bool holes = v.holes;
            FillMesh(m, i, v, cornerScratch_, triScratch_);
            v.mesh = mesh;
            v.tried = true;
            if (v.tris == before && v.holes == holes && rays->UpdateMesh(mesh, cornerScratch_.data(), triScratch_.data(), v.tris)) {
                ++rl_.meshUpdates;
                continue;
            }
            rays->RemoveMesh(mesh);
            --rl_.meshes;
            v = RayVariant();
        }
    }
    RayVariant& v = m.ray[variant];
    if (v.tried) return v.mesh != 0 || v.tris == 0;
    v.tried = true;
    FillMesh(m, variant, v, cornerScratch_, triScratch_);
    if (v.tris == 0) return true;
    v.mesh = rays->AddMesh(cornerScratch_.data(), triScratch_.data(), v.tris, v.holes);
    if (!v.mesh) return false;
    ++rl_.meshes;
    rl_.meshTris += v.tris;
    return true;
}

// ---- glows: the parts of a model that light what is around them --------------------------------

// Finds them: triangles of a lamp's material that hang together are one light, at their middle.
// A model with very many (a tower's lit windows) has neighbouring ones taken together.
void SceneView::MakeGlows(ModelData& m) {
    m.glows.clear();
    m.glowsLook = look_;
    std::vector<uint32_t> lit;
    for (uint32_t i = 0; i < m.tris.size(); ++i) {
        const uint16_t mat = m.tris[i].material;
        if (mat < materials_.size() && materials_[mat].lamp && !materials_[mat].seeThrough) lit.push_back(i);
    }
    if (lit.empty()) return;

    // triangles that share a corner, a material and their on/off bits belong together
    std::vector<uint32_t> group(lit.size());
    for (uint32_t i = 0; i < lit.size(); ++i) group[i] = i;
    auto find = [&](uint32_t a) {
        while (group[a] != a) a = group[a] = group[group[a]];
        return a;
    };
    std::unordered_map<uint64_t, uint32_t> byPoint;   // point, material and bits -> one triangle with it
    for (uint32_t i = 0; i < lit.size(); ++i) {
        const rec::Tri& t = m.tris[lit[i]];
        for (int k = 0; k < 3; ++k) {
            const uint64_t key = (uint64_t)t.p[k] | (uint64_t)t.material << 32 | (uint64_t)(t.faceFlags & 0x14) << 48;
            auto it = byPoint.find(key);
            if (it == byPoint.end()) byPoint[key] = i;
            else group[find(i)] = find(it->second);
        }
    }

    struct Part {
        uint16_t material, switches;
        double at[3], normal[3], area;
        float size;
    };
    std::vector<Part> parts;
    std::unordered_map<uint32_t, uint32_t> partOf;
    for (uint32_t i = 0; i < lit.size(); ++i) {
        const rec::Tri& t = m.tris[lit[i]];
        const float* a = &m.points[(size_t)t.p[0] * 3];
        const float* b = &m.points[(size_t)t.p[1] * 3];
        const float* c = &m.points[(size_t)t.p[2] * 3];
        const float ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, ac[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3];
        Cross3(ab, ac, n);
        const double area = 0.5 * std::sqrt((double)n[0] * n[0] + (double)n[1] * n[1] + (double)n[2] * n[2]);
        if (area <= 0.0) continue;
        const uint32_t root = find(i);
        auto it = partOf.find(root);
        if (it == partOf.end()) {
            partOf[root] = (uint32_t)parts.size();
            Part p = {};
            p.material = t.material;
            p.switches = t.faceFlags & 0x14;
            parts.push_back(p);
            it = partOf.find(root);
        }
        Part& p = parts[it->second];
        for (int j = 0; j < 3; ++j) {
            p.at[j] += area * (a[j] + b[j] + c[j]) / 3.0;
            // the direction it shines in: the game's own for the face, which points out of the model
            p.normal[j] += area * t.faceNormal[j];
        }
        p.area += area;
    }
    for (Part& p : parts)
        for (int j = 0; j < 3; ++j) p.at[j] /= p.area;
    // how far each reaches from its middle
    for (uint32_t i = 0; i < lit.size(); ++i) {
        auto it = partOf.find(find(i));
        if (it == partOf.end()) continue;
        Part& p = parts[it->second];
        const rec::Tri& t = m.tris[lit[i]];
        for (int k = 0; k < 3; ++k) {
            const float* q = &m.points[(size_t)t.p[k] * 3];
            const double d = std::sqrt((q[0] - p.at[0]) * (q[0] - p.at[0]) + (q[1] - p.at[1]) * (q[1] - p.at[1]) + (q[2] - p.at[2]) * (q[2] - p.at[2]));
            p.size = std::max(p.size, (float)d);
        }
    }
    // too many: the two nearest of one kind become one, until few enough are left
    while ((int)parts.size() > kMaxGlowsPerModel) {
        size_t bestA = 0, bestB = 0;
        double best = 1e300;
        for (size_t a = 0; a < parts.size(); ++a) {
            for (size_t b = a + 1; b < parts.size(); ++b) {
                if (parts[a].switches != parts[b].switches) continue;
                double d = 0;
                for (int j = 0; j < 3; ++j) d += (parts[a].at[j] - parts[b].at[j]) * (parts[a].at[j] - parts[b].at[j]);
                if (parts[a].material != parts[b].material) d *= 4.0;   // rather its own kind
                if (d < best) {
                    best = d;
                    bestA = a;
                    bestB = b;
                }
            }
        }
        if (best >= 1e300) break;
        Part& a = parts[bestA];
        const Part b = parts[bestB];
        const double apart = std::sqrt(std::max(0.0, best / (a.material != b.material ? 4.0 : 1.0)));
        const double whole = a.area + b.area;
        for (int j = 0; j < 3; ++j) {
            a.at[j] = (a.at[j] * a.area + b.at[j] * b.area) / whole;
            a.normal[j] += b.normal[j];
        }
        a.size = (float)(apart * 0.5 + std::max(a.size, b.size));
        if (b.area > a.area) a.material = b.material;
        a.area = whole;
        parts.erase(parts.begin() + (ptrdiff_t)bestB);
    }
    for (const Part& p : parts) {
        Glow g;
        g.material = p.material;
        g.switches = p.switches;
        g.size = std::max(p.size, 20.0f);
        // a flat lamp shines to one side: the light sits a little in front of it, so that the
        // wall it is on is not in its own way
        const double nl = std::sqrt(p.normal[0] * p.normal[0] + p.normal[1] * p.normal[1] + p.normal[2] * p.normal[2]);
        const double flatness = p.area > 0.0 ? nl / p.area : 0.0;   // 1 = all faces one way, 0 = all round
        for (int j = 0; j < 3; ++j) g.at[j] = (float)(p.at[j] + (flatness > 0.5 ? p.normal[j] / nl * (0.25 * g.size + 6.0) : 0.0));
        g.share = (float)std::clamp(p.area / (kPi * (double)g.size * g.size), 0.02, 1.0);
        m.glows.push_back(g);
    }
}

// This frame's lights from one placed model.
void SceneView::AddGlows(const ModelData& m, unsigned placeFlags, const float* toScene, float reach) {
    for (const Glow& g : m.glows) {
        if (((g.switches & 4) && !(placeFlags & rec::kPlaceShow4)) || ((g.switches & 0x10) && !(placeFlags & rec::kPlaceShow10))) continue;
        if (g.material >= materials_.size()) continue;
        const Material& mat = materials_[g.material];
        if (mat.glow <= 0.0f) continue;
        // its colour: the material's own, or the average of the texture the game draws it with
        uint32_t rgb = mat.rgb;
        if (mat.texture) SkinColour(mat.texture, &rgb);
        if (!rgb) rgb = 0x808080;
        RayLight l;
        const float strength = mat.glow * kGlowStrength * g.share;
        l.colour[0] = Linear(((rgb >> 16) & 0xFF) / 255.0f) * strength;
        l.colour[1] = Linear(((rgb >> 8) & 0xFF) / 255.0f) * strength;
        l.colour[2] = Linear((rgb & 0xFF) / 255.0f) * strength;
        const float brightest = std::max({l.colour[0], l.colour[1], l.colour[2]});
        if (brightest < kFaintLight) continue;
        ToScene(toScene, g.at, l.pos);
        l.size = g.size;
        l.range = std::clamp(g.size * std::sqrt(brightest / kFaintLight), g.size * 4.0f, kMaxLightReach);
        const float away = std::sqrt(l.pos[0] * l.pos[0] + l.pos[1] * l.pos[1] + l.pos[2] * l.pos[2]);
        if (away > reach + l.range) continue;   // lights nothing that can be seen
        lights_.push_back(l);
    }
}

// ---- a frame -----------------------------------------------------------------------------------

// The sun and the sky for a view: the game has a clock and a measure of daylight (0 at night
// and indoors), and the colour of its haze, which is the colour of its sky.
void SceneView::SunAndSky(const rec::View& v, RayFrame& f) const {
    const float day = std::clamp(v.daylight / 16383.0f, 0.0f, 1.0f);
    const float hours = (float)(v.timeOfDay * 24.0 / 268435456.0);
    // up in the east at four, down in the west at ten in the evening (when the game's daylight
    // comes and goes), leaning over to one side on the way
    const float along = std::clamp((hours - 4.0f) / 18.0f, 0.03f, 0.97f) * kPi;
    const float lean = 0.55f;
    f.sunDir[0] = std::cos(along);
    f.sunDir[1] = std::sin(along) * std::cos(lean);
    f.sunDir[2] = std::sin(along) * std::sin(lean);
    const float len = std::sqrt(f.sunDir[0] * f.sunDir[0] + f.sunDir[1] * f.sunDir[1] + f.sunDir[2] * f.sunDir[2]);
    for (float& c : f.sunDir) c /= len;
    f.sunSize = kSunWidth;

    float haze[3], shown[3];
    for (int i = 0; i < 3; ++i) {
        shown[i] = std::clamp(v.fogColour[i] / 16384.0f, 0.0f, 1.0f);
        haze[i] = Linear(shown[i]);
    }
    const float top = std::max({shown[0], shown[1], shown[2], 1e-6f});
    const float grey = 0.2126f * haze[0] + 0.7152f * haze[1] + 0.0722f * haze[2];
    for (int i = 0; i < 3; ++i) {
        // the sun through the haze: white gone part of the way to the haze's hue, as the eye sees the two mixed
        f.sunColour[i] = Linear(1.0f + (shown[i] / top - 1.0f) * kSunWarmth) * kSunStrength * day;
        f.skyColour[i] = (haze[i] + (grey - haze[i]) * kSkyGrey) * kSkyStrength;
        f.ambient[i] = kAmbient[i];
    }
    f.skyBelow = kSkyBelow;
    f.skyFill = 0.0f;   // the caller says whether this is out of doors
    f.skyReach = std::min(v.farZ * 2.0f, 4.0e6f);
    f.glowStrength = kGlowStrength;
}

// The air for a view: clouds as a volume in place of the game's flat layers, and haze that
// catches light. Both only for the picture out in the craters; lamps glow in the air indoors too.
void SceneView::Air(const rec::View& v, bool world, int cloudSteps, int cloudSunSteps, int hazeSteps, RayFrame& f) const {
    f.airDivide = 2;
    f.cloudSteps = f.hazeSteps = 0;
    if (light_.haze == 1) {
        f.hazeSteps = light_.hazeSteps >= 0 ? light_.hazeSteps : hazeSteps;
        f.hazeCatch = world ? kHazeCatch : 0.0f;
        f.hazeReach = world && modelFog_ ? std::max((float)v.fogEnd, 1.0f) : 400000.0f;
        // (a hangar's air is clear: its lamps have a fainter glow than those out in the haze)
        f.lampHalo = world ? kLampHalo : kLampHalo * kLampHaloIndoors;
        f.lampReach = kLampReach;
        f.lampNear = kLampNear;
        // the sun's light in the air: the sun's colour, gone part of the way to the haze's own hue
        float shown[3], top = 1e-6f;
        for (int i = 0; i < 3; ++i) {
            shown[i] = Linear(std::clamp(v.fogColour[i] / 16384.0f, 0.0f, 1.0f));
            top = std::max(top, shown[i]);
        }
        for (int i = 0; i < 3; ++i) f.hazeSun[i] = f.sunColour[i] / kSunStrength * kHazeSunShown * (1.0f + (shown[i] / top - 1.0f) * kHazeHue);
    }
    // (3: the settings leave it to the game's own option, which the view carries)
    if (!(light_.clouds == 1 || (light_.clouds == 3 && v.cloudsOn)) || !world) return;
    const float base = (float)v.cloudHeight[0], gap = (float)(v.cloudHeight[1] - v.cloudHeight[0]);
    if (!(base > 0.0f && gap > 0.0f)) return;   // (a recording from before the layers' heights were sent)
    f.cloudSteps = light_.cloudSteps >= 0 ? light_.cloudSteps : cloudSteps;
    f.cloudSunSteps = cloudSunSteps;
    f.cloudBase = base - (float)v.camPos[1];
    f.cloudTop = f.cloudBase + gap * kCloudThick;
    f.cloudCover = kCloudCover;
    f.cloudDim = kCloudDim;
    f.cloudPattern = (float)kCloudPattern;
    f.cloudShade = kCloudShade;
    // where the eye is in the pattern, which drifts with the game's clock
    // (by the game's own clock, as the game's layers do; a recording from before that clock was
    // sent has the time of day only, and the clock is worked out from it)
    const double ticks = haveGameClock_ ? (double)(gameClock_ % 40000) : ((double)v.day * 268435456.0 + (double)v.timeOfDay) / kClockPerTick;
    const double drift = ticks * kCloudDrift;
    const auto wrapped = [](double x) {
        const double r = std::fmod(x, kCloudPattern);
        return (float)(r < 0.0 ? r + kCloudPattern : r);
    };
    f.cloudAt[0] = wrapped((double)v.camPos[0] - drift);
    f.cloudAt[1] = wrapped((double)v.camPos[1]);
    f.cloudAt[2] = wrapped((double)v.camPos[2] - drift);
    // their colours, as the screen shows them, against the game's sky (its haze colour)
    float sky[3];
    for (int i = 0; i < 3; ++i) sky[i] = Linear(std::clamp(v.fogColour[i] / 16384.0f, 0.0f, 1.0f));
    const float grey = 0.2126f * sky[0] + 0.7152f * sky[1] + 0.0722f * sky[2];
    for (int i = 0; i < 3; ++i) {
        f.cloudSun[i] = f.sunColour[i] / kSunStrength * kCloudSunShown * grey;
        // (a cloud is white: it takes the sky's colour, but less deeply than the haze has it)
        f.cloudSky[i] = std::max((sky[i] + (grey - sky[i]) * kCloudSkyGrey) * kCloudSkyShown, kCloudNight);
    }
}

// Traces the captured scene as seen through one of this frame's views, into the 3D view. False
// when that did not happen, and the game's own triangles are to be drawn as ever.
bool SceneView::Relight(Backend* be, int viewIndex) {
    RayScene* rays = be->Rays();
    if (!rays) return false;
    const rec::View& v = views_[viewIndex];

    for (uint32_t mesh : deadMeshes_) {
        rays->RemoveMesh(mesh);
        --rl_.meshes;
    }
    deadMeshes_.clear();

    instances_.clear();
    lights_.clear();
    const float reach = v.farZ;
    bool world = false, cabin = false;
    std::unordered_set<uint32_t> placed;
    for (PlaceData& pl : places_) {
        if (pl.view != viewIndex || !pl.model || pl.p.kind == rec::kPlaceShadow) continue;
        ModelData& m = const_cast<ModelData&>(*pl.model);   // ours; only the placement's view of it is const
        const unsigned variant = ((pl.p.flags & rec::kPlaceShow4) ? 1u : 0u) | ((pl.p.flags & rec::kPlaceShow10) ? 2u : 0u);
        if (pl.p.kind == rec::kPlaceFixed) world = true;
        if (pl.p.object) placed.insert(pl.p.object);
        if (!EnsureMesh(rays, m, variant)) continue;   // it stays the game's own
        pl.traced = true;
        RayInstance inst = {};
        inst.mesh = m.ray[variant].mesh;
        inst.mask = kRaySeen | kRayShadows;
        // the model's space to the view's (the placement), and on to the scene's (the camera's turn undone)
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) inst.m[j * 4 + k] = v.cam[j] * pl.p.m[k * 3] + v.cam[3 + j] * pl.p.m[k * 3 + 1] + v.cam[6 + j] * pl.p.m[k * 3 + 2];
            inst.m[j * 4 + 3] = v.cam[j] * pl.p.pos[0] + v.cam[3 + j] * pl.p.pos[1] + v.cam[6 + j] * pl.p.pos[2];
        }
        if (light_.viewPitch != 0.0f && pl.p.kind == rec::kPlaceModel && m.head.radius < 400000.0f) {
            // (looking at the sky in a replay: not through the roof of whatever the eye sits in)
            const float reachOut = m.head.radius + 5000.0f;
            if (inst.m[3] * inst.m[3] + inst.m[7] * inst.m[7] + inst.m[11] * inst.m[11] < reachOut * reachOut) inst.mask &= ~(uint32_t)kRaySeen;
        }
        if (pl.p.kind == rec::kPlaceModel && m.head.radius < kCabinRadius) {
            // the eye (the scene's origin) in the model's own space: inside its box?
            bool inside = true;
            for (int k = 0; k < 3; ++k) {
                const float eye = -(inst.m[k] * inst.m[3] + inst.m[4 + k] * inst.m[7] + inst.m[8 + k] * inst.m[11]);
                inside = inside && eye >= m.head.boxMin[k] - kCabinMargin && eye <= m.head.boxMax[k] + kCabinMargin;
            }
            if (inside) {
                inst.mask |= kRayCabin;
                if (!cabin) ++rl_.cabin;
                cabin = true;
                if (m.head.radius > cabinRadius_) {
                    cabinRadius_ = m.head.radius;
                    rl_.cabinName = m.head.name;
                }
            }
        }
        if (m.glowsLook != look_) MakeGlows(m);
        AddGlows(m, pl.p.flags, inst.m, reach);
        if (inst.mesh) instances_.push_back(inst);
    }
    if (instances_.empty()) return false;
    const size_t seen = instances_.size();

    // The world's fixed things the game did not place in this frame (behind the eye, or too far
    // for it to bother): not seen, but in the way of light all the same, and their lamps shine.
    if (world) {
        for (const rec::WorldObject& o : worldList_) {
            if ((o.flags & rec::kObjectHidden) || placed.count(o.object)) continue;
            auto it = models_.find(o.model);
            if (it == models_.end()) continue;
            ModelData& m = it->second;
            if (!EnsureMesh(rays, m, 3)) continue;
            RayInstance inst = {};
            inst.mesh = m.ray[3].mesh;
            inst.mask = kRayShadows;
            float r[9];
            // where its axes point in the world (as in scene_view.cpp's ObjectAxes)
            {
                static const float ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
                memcpy(r, ident, sizeof(ident));
                if (!(o.flags & rec::kObjectSquare)) {
                    const float a = (float)((uint16_t)o.yaw & ~15u) * 2.0f * kPi / 65536.0f;
                    const float s = std::sin(a), c = std::cos(a);
                    r[0] = c;
                    r[2] = -s;
                    r[6] = s;
                    r[8] = c;
                    if (o.pitch) {
                        const float b = (float)((uint16_t)o.pitch & ~15u) * 2.0f * kPi / 65536.0f;
                        const float sp = std::sin(b), cp = std::cos(b);
                        float row1[3], row2[3];
                        for (int i = 0; i < 3; ++i) {
                            row1[i] = cp * r[3 + i] - sp * r[6 + i];
                            row2[i] = sp * r[3 + i] + cp * r[6 + i];
                        }
                        memcpy(r + 3, row1, sizeof(row1));
                        memcpy(r + 6, row2, sizeof(row2));
                    }
                }
            }
            for (int j = 0; j < 3; ++j) {
                for (int k = 0; k < 3; ++k) inst.m[j * 4 + k] = r[k * 3 + j];
                inst.m[j * 4 + 3] = (float)((double)o.pos[j] - (double)v.camPos[j]);
            }
            if (m.glowsLook != look_) MakeGlows(m);
            AddGlows(m, rec::kPlaceShow4 | rec::kPlaceShow10, inst.m, reach);
            if (inst.mesh) instances_.push_back(inst);
        }
    }

    // the game's own lights of this frame
    size_t fromGame = 0;
    for (const GameLight& g : gameLights_) {
        if (g.source == kCraterLights || g.source == kTargetViewLightA || g.source == kTargetViewLightB) continue;
        const rec::View* from = nullptr;
        for (const rec::View& w : views_)
            if (w.id == g.view) from = &w;
        if (!from) continue;
        RayLight l;
        for (int j = 0; j < 3; ++j) {
            l.pos[j] = from->cam[j] * g.pos[0] + from->cam[3 + j] * g.pos[1] + from->cam[6 + j] * g.pos[2] + (float)((double)from->camPos[j] - (double)v.camPos[j]);
            l.colour[j] = LinearLight(std::clamp(g.colour[j], 0.0f, 4.0f)) * kGameLightStrength;
        }
        l.range = std::clamp(g.radius, 100.0f, 8.0e6f);
        l.size = std::max(l.range * kGameLightSize, 30.0f);
        lights_.push_back(l);
        ++fromGame;
    }
    if (lights_.size() > kMaxLights) {
        // more than the renderer takes: those that matter most here, by how bright they are at the eye
        auto weight = [](const RayLight& l) {
            const float d2 = l.pos[0] * l.pos[0] + l.pos[1] * l.pos[1] + l.pos[2] * l.pos[2];
            return std::max({l.colour[0], l.colour[1], l.colour[2]}) * l.size * l.size / (d2 + l.size * l.size);
        };
        std::partial_sort(lights_.begin(), lights_.begin() + (ptrdiff_t)kMaxLights, lights_.end(), [&](const RayLight& a, const RayLight& b) { return weight(a) > weight(b); });
        lights_.resize(kMaxLights);
    }

    if (materialsDirty_) {
        rayMaterials_.assign(std::max<size_t>(materials_.size(), 1), RayMaterial());
        for (size_t i = 0; i < materials_.size(); ++i) {
            const Material& m = materials_[i];
            RayMaterial& out = rayMaterials_[i];
            const uint32_t rgb = m.rgb ? m.rgb : 0x808080u;
            out.base[0] = ((rgb >> 16) & 0xFF) / 255.0f;
            out.base[1] = ((rgb >> 8) & 0xFF) / 255.0f;
            out.base[2] = (rgb & 0xFF) / 255.0f;
            out.glow = m.glow;
            out.rough = m.rough;
            out.metal = m.metal;
            out.skin = m.texture < kMaxSkins ? m.texture : 0;
            out.flags = m.cutout ? kRayCutout : 0;
            if (m.detailRepeat > 0.0f) {
                out.detail[0] = m.detail[0] < kMaxSkins ? m.detail[0] : 0;
                out.detail[1] = m.detail[1] < kMaxSkins ? m.detail[1] : 0;
                out.detailRepeat = m.detailRepeat;
            }
        }
        rays->SetMaterials(rayMaterials_.data(), (uint32_t)rayMaterials_.size());
        materialsDirty_ = false;
    }
    if (skinsDirty_) {
        raySkins_.assign(std::max<size_t>(skins_.size(), 1), RaySkin());
        for (size_t i = 0; i < skins_.size(); ++i) {
            raySkins_[i].texture = skins_[i].sheet;
            memcpy(raySkins_[i].offset, skins_[i].offset, sizeof(raySkins_[i].offset));
            memcpy(raySkins_[i].scale, skins_[i].scale, sizeof(raySkins_[i].scale));
        }
        rays->SetSkins(raySkins_.data(), (uint32_t)raySkins_.size());
        skinsDirty_ = false;
    }

    RayFrame f = {};
    memcpy(f.right, v.cam, 12);
    memcpy(f.up, v.cam + 3, 12);
    memcpy(f.forward, v.cam + 6, 12);
    if (light_.viewPitch != 0.0f) {
        // (for looking at the sky in a replay: the eye tilted up. The game placed only what its own view shows.)
        const float a = light_.viewPitch * kPi / 180.0f, c = std::cos(a), s = std::sin(a);
        for (int i = 0; i < 3; ++i) {
            const float up = f.up[i], ahead = f.forward[i];
            f.up[i] = up * c - ahead * s;
            f.forward[i] = ahead * c + up * s;
        }
    }
    f.scaleX = v.scaleX;
    f.scaleY = v.scaleY;
    f.centreX = v.centreX;
    f.centreY = v.centreY;
    f.nearZ = std::max(v.nearZ, 1.0f);
    f.farZ = v.farZ;
    f.depthBias = v.depthBias;
    f.depthScale = v.depthScale;
    SunAndSky(v, f);
    if (world) {   // out in the craters (a hangar is a scene of its own, with no sky)
        f.skyFill = kSkyFill;
    } else {
        memcpy(f.skyColour, kIndoorLight, sizeof(kIndoorLight));
        f.skyReach = kIndoorReach;
        f.skyBelow = kIndoorBelow;
        f.skyFill = kIndoorFill;
    }
    {
        // The cockpit around the eye gets more light: what comes in through its windows, which
        // the renderer measures as how bright the view is (so it is dim in a tunnel and in an
        // airlock, under whatever sky). Here only its colour, that of the light outside.
        float c[3], most = 0.0f;
        for (int i = 0; i < 3; ++i) {
            c[i] = world ? 0.5f * f.sunColour[i] + f.skyColour[i] : f.skyColour[i];
            most = std::max(most, c[i]);
        }
        const float grey = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
        for (int i = 0; i < 3; ++i) f.cabinLight[i] = kCabinFill * (most > 0.0f && grey > 0.0f ? c[i] / grey : 1.0f);
    }
    for (int i = 0; i < 3; ++i) f.fogColour[i] = std::clamp(v.fogColour[i] / 16384.0f, 0.0f, 1.0f);
    f.fogStart = modelFog_ ? (float)v.fogStart : 1.0e30f;
    f.fogEnd = modelFog_ ? std::max((float)v.fogEnd, (float)v.fogStart + 1.0f) : 2.0e30f;
    f.exposure = light_.exposure;
    const double now = Seconds();
    f.seconds = fixedStep_ > 0.0f ? fixedStep_ : (lastTraceAt_ > 0.0 ? (float)std::min(now - lastTraceAt_, 1.0) : 1.0f);
    lastTraceAt_ = now;
    f.show = light_.lightingView;
    const Quality& q = kQuality[std::clamp(light_.lightingQuality, 0, 3)];
    f.sunRays = light_.shadowRays >= 0 ? light_.shadowRays : q.sunRays;
    f.skyRays = light_.skyRays >= 0 ? light_.skyRays : q.skyRays;
    f.pixelRays = light_.lightingRays > 0 ? light_.lightingRays : q.pixelRays;
    f.bounceRays = light_.bounceRays >= 0 ? light_.bounceRays : q.bounceRays;
    f.mirrorRays = light_.mirrorRays >= 0 ? light_.mirrorRays : q.mirrorRays;
    f.bounceDivide = light_.bounceDivide > 0 ? light_.bounceDivide : q.divide;
    f.smoothPasses = light_.smoothPasses >= 0 ? light_.smoothPasses : q.smooth;
    f.bounceStrength = kBounceStrength;
    f.bounceReach = std::min(v.farZ * 2.0f, 4.0e6f);
    f.bounceFill = world ? kBounceFill : kIndoorBounceFill;
    f.bounceSky = world ? 1.0f : kIndoorBounced;
    f.lampGlow = kLampGlow;
    f.outdoors = world;
    Air(v, world, q.cloudSteps, q.cloudSunSteps, q.hazeSteps, f);
    if (!qualitySaid_) {
        qualitySaid_ = true;
        LOGI("lighting: quality %s: %d ray(s) through each pixel, %d toward the sun, %d into the sky; bounced light %d, reflections %d, in a picture 1/%d of the screen's each way, smoothed %d times",
             q.name, f.pixelRays, f.sunRays, f.skyRays, f.bounceRays, f.mirrorRays, f.bounceDivide, f.smoothPasses);
        LOGI("lighting: clouds %s, haze %s", light_.clouds == 1 ? "volumetric" : light_.clouds == 2 ? "off" : light_.clouds == 3 ? "volumetric where the game has its clouds on" : "the game's own",
             light_.haze ? "volumetric" : "the game's own");
    }
    if (world && f.cloudSteps > 0 && !airSaid_) {
        airSaid_ = true;
        LOGI("lighting: a cloud volume from %.0f to %.0f units up, %d samples along each pixel's ray and %d toward the sun from each; the haze %d samples",
             (double)(f.cloudBase + v.camPos[1]), (double)(f.cloudTop + v.camPos[1]), f.cloudSteps, f.cloudSunSteps, f.hazeSteps);
    }
    f.number = frameNumber_++;
    f.flipFront = false;
    if (lastTracedFrame_ + 1 == st_.frames) {
        f.history = true;
        memcpy(f.prevRight, lastTraced_.cam, 12);
        memcpy(f.prevUp, lastTraced_.cam + 3, 12);
        memcpy(f.prevForward, lastTraced_.cam + 6, 12);
        f.prevScaleX = lastTraced_.scaleX;
        f.prevScaleY = lastTraced_.scaleY;
        for (int j = 0; j < 3; ++j) f.moved[j] = (float)((double)v.camPos[j] - (double)lastTraced_.camPos[j]);
    }
    lastTraced_ = v;
    memcpy(lastTraced_.cam + 3, f.up, 12);
    memcpy(lastTraced_.cam + 6, f.forward, 12);
    lastTracedFrame_ = st_.frames;

    if (!rays->Trace(f, instances_.data(), (uint32_t)instances_.size(), lights_.empty() ? nullptr : lights_.data(), (uint32_t)lights_.size())) {
        for (PlaceData& pl : places_) pl.traced = false;
        return false;
    }
    cloudsDrawn_ = rays->RayCounts().cloudsDrawn;
    ++rl_.frames;
    rl_.instances += seen;
    rl_.shadowOnly += instances_.size() - seen;
    rl_.lights += lights_.size();
    rl_.gameLights += fromGame;
    rl_.maxLights = std::max(rl_.maxLights, (unsigned)lights_.size());
    rl_.maxInstances = std::max(rl_.maxInstances, (unsigned)instances_.size());
    return true;
}

void SceneView::ReportRelight() {
    if (!relightAsked_) return;
    if (!rl_.frames) {
        LOGI("lighting: ray traced was asked for, but no frame was traced (%llu tries failed; %llu draws were in a view the game tints itself)", rl_.failed, rl_.tinted);
        return;
    }
    const double n = (double)rl_.frames;
    unsigned lamps = 0, glass = 0, shining = 0;
    std::string glassNames;
    for (const Material& m : materials_) {
        if (m.lamp && m.emissive > 0.0f) ++lamps;
        if (m.seeThrough) {
            ++glass;
            if (glassNames.size() < 400) glassNames += std::string(" ") + m.name;
        }
        if (m.glow > 0.0f) ++shining;
    }
    LOGI("lighting: glass:%s", glassNames.c_str());
    // For whoever tunes the table: every material the game has, with what the table made of it.
    if (rules_.size() > std::size(kBuiltIn) || LogLevelNow() >= LOG_DEBUG) {
        std::string line;
        unsigned onLine = 0;
        for (const Material& m : materials_) {
            if (!m.name[0]) continue;
            char one[64];
            snprintf(one, sizeof(one), "  %s = %.2g, %.2g, %.2g", m.name, m.rough, m.metal, m.shine);
            line += one;
            if (++onLine == 6) {
                LOGI("lighting: materials (roughness, metal, glow):%s", line.c_str());
                line.clear();
                onLine = 0;
            }
        }
        if (onLine) LOGI("lighting: materials (roughness, metal, glow):%s", line.c_str());
    }
    unsigned sheets = 0, placed = 0;
    for (const SkinData& k : skins_) {
        if (k.sheet) ++sheets;
        if (k.scale[0] != 1.0f || k.scale[1] != 1.0f || k.offset[0] != 0.0f || k.offset[1] != 0.0f) ++placed;
    }
    LOGI("lighting: of the game's textures %u were drawn with; the game said of %u where in their sheet they lie (%llu times in all)%s", sheets, placed, rl_.skins,
         rl_.skins ? "" : ": this recording does not say, so textures show wrongly");
    for (const auto& s : lightSources_) LOGI("lighting: %llu of the game's lights were added from %08X%s", s.second, s.first, s.first == kCraterLights ? " (daylight over the craters: not used)" : s.first == kTargetViewLightA || s.first == kTargetViewLightB ? " (the target view's own: not used)" : "");
    LOGI("lighting: %llu frames ray traced; in an average one %.0f models seen and %.0f more only in the way of light, %.1f lights (%.1f of them the game's own; at most %u), at most %u models",
         rl_.frames, rl_.instances / n, rl_.shadowOnly / n, rl_.lights / n, rl_.gameLights / n, rl_.maxLights, rl_.maxInstances);
    if (rl_.cabin) LOGI("lighting: in %llu frames the eye sat inside a craft ('%s')", rl_.cabin, rl_.cabinName.c_str());
    LOGI("lighting: %llu meshes made for the rays (%llu triangles), %llu changed in place; materials: %u shine, %u of them light what is around them, %u are glass and left to the game",
         rl_.meshes, rl_.meshTris, rl_.meshUpdates, shining, lamps, glass);
    LOGI("lighting: of the game's draws of placed models %llu were left out (the rays draw them), %llu were glass and drawn over the picture, %llu belonged to models placed too late for it; %llu in a second view; %llu in a view the game tints itself; %llu frames could not be traced",
         rl_.dropped, rl_.passedGlass, rl_.passedLate, rl_.otherViews, rl_.tinted, rl_.failed);
}

}  // namespace hw::render
