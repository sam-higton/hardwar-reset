#pragma once
// The ways this runtime changes the game's code in memory. Each checks first that the bytes it
// is about to replace are those of the build it was written for, and does nothing otherwise.
#include <windows.h>

#include <cstddef>

namespace hw::patches {

// Replaces the target of the 5-byte "call rel32" at `site`, which must now call `expected`.
bool RedirectCall(DWORD site, DWORD expected, void* replacement, const char* what);

// Puts a jump to `hook` at the start of the routine at `at`, whose first `n` bytes (5 or more,
// ending where an instruction ends, none of them relative to its address) must equal `expected`.
// `*original` then runs the routine as it was: the replaced instructions, then a jump back.
bool HookEntry(DWORD at, const BYTE* expected, size_t n, void* hook, void** original, const char* what);

// Puts a jump to `replacement` at the start of the routine at `at`, which is no longer run at
// all. Its first `n` bytes must equal `expected`.
bool ReplaceEntry(DWORD at, const BYTE* expected, size_t n, void* replacement, const char* what);

// Replaces the `n` bytes at `at`, which must equal `expected`, with `with`.
bool ReplaceCode(DWORD at, const BYTE* expected, const BYTE* with, size_t n, const char* what);

}  // namespace hw::patches
