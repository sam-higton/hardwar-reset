#include "patches/hook.h"

#include <cstring>

#include "runtime.h"

namespace hw::patches {

namespace {

bool Writable(BYTE* p, size_t n, DWORD* old, const char* what) {
    if (VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, old)) return true;
    LOGE("patch: %s not applied: cannot make %08X writable", what, (unsigned)(DWORD_PTR)p);
    return false;
}

bool Same(DWORD at, const BYTE* expected, size_t n, const char* what) {
    if (n >= 5 && memcmp((const void*)(DWORD_PTR)at, expected, n) == 0) return true;
    LOGE("patch: %s not applied: the code at %08X is not what this patch was written for", what, (unsigned)at);
    return false;
}

void WriteJump(BYTE* p, size_t n, void* to) {
    LONG rel = (LONG)((DWORD)(DWORD_PTR)to - ((DWORD)(DWORD_PTR)p + 5));
    p[0] = 0xE9;
    memcpy(p + 1, &rel, 4);
    for (size_t i = 5; i < n; ++i) p[i] = 0x90;
}

}  // namespace

bool RedirectCall(DWORD site, DWORD expected, void* replacement, const char* what) {
    BYTE* p = (BYTE*)(DWORD_PTR)site;
    LONG rel = 0;
    memcpy(&rel, p + 1, 4);
    if (p[0] != 0xE8 || site + 5 + (DWORD)rel != expected) {
        LOGE("patch: %s not applied: the code at %08X is not what this patch was written for", what, (unsigned)site);
        return false;
    }
    DWORD old = 0;
    if (!Writable(p, 5, &old, what)) return false;
    LONG newRel = (LONG)((DWORD)(DWORD_PTR)replacement - (site + 5));
    memcpy(p + 1, &newRel, 4);
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    return true;
}

bool HookEntry(DWORD at, const BYTE* expected, size_t n, void* hook, void** original, const char* what) {
    if (!Same(at, expected, n, what)) return false;
    BYTE* p = (BYTE*)(DWORD_PTR)at;
    BYTE* t = (BYTE*)VirtualAlloc(nullptr, n + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) {
        LOGE("patch: %s not applied: no memory for its way back", what);
        return false;
    }
    memcpy(t, p, n);
    WriteJump(t + n, 5, p + n);
    DWORD old = 0;
    if (!Writable(p, n, &old, what)) {
        VirtualFree(t, 0, MEM_RELEASE);
        return false;
    }
    *original = t;   // before the jump is in place: the hook may run at once
    WriteJump(p, n, hook);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    FlushInstructionCache(GetCurrentProcess(), t, n + 5);
    return true;
}

bool ReplaceEntry(DWORD at, const BYTE* expected, size_t n, void* replacement, const char* what) {
    if (!Same(at, expected, n, what)) return false;
    BYTE* p = (BYTE*)(DWORD_PTR)at;
    DWORD old = 0;
    if (!Writable(p, n, &old, what)) return false;
    WriteJump(p, n, replacement);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return true;
}

bool ReplaceCode(DWORD at, const BYTE* expected, const BYTE* with, size_t n, const char* what) {
    if (!Same(at, expected, n, what)) return false;
    BYTE* p = (BYTE*)(DWORD_PTR)at;
    DWORD old = 0;
    if (!Writable(p, n, &old, what)) return false;
    memcpy(p, with, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return true;
}

}  // namespace hw::patches
