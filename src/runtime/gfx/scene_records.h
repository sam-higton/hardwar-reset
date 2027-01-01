#pragma once
// The scene, as read out of the running game (src/runtime/scene) and sent along the render
// stream (Op::Scene) beside the game's own finished triangles.
//
// The game hands Direct3D triangles that are already lit, clipped and flattened to the screen.
// These records say what they were before that: which models there are, where each one stands,
// through which camera it is seen, and which of the triangles that follow belong to which model.
//
// Plain data with the same layout in the 32-bit game and the 64-bit render helper.
//
// Order within a frame:
//   View            whenever the camera or its projection is not the one last sent
//   Materials       the game's table of materials, when it has changed
//   Model           a model the helper has not been given yet (or that has changed)
//   Place           the game starts drawing a model: which, where, seen through which View
//   Points          the game's own result for that Place: every corner in view space and, where
//                   the game worked it out, on the screen (for checking; [debug] scene_check)
//   World           every now and then: the fixed things of the world, seen or not
//   Light           one of the lights the game itself sets up for this frame (a shot, an explosion)
//   Skin            where one of the game's textures lies within the sheet it is packed into
//   Mark            the triangles from here on belong to this Place and face (or to none)
//   Air             the clock the game's cloud layers drift by, when it has moved on
// Place numbers count from 0 in every frame; a frame ends with the stream's Present.
#include <cstdint>

namespace hw::gfx::scene {

enum Kind : uint16_t {
    kView = 1,
    kMaterials = 2,
    kModel = 3,
    kPlace = 4,
    kPoints = 5,
    kWorld = 6,
    kMark = 7,
    kLight = 8,
    kSkin = 9,
    kAir = 10,
};

// What follows the stream's command header for Op::Scene; then `bytes` of the record.
struct SceneCmd {
    uint16_t kind;
    uint16_t reserved;
    uint32_t bytes;
};

// Game units throughout: the world is measured in whole numbers, a crater cell is 2^21 across.
// View space: +x right, +y up, +z away from the eye.
// A triangle is drawn from its front only. With its corners a, b, c in view space and
// n = (c - b) x (a - b), it shows when n.a <= 0, or when it is all but edge on (n.b < 0.01 with
// n and b at length 1).
//   view = cam * (world - camPos)            cam's rows are the eye's right, up and forward
//   screen x = centreX + scaleX * x / z      screen y = centreY + scaleY * y / z   (scaleY < 0)
//   depth handed to Direct3D = sqrt((z - depthBias) * depthScale), at most 0.9999
struct View {
    uint32_t id;                 // counts up through the run
    float cam[9];
    int32_t camPos[3];
    float scaleX, scaleY, centreX, centreY;
    float nearZ, farZ;
    float depthBias, depthScale;
    // as the game holds them at the time (see scene/game.h)
    int32_t fogColour[3];        // red, green, blue; 4000h = full
    int32_t fogStart, fogEnd;
    uint32_t timeOfDay;          // 0 .. 10000000h through a day
    uint32_t day;
    int32_t daylight;            // 0 (night) .. 3FFFh (day)
    int32_t viewMode;            // 0 normal; the nightscope and other tinted views are not 0
    int32_t cloudsOn;
    int32_t cloudHeight[4];      // the heights of the game's four flat cloud layers in the world
};
static_assert(sizeof(View) == 140, "View layout");

// The game's table of materials: `count` records of kMaterialBytes each follow, as the game
// holds them: +00 name (16 characters, padded with spaces), +38/+3C/+40 red, green, blue
// (0..255), +50 the game's texture number (0 = none).
const uint32_t kMaterialBytes = 0x80;
struct Materials {
    uint32_t count;
    uint32_t reserved;
};

// A model: then pointCount times float[3], then triCount times Tri.
struct Model {
    uint32_t id;                 // the game's handle for the shape
    char name[32];               // its file name; empty for the shapes built into the world file
    uint32_t pointCount, triCount, faceCount;
    float radius;
    float boxMin[3], boxMax[3];
    uint32_t reserved[2];
};
static_assert(sizeof(Model) == 84, "Model layout");

struct Tri {
    uint32_t p[3];               // corners, as indices into the points
    float normal[3][3];          // surface direction at each corner
    float uv[3][2];              // texture coordinate at each corner (when textured)
    float faceNormal[3];
    uint16_t material;           // index into the game's materials
    uint16_t flags;              // 1 textured, 2 smooth shaded (the game's own bits)
    uint16_t face;               // which of the game's faces it is part of (a four-sided face is two Tris)
    uint16_t faceFlags;
};
static_assert(sizeof(Tri) == 92, "Tri layout");

enum PlaceKind : uint16_t {
    kPlaceModel = 0,             // a model with a placement of its own
    kPlaceFixed = 1,             // a model that stands square in the world (terrain, buildings): drawn with the camera's own turn
    kPlaceShadow = 2,            // the game's flat shadow of a model, laid on the ground: no placement is given
};

// kPlaceWhole: the game draws this model's faces whole (a four-sided face as one piece) and
// tells front from back by the face's own direction (Tri::faceNormal) instead of its corners.
enum : uint16_t { kPlaceShow4 = 1, kPlaceShow10 = 2, kPlaceWhole = 4 };

// The game starts drawing a model:  view = p.x*m[0..2] + p.y*m[3..5] + p.z*m[6..8] + pos
struct Place {
    uint32_t index;              // counts from 0 in each frame
    uint32_t view;               // View::id
    uint32_t model;              // Model::id
    uint16_t kind;               // PlaceKind
    uint16_t flags;              // kPlaceShow4: the model's faces flagged 4 are drawn; kPlaceShow10: those flagged 10h; kPlaceWhole
    uint32_t object;             // the world's number for this thing when it is one of its fixed things, else 0
    float m[9];
    float pos[3];
};
static_assert(sizeof(Place) == 68, "Place layout");

// The game's own result for a Place: then `count` times GamePoint, in the order of the model's points.
struct Points {
    uint32_t place;
    uint32_t count;
};
struct GamePoint {
    float x, y, z;               // view space
    float sx, sy;                // on the screen, when flags has kPointOnScreen
    uint32_t flags;
};
const uint32_t kPointOnScreen = 0x100;

// The fixed things of the world, whether in view or not: then `count` times WorldObject.
struct World {
    uint32_t total;              // how many the world has
    uint32_t count;              // how many follow (those around the eye)
    int32_t cellShift;           // a cell of the world's grid is 1 << cellShift across
    int32_t cells[3];            // the grid's size in cells
    uint32_t reserved[2];
};
struct WorldObject {
    uint32_t object;             // the world's number for it
    uint32_t model;              // Model::id (the model itself may not have been sent: it is sent when in memory)
    int32_t pos[3];              // world position
    int16_t yaw;                 // turn about the upright axis, 10000h = a full turn (see SceneMath)
    int16_t pitch;
    uint32_t flags;              // the game's own; kObjectSquare: drawn without its turn
    uint32_t custom;             // not 0: the game draws it with a routine of its own, not as a plain model
};
const uint32_t kObjectSquare = 0x200;
const uint32_t kObjectHidden = 0x4800;

// The game's triangles from here on belong to this Place and this face of its model. With
// kNoPlace they belong to no model, and `face` says what else they are, where that is known.
const uint32_t kNoPlace = 0xFFFFFFFFu;
enum : uint32_t { kMarkNothing = 0, kMarkClouds = 1 };
struct Mark {
    uint32_t place;
    uint32_t face;
    uint32_t texture;            // the game's number for the texture they are painted with (0 = none, or not said)
};
const uint32_t kMarkBytesWithoutTexture = 8;   // as older recordings hold it

// Where one of the game's textures lives. The game packs its textures into sheets (the
// textures the renderer is handed); a model's texture coordinates run from 0 to 1 over the
// game's own texture, and   sheet coordinate = offset + scale * model coordinate.
// Sent when the game first paints with a texture, and again if the game moves it.
struct Skin {
    uint32_t texture;            // the game's number for it
    float offset[2];
    float scale[2];
};
static_assert(sizeof(Skin) == 20, "Skin layout");

// One of the game's own lights, as it adds it to its list for a frame: a point that lights
// what is around it (a shot, an explosion, lightning). The game has no sun: what it calls
// daylight are lights of this kind high above each crater, which are not sent.
struct Light {
    uint32_t view;               // View::id at the time
    float pos[3];                // in view space
    float radius;                // where its light ends
    float colour[3];             // red, green, blue; 1 = full
    uint32_t source;             // the place in the game's code that added it, which tells the kinds apart
    uint32_t reserved;
};
static_assert(sizeof(Light) == 40, "Light layout");

// The game's clock, which its cloud layers drift by: one tile of their texture (976000 units)
// along x and along z for every 40000 of it (00406C60).
struct Air {
    int32_t clock;
    uint32_t reserved[3];
};
static_assert(sizeof(Air) == 16, "Air layout");

}  // namespace hw::gfx::scene
