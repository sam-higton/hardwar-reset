#pragma once
// Frame-surface access probe ([debug] lock_probe=1, tracing only).
//
// While the game holds a lock on the frame surface, the surface memory is made inaccessible and
// every access is trapped, noted (which instruction of the game, read or write, where on screen)
// and then allowed to proceed. The result is the list of game routines that read or write the
// frame directly: the 2D drawing code our renderer has to serve.
#include <windows.h>

namespace hw::trace::probe {

void Begin(void* pixels, LONG pitch, DWORD width, DWORD height, unsigned frame);
void End();   // restores access and logs what was seen; call before the surface is unlocked

}  // namespace hw::trace::probe
