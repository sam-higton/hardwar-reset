#pragma once
// Call tracer for the system DirectDraw / Direct3D (renderer=system, [debug] trace=1).
// It patches the vtables of the system's COM objects with small thunks that record every call
// the game makes, so the scope of our own implementation is based on what the game really does.
namespace hw::trace {

void HookDirectDraw(void* directDraw);   // the IDirectDraw* returned by the system DirectDrawCreate
void WriteSummary();                     // (re)writes hardwar-reset-trace.txt

}  // namespace hw::trace
