#pragma once
// The ray-traced picture: what a renderer that can trace rays is given in place of the game's
// own lit triangles, and what it is asked to do with it. Only the render helper's Vulkan
// renderer implements this (render/vk/vk_rays.cpp), on a graphics card with ray tracing;
// Backend::Rays() is null everywhere else.
//
// The scene is handed over in "scene space": the world's directions with the eye at the
// origin, in the game's units. (The world itself is tens of millions of units across, too many
// for the numbers a graphics card works with to stay exact near the eye.)
//
// Plain data; the layouts are the ones the shader reads (render/vk/shaders/relight_ps.hlsl).
#include <cstdint>

#include "gfx/backend.h"

namespace hw::gfx {

struct RayCorner {           // one corner of a triangle; three in a row make a triangle
    float p[3];              // in the mesh's own space
    float n[3];              // the surface's direction there
    float uv[2];
};
static_assert(sizeof(RayCorner) == 32, "RayCorner layout");

struct RayTriangle {
    uint32_t material;       // index into the materials
    uint32_t skin;           // which skin it wears: 0 = its material's own, kRayNoSkin = none whatever the material's
};
const uint32_t kRayNoSkin = 0xFFFFFFFFu;

// A skin: one of the game's textures, by the game's number for it. The game packs its textures
// into sheets, which are the textures the renderer holds; a model's texture coordinates run
// from 0 to 1 over the game's texture, and   sheet coordinate = offset + scale * coordinate.
struct RaySkin {
    TextureId texture;       // the sheet; 0 = not known yet (shown as a plain grey)
    uint32_t flags;
    float offset[2];
    float scale[2];
    float reserved[2];
};
static_assert(sizeof(RaySkin) == 32, "RaySkin layout");

enum : uint32_t {
    kRayCutout = 1,          // RayMaterial::flags: texels the game leaves out (alpha under a half) are holes
    kRayNoTexture = 2,       // show the material's colour, never a texture
};

struct RayMaterial {
    float base[3];           // its colour where it has no texture, 0..1 as the game holds it (for the screen, not linear)
    float glow;              // how strongly it shines by itself (0 = not at all)
    float rough;             // 0 mirror .. 1 dull
    float metal;             // 0 or 1, rarely between
    uint32_t skin;           // the skin its triangles wear unless they say otherwise; 0 = none
    uint32_t flags;
    // Fine grain, as the game lays it under some surfaces (crater walls, hangar floors): two
    // skins repeated detailRepeat times over the surface's own; the colour is then
    // 2 * (the two added) * the surface's own. 0 = none.
    uint32_t detail[2];
    float detailRepeat;
    uint32_t reserved;
};
static_assert(sizeof(RayMaterial) == 48, "RayMaterial layout");

enum : uint32_t {
    kRaySeen = 1,            // RayInstance::mask: the eye sees it
    kRayShadows = 2,         // it stands in the way of light
    kRayCabin = 4,           // the eye sits inside it (the player's own craft): it gets RayFrame::cabinLight too
};

struct RayInstance {
    uint32_t mesh;           // from AddMesh
    uint32_t mask;
    float m[12];             // scene = m[0..3] . (p, 1), m[4..7] . (p, 1), m[8..11] . (p, 1)
};

struct RayLight {            // something that shines from a point
    float pos[3];
    float range;             // where its light has faded to nothing
    float colour[3];         // its light at the distance `size`
    float size;              // its radius as a thing
};
static_assert(sizeof(RayLight) == 32, "RayLight layout");

// What to show: the picture, or one of the steps it is made of (for looking into it).
enum RayShow : int32_t {
    kRayPicture = 0,
    kRayColours = 1,         // the surfaces' own colours, unlit
    kRayDirections = 2,      // which way the surfaces face
    kRaySun = 3,             // where the sun reaches
    kRaySky = 4,             // how much of the sky each point sees
    kRayLamps = 5,           // the light of things that shine
    kRayLightOnly = 6,       // all the light, on the real surfaces
    kRayClay = 7,            // plain shading under one test light, as scene_view.cpp's own "clay" picture
    kRayBounced = 8,         // the light that arrives by way of other surfaces, alone, on a world of one grey
    kRayMirrored = 9,        // reflections alone
    kRayBouncedRaw = 10,     // the same two as the rays found them, before they are settled and smoothed
    kRayMirroredRaw = 11,
    kRayMirrors = 12,        // what the rays see: every surface a perfect mirror
    kRayClouds = 13,         // the cloud volume alone
    kRayHaze = 14,           // the light the air catches, alone
};

struct RayFrame {
    // the eye: its right, up and forward in scene space, and the game's projection (gfx/scene_records.h)
    float right[3], up[3], forward[3];
    float scaleX, scaleY, centreX, centreY;
    float nearZ, farZ, depthBias, depthScale;
    // the sun: the direction toward it, its light, and the tangent of half its width in the sky
    float sunDir[3], sunColour[3], sunSize;
    // the sky's light, how far a ray looks for something that hides the sky, and the share of
    // that light that also comes from below (haze and ground)
    float skyColour[3], skyReach, skyBelow;
    float skyFill;           // the share of the sky's light that reaches a point even where the sky is hidden from it
    float ambient[3];        // light that is everywhere
    float cabinLight[3];     // more light on what the eye sits inside (kRayCabin): what comes in through the canopy and off the pilot's side of things, none of which the scene has
    float glowStrength;      // how bright a material with glow 1 is
    // the game's haze, laid over the result: colour as the game has it for the screen
    float fogColour[3], fogStart, fogEnd;
    // exposure: 0 = worked out from how bright the picture is; else this factor
    float exposure;
    float seconds;           // time since the frame before, for how fast the exposure follows
    // The picture before this one, when there was one right before: its eye, and how far the eye
    // has moved since. What each point saw of the sun and the sky then is carried over, so that
    // soft shadows settle over several frames instead of showing as grain.
    bool history;
    float prevRight[3], prevUp[3], prevForward[3], prevScaleX, prevScaleY;
    float moved[3];
    // Light that reaches a surface by way of another, and reflections. With no rays for the
    // first, skyFill stands in for it; with none for the second, metals stay dull.
    int32_t bounceRays, mirrorRays;   // rays per pixel of their picture
    int32_t bounceDivide;    // that picture is this many times smaller each way than the screen's (1 or 2)
    int32_t smoothPasses;    // how often it is smoothed across, each time reaching twice as far
    float bounceStrength;    // how much of the bounced light counts
    float bounceReach;       // how far a bounced ray looks for a surface
    float bounceFill;        // skyFill, while bounced light is traced
    float bounceSky;         // the sky's light times this, while bounced light is traced
    float lampGlow;          // a material that shines at least this much is among the lights already
    bool outdoors;           // a ray that meets nothing sees the sky, and the game's haze lies between things
    // The air (relight_air_ps.hlsl). Clouds as a volume: a layer between two heights, filled
    // from a pattern that repeats; its colours are given as the screen shows them (linear), in
    // the measure of the game's haze colour, which is the colour of its sky.
    int32_t cloudSteps;      // samples through the clouds along each pixel's ray (0 = no clouds are drawn)
    int32_t cloudSunSteps;   // and from each of those toward the sun
    float cloudBase, cloudTop;   // the layer, as heights above the eye
    float cloudCover;        // how much of the sky they take up, 0 to 1
    float cloudDim;          // how fast the thickest cloud dims what is behind it, per unit of length
    float cloudAt[3];        // where the eye is in the pattern
    float cloudPattern;      // the pattern's size
    float cloudSun[3];       // a cloud in the sun's full light
    float cloudSky[3];       // a cloud in the sky's light alone
    float cloudShade;        // how much of the sun's light gets through the thickest cloud to the ground
    // Haze that catches light, on top of the game's haze by distance.
    int32_t hazeSteps;       // samples through the air along each pixel's ray (0 = the haze is the game's alone)
    float hazeCatch;         // how much of the sun's light the air catches, per unit of length
    float hazeReach;         // how far the air is followed
    float hazeSun[3];        // the sun's light as the air shows it (as the screen shows it, linear)
    float lampHalo;          // how bright the air right beside a lamp is, against the lamp (0 = lamps have no glow in the air)
    float lampReach;         // and how many of the lamp's own sizes that glow reaches
    float lampNear;          // a lamp nearer the eye than this has no glow; one four times as far has all of it
    int32_t airDivide;       // the air's picture is this many times smaller each way than the screen's
    int32_t show;            // RayShow
    int32_t sunRays, skyRays;   // rays per pixel toward the sun and into the sky (0 = nothing is in the way)
    int32_t pixelRays;       // rays through each pixel: 1, 2 or 4
    uint32_t number;         // counts the frames
    bool flipFront;          // a triangle's front is the other way round than the card takes it
};

class RayScene {
public:
    virtual ~RayScene() {}

    // A mesh: triCount triangles, three corners each. `holes`: some of its materials have holes
    // (kRayCutout). Returns its number, 0 when it could not be made.
    virtual uint32_t AddMesh(const RayCorner* corners, const RayTriangle* tris, uint32_t triCount, bool holes) = 0;
    // The same mesh with its corners moved (as many triangles as before).
    virtual bool UpdateMesh(uint32_t mesh, const RayCorner* corners, const RayTriangle* tris, uint32_t triCount) = 0;
    virtual void SetTriangleSkin(uint32_t mesh, uint32_t tri, uint32_t skin) = 0;
    virtual void RemoveMesh(uint32_t mesh) = 0;
    virtual void SetMaterials(const RayMaterial* materials, uint32_t count) = 0;
    // All the skins, by number (skins[0] is not used).
    virtual void SetSkins(const RaySkin* skins, uint32_t count) = 0;

    // Draws the scene into the 3D view at this point of the frame's drawing, colour and depth,
    // over what is there; what is drawn after it is tested against its depth. At most once a
    // frame. False when it did not happen (the caller then draws the game's own triangles).
    virtual bool Trace(const RayFrame& frame, const RayInstance* instances, uint32_t instanceCount, const RayLight* lights, uint32_t lightCount) = 0;

    // For the log: what the card was asked to do in the last Trace.
    struct Counts {
        uint32_t meshes = 0, triangles = 0, instances = 0, lights = 0;
        uint64_t structureBytes = 0;
        bool cloudsDrawn = false;   // the last Trace drew the cloud volume
    };
    virtual Counts RayCounts() const = 0;
};

}  // namespace hw::gfx
