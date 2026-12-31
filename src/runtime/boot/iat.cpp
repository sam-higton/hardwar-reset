#include "boot/iat.h"

#include <cstring>

namespace hw {

void* PatchImport(HMODULE module, const char* dllName, const char* funcName, void* replacement) {
    BYTE* base = (BYTE*)module;
    auto* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    for (auto* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp((const char*)(base + imp->Name), dllName) != 0) continue;
        if (!imp->OriginalFirstThunk) continue;
        auto* names = (IMAGE_THUNK_DATA*)(base + imp->OriginalFirstThunk);
        auto* funcs = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++funcs) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto* byName = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)byName->Name, funcName) != 0) continue;
            void* previous = (void*)funcs->u1.Function;
            DWORD old;
            if (!VirtualProtect(&funcs->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
            funcs->u1.Function = (DWORD_PTR)replacement;
            VirtualProtect(&funcs->u1.Function, sizeof(void*), old, &old);
            return previous;
        }
    }
    return nullptr;
}

}  // namespace hw
