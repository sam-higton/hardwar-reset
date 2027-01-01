#pragma once
// The scene as captured from the game (gfx/scene_records.h), on the helper's side: keeps the
// models, where they stand and the camera; checks the capture against what the game itself
// made of it; and can draw the captured scene itself in place of the game's triangles, as a
// debug picture. With the ray-traced lighting on (scene_relight.cpp) it hands the captured
// scene to a renderer that can trace rays, which then draws it in place of the game's triangles.
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "gfx/backend.h"
#include "gfx/ray_scene.h"
#include "gfx/scene_records.h"

namespace hw::render {

enum class SceneViewMode {
    Off,        // the game's own picture
    Clay,       // captured models drawn by the helper, plain, under one test light; the rest is the game's
    Textured,   // the same with the game's textures
    Outside,    // the captured world from above and behind the eye, with what the game did not draw
};

class SceneView {
public:
    void SetMode(SceneViewMode m) { mode_ = m; }
    // The lighting asked for (gfx::Settings::lighting and what goes with it), and the file of
    // materials' properties to read, if there is one.
    void SetLighting(const gfx::Settings& settings, const std::wstring& materialsFile);
    // A replay runs as fast as it can be drawn: what follows the clock (the exposure) then goes
    // by this many seconds a frame instead, so that a frame looks the same however fast it came.
    void SetFixedStep(float seconds) { fixedStep_ = seconds; }
    // A texture's pixels, as the game filled them in: its average colour is the colour of the
    // light a self-lit thing with that texture gives.
    void TextureFilled(gfx::TextureId id, const uint32_t* bgra, int width, int height);
    SceneViewMode mode() const { return mode_; }
    bool HidesOverlay() const { return mode_ == SceneViewMode::Outside; }
    bool any() const { return records_ > 0; }

    // One scene record from the stream. False when it makes no sense.
    bool Record(uint16_t kind, const uint8_t* data, uint32_t bytes);
    // One of the game's own draws. False when it is to be left out (the helper draws its model instead).
    bool GameDraw(gfx::Backend* be, const gfx::DrawState& state, const gfx::Vertex* v, int count);

private:
    bool GameDrawAsIs(gfx::Backend* be, const gfx::DrawState& state, const gfx::Vertex* v, int count);

public:
    void BeforePresent(gfx::Backend* be);
    void FrameDone();
    void Report();
    // Writes the last list of the world's fixed things as text: one line each, with its model.
    bool WriteWorldList(const wchar_t* path) const;

private:
    // A model as the ray tracer has it. There are up to four of each: the game switches some
    // of a model's faces on and off from one placement to the next (Place::flags).
    struct RayVariant {
        uint32_t mesh = 0;               // RayScene's number, 0 = not made
        bool tried = false;              // making it was tried (it may have no triangles at all)
        bool holes = false;
        std::vector<uint32_t> triOf;     // for each Tri of the model its triangle in the mesh, or kNone
        uint32_t tris = 0;
    };
    struct Glow {                        // a part of a model that shines: one light
        uint16_t material = 0;
        uint16_t switches = 0;           // the faces' own on/off bits (4, 10h)
        float at[3] = {};                // in the model's space
        float size = 0;                  // its radius
        float share = 0;                 // how much of a disc of that radius it fills
    };
    struct ModelData {
        gfx::scene::Model head = {};
        std::vector<float> points;
        std::vector<gfx::scene::Tri> tris;
        std::vector<uint32_t> faceTri;   // the first Tri of each of the game's faces
        std::vector<uint32_t> order;     // the Tris sorted by material
        // for the ray tracer
        RayVariant ray[4];
        bool rayStale = false;           // the model was sent again: the meshes have to follow
        uint32_t rayLook = 0;            // the state of the materials' properties the meshes were made for
        std::vector<gfx::TextureId> faceTexture;   // for each of the game's faces the texture the game last drew it with
        std::vector<Glow> glows;
        uint32_t glowsLook = 0;          // as rayLook, for the glows; 0 = not worked out
    };
    struct PlaceData {
        gfx::scene::Place p = {};
        const ModelData* model = nullptr;
        int view = -1;                   // index into views_
        std::vector<gfx::scene::GamePoint> points;
        bool drawn = false;
        bool traced = false;             // it is part of this frame's ray-traced picture
    };
    struct Material {
        char name[17] = {};
        uint32_t rgb = 0;
        uint32_t texture = 0;            // the game's own number for it
        // as the game holds them, 0..1
        float emissive = 0, clearness = 0;
        // for the ray tracer: from the table of properties (built in, and materials.ini)
        float rough = 0.85f, metal = 0.0f;
        float shine = 0.0f;              // how strongly it shines when the game marks it as lit by itself
        float glow = 0.0f;               // how strongly it shines now: shine times the game's own mark
        bool lamp = false;               // it also lights what is around it
        bool seeThrough = false;         // glass: left to the game's own drawing
        bool seeThroughSeen = false;     // the game was seen to paint it mixed with what is behind it, as glass
        uint32_t detail[2] = {0, 0};     // the game's numbers for two textures of fine grain it lays under this one
        float detailRepeat = 0.0f;       // how many times they repeat over the material's own (learned from the game's draws)
        gfx::TextureId drawnWith = 0;    // the texture the game last drew it with
        bool cutout = false;             // the game leaves texels out when drawing it
    };
    struct MaterialRule {                // one line of the table of properties
        std::string pattern;             // a material's name; * stands for any run of characters
        float rough = -1, metal = -1, glow = -1;   // -1 = not said
    };
    struct GameLight {                   // one of the game's own lights (gfx::scene::Light)
        float pos[3];                    // in view space
        float radius;
        float colour[3];
        uint32_t view;
        uint32_t source;                 // where in the game's code it was added
    };
    struct SkinData {                    // one of the game's textures, by the game's number for it
        gfx::TextureId sheet = 0;        // the texture it was last drawn out of
        float offset[2] = {0.0f, 0.0f};  // where it lies in that sheet (gfx::scene::Skin)
        float scale[2] = {1.0f, 1.0f};
        uint32_t colour = 0;             // its average colour, 0xRRGGBB, when colourKnown
        bool colourKnown = false;
    };
    struct Thumb {                       // a texture made small, to take average colours from
        int w = 0, h = 0;
        std::vector<uint32_t> px;        // alpha = how much of the block the game shows
    };
    struct Learned {
        gfx::DrawState state;
        uint32_t uses = 0, changes = 0;
        // how the game draws it, counted over its draws
        uint32_t blended = 0, keyed = 0, alphaTested = 0, biased = 0, noDepthWrite = 0, fogged = 0;
        int32_t maxBias = 0;
        uint8_t srcBlend = 0, dstBlend = 0;
    };
    struct Placement {                   // a model in some view space:  view = p.x*m[0..2] + p.y*m[3..5] + p.z*m[6..8] + pos
        float m[9];
        float pos[3];
    };
    struct Eye {                         // a camera and its projection
        float cam[9];
        double at[3];
        float scaleX, scaleY, centreX, centreY, nearZ;
        float depthBias, depthScale;
    };

    void CheckPoints(PlaceData& pl);
    void CheckDepth(const PlaceData& pl, const gfx::Vertex* v, int count);
    void DrawModel(gfx::Backend* be, const ModelData& model, const Placement& at, const Eye& eye, unsigned placeFlags, uint32_t tint);
    void DrawOutside(gfx::Backend* be);
    gfx::DrawState StateFor(uint16_t material, bool* textured) const;
    void Flush(gfx::Backend* be);

    // scene_relight.cpp
    bool RelightDraw(gfx::Backend* be, PlaceData& pl, const gfx::DrawState& state, bool* drop);
    bool Relight(gfx::Backend* be, int view);
    void LearnFace(gfx::Backend* be, ModelData& m, const gfx::DrawState& state);
    void ApplyMaterialRules();
    void PlaceSkin(const gfx::scene::Skin& skin);
    SkinData* SkinFor(uint32_t number);
    bool SkinColour(uint32_t number, uint32_t* rgb);
    void LoadMaterialRules(const std::wstring& file);
    bool EnsureMesh(gfx::RayScene* rays, ModelData& m, unsigned variant);
    void FillMesh(const ModelData& m, unsigned variant, RayVariant& v, std::vector<gfx::RayCorner>& corners, std::vector<gfx::RayTriangle>& tris) const;
    void DropMeshes(gfx::RayScene* rays, ModelData& m);
    void MakeGlows(ModelData& m);
    void AddGlows(const ModelData& m, unsigned placeFlags, const float* toScene, float reach);
    void SunAndSky(const gfx::scene::View& v, gfx::RayFrame& f) const;
    void Air(const gfx::scene::View& v, bool world, int cloudSteps, int cloudSunSteps, int hazeSteps, gfx::RayFrame& f) const;
    void ReportRelight();

    SceneViewMode mode_ = SceneViewMode::Off;
    unsigned long long records_ = 0;

    std::unordered_map<uint32_t, ModelData> models_;
    std::vector<Material> materials_;
    std::unordered_map<uint32_t, Learned> learned_;   // material -> how the game draws it
    std::vector<gfx::scene::View> views_;             // this frame's
    std::vector<PlaceData> places_;                   // this frame's
    gfx::scene::Mark mark_ = {gfx::scene::kNoPlace, 0, 0};
    gfx::scene::World world_ = {};
    std::vector<gfx::scene::WorldObject> worldList_;
    std::unordered_map<uint32_t, uint32_t> worldIndex_;   // object number -> index into worldList_

    std::vector<gfx::Vertex> batch_;
    gfx::DrawState batchState_;

    // The ray-traced lighting (scene_relight.cpp).
    gfx::Settings light_;                              // what was asked for
    bool relightAsked_ = false;
    bool relightSaid_ = false;                         // the log has been told whether it is on
    bool tracedThisFrame_ = false, traceFailed_ = false;
    // the game's clock, as last sent (a recording from before it was sent has none)
    bool haveGameClock_ = false, clockNoted_ = false;
    int32_t gameClock_ = 0, firstClock_ = 0;
    double firstClockAt_ = 0.0;
    bool cloudsDrawn_ = false;                         // this frame's ray-traced picture has the cloud volume in it
    mutable bool airSaid_ = false;
    int tracedView_ = -1;
    bool modelFog_ = true;                             // the game lays haze over its models' faces
    uint32_t look_ = 1;                                // counts up when the materials' properties change
    bool qualitySaid_ = false;                         // the log has said what the quality level asks for
    bool materialsDirty_ = true;
    std::vector<MaterialRule> rules_;
    std::vector<gfx::RayMaterial> rayMaterials_;
    std::vector<uint32_t> deadMeshes_;                 // meshes of models that went: to be removed
    std::vector<SkinData> skins_;                      // by the game's texture number
    bool skinsDirty_ = true;
    std::vector<gfx::RaySkin> raySkins_;
    std::unordered_map<gfx::TextureId, Thumb> thumbs_;
    std::unordered_map<uint32_t, unsigned long long> lightSources_;   // how many lights each place in the game's code added
    std::vector<GameLight> gameLights_;                // this frame's
    std::vector<gfx::RayInstance> instances_;
    std::vector<gfx::RayLight> lights_;
    std::vector<gfx::RayCorner> cornerScratch_;
    std::vector<gfx::RayTriangle> triScratch_;
    uint32_t frameNumber_ = 0;
    double lastTraceAt_ = 0;                           // seconds, for the exposure's pace
    float fixedStep_ = 0.0f;
    float lastDrawMostUv_ = 0.0f;                      // the largest texture coordinate among the corners of the game's draw at hand
    std::vector<gfx::Vertex> depthScratch_;
    struct RelightStats {
        unsigned long long frames = 0, instances = 0, shadowOnly = 0, lights = 0, gameLights = 0, meshes = 0, meshTris = 0, meshUpdates = 0, latePlaces = 0, dropped = 0,
                           passedGlass = 0, passedLate = 0, otherViews = 0, tinted = 0, failed = 0, skins = 0;
        unsigned maxLights = 0, maxInstances = 0;
        unsigned long long cabin = 0;      // frames in which the eye sat inside a model
        std::string cabinName;
    } rl_;
    float cabinRadius_ = 0.0f;
    gfx::scene::View lastTraced_ = {};                 // the view of the ray-traced picture before this one
    unsigned long long lastTracedFrame_ = ~0ull;       // st_.frames then

    struct Stats {
        unsigned long long frames = 0, sceneFrames = 0, views = 0, placed[3] = {0, 0, 0}, modelsSent = 0, modelPoints = 0, modelTris = 0, lights = 0;
        // corners: the helper's own projection against the game's
        unsigned long long corners = 0, cornersNear = 0, cornersOff = 0, cornersHeld = 0, viewChecked = 0, viewOff = 0, placesChecked = 0, unknownModel = 0;
        double worstCorner = 0, worstView = 0;
        // the same by way of the world's own list of fixed things
        unsigned long long routePlaces = 0, routeCorners = 0, routeOff = 0, routeMissing = 0;
        double worstRoute = 0;
        unsigned long long routeTurned = 0, routeTurnedOff = 0;
        // depth of the game's vertices against the helper's own
        unsigned long long depthVerts = 0, depthMatched = 0, depthOff = 0;
        double worstDepth = 0, sumDx = 0, sumDy = 0, sumRhwZ = 0, minRhwZ = 1e30, maxRhwZ = 0;
        // the game's triangles
        unsigned long long tris = 0, trisModel = 0, trisFixed = 0, trisShadow = 0, trisNone = 0, trisNoneDepth = 0, trisNoneScene = 0, trisCloud = 0;
        unsigned long long textureChanges = 0;
        // faces the game drew: does the capture's rule for which side is the front agree
        unsigned long long frontChecked = 0, frontWrong = 0, switchedOff = 0, frontMirrored = 0, frontWhole = 0, frontWholeWrong = 0;
        // the world's list
        unsigned long long worlds = 0, worldAround = 0, worldWithModel = 0, worldDrawn = 0, worldFrames = 0, worldHidden = 0, worldCustom = 0;
        uint32_t worldTotal = 0;
        // own drawing
        unsigned long long ownTris = 0, ownModels = 0;
    } st_;
    struct Seen {
        bool any = false;
        gfx::scene::View first = {}, last = {};
        int32_t minDaylight = 0, maxDaylight = 0;
        uint32_t viewModes = 0;   // bit per value seen
        float minNear = 0, maxNear = 0, minFar = 0, maxFar = 0;
    } seen_;
    int offendersLogged_ = 0;
};

}  // namespace hw::render
