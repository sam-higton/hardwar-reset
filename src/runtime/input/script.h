#pragma once
// Debug input script: a text file of timed key, mouse and capture commands, named by
// [debug] script= in hardwar-reset.ini. Used for repeatable test runs without a person at the keyboard.
namespace hw::script {

// Starts the script thread once (no-op if no script is configured).
void StartOnce();

}  // namespace hw::script
