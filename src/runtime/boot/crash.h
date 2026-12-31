#pragma once
// Writes a short report to the log when the game (or the runtime) faults: what kind of fault,
// where, the registers and the likely call chain. Without it a crash leaves no trace at all.
namespace hw::crash {

void Install();

}  // namespace hw::crash
