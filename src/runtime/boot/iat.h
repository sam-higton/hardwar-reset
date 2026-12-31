#pragma once
#include <windows.h>

namespace hw {

// Replaces one imported function in a loaded module's import table. Returns the previous pointer
// (nullptr if the import was not found).
void* PatchImport(HMODULE module, const char* dllName, const char* funcName, void* replacement);

}  // namespace hw
