#pragma once
// Reading the scene out of the running game: what it is about to draw, as models and where they
// stand, before it lights, clips and flattens them. See game.h for where things are.
namespace hw::scene {

// [debug] scene_capture=1: the capture itself (capture.cpp), sent along the render stream.
// [graphics] lighting=raytraced, with the renderer that can do it ([runtime] renderer=vulkan):
// the scene is then read out of the game for the render helper to light anew.
bool LightingAsked();
void CaptureApply();
void CaptureBeforeDraw();   // before each of the game's Direct3D draws reaches the renderer
void CaptureFrame();        // once a frame, as it is shown

// [debug] scene_probe=1: the research tool (probe.cpp).
void ProbeApply();
void ProbeFrame();   // once a frame, as it is shown
void ProbeEnd();     // when the game ends

}  // namespace hw::scene
