#pragma once
// In-memory changes to the game's own code. The exe on disk is never touched; every patch checks
// that the bytes it replaces are the ones of the known UIM.06 build and is skipped otherwise.
namespace hw::patches {

// Applies the patches enabled in hardwar-reset.ini. Call once, before the game's WinMain runs.
void Apply();

}  // namespace hw::patches
