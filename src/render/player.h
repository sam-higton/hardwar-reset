#pragma once
// Carries out the commands of the render stream (gfx/render_stream.h) on a real backend.
#include <windows.h>

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "gfx/backend.h"
#include "gfx/render_stream.h"
#include "scene_view.h"

namespace hw::render {

struct PlayerOptions {
    std::wstring backend = L"d3d11";   // which renderer: d3d11 or vulkan
    bool replay = false;               // playing a recording: the picture goes to a window of our own, as fast as it can be drawn
    bool show = false;                 // replay: show that window (it is otherwise never seen)
    int windowW = 0, windowH = 0;      // replay: that window's size, when it is not to be the recorded one
    std::vector<std::pair<std::wstring, std::wstring>> overrides;   // replay: picture settings to use instead of the recorded ones
    SceneViewMode sceneView = SceneViewMode::Off;   // a debug picture of the captured scene in place of the game's own
    std::wstring sceneList;                         // where to write the list of the world's fixed things, as text
    std::wstring materials;                         // the file of materials' properties for the ray-traced lighting, when not the one beside the program
};

class Player {
public:
    enum class Result { Continue, Quit, Bad };

    explicit Player(const PlayerOptions& options) : opt_(options) { scene_.SetMode(options.sceneView); }
    ~Player();

    // Carries out one command. `reply` is filled in for the commands that are answered.
    Result Execute(const gfx::stream::CmdHeader* h, gfx::stream::Reply* reply);

    gfx::Backend* backend() const { return be_; }
    int presents() const { return presents_; }              // frames shown so far
    const std::string& label() const { return label_; }     // the last capture name seen
    HWND window() const { return ownWindow_; }
    SceneView& scene() { return scene_; }

private:
    HWND MakeWindow(int width, int height);

    PlayerOptions opt_;
    gfx::Backend* be_ = nullptr;
    bool initTried_ = false;
    HWND ownWindow_ = nullptr;
    std::unordered_map<uint32_t, gfx::TextureId> textures_;   // the stream's texture ids to the backend's
    std::vector<uint32_t> overlay_;                           // the game's 2D buffer, rebuilt from the rectangles sent
    int fw_ = 0, fh_ = 0;
    int presents_ = 0;
    std::string label_;
    SceneView scene_;                                         // the scene as captured from the game, when the stream carries it
};

// The renderer of that name, or nullptr if this build has none.
gfx::Backend* CreateBackend(const std::wstring& name);
// For the launcher: whether the Vulkan renderer can be used on this computer (false: why not),
// the graphics card it would draw with, and whether that card can trace rays (if not, why not).
bool ProbeGraphics(std::string* card, bool* rays, std::string* why);

}  // namespace hw::render
