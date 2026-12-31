#include "boot/crash.h"

#include <windows.h>

#include "runtime.h"

namespace hw::crash {

namespace {

volatile LONG g_reports = 0;

void Describe(DWORD addr, char* out, size_t cap) {
    HMODULE mod = nullptr;
    char path[MAX_PATH] = "";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(DWORD_PTR)addr, &mod) && mod &&
        GetModuleFileNameA(mod, path, sizeof(path))) {
        const char* name = strrchr(path, '\\');
        snprintf(out, cap, "%08X (%s+%X)", (unsigned)addr, name ? name + 1 : path, (unsigned)(addr - (DWORD)(DWORD_PTR)mod));
    } else {
        snprintf(out, cap, "%08X", (unsigned)addr);
    }
}

bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return (const BYTE*)p + n <= (const BYTE*)mbi.BaseAddress + mbi.RegionSize;
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    DWORD code = er->ExceptionCode;
    const char* what = nullptr;
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: what = "access violation"; break;
        case EXCEPTION_ILLEGAL_INSTRUCTION: what = "illegal instruction"; break;
        case EXCEPTION_PRIV_INSTRUCTION: what = "privileged instruction"; break;
        case EXCEPTION_INT_DIVIDE_BY_ZERO: what = "integer division by zero"; break;
        case EXCEPTION_STACK_OVERFLOW: what = "stack overflow"; break;
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: what = "array bounds exceeded"; break;
        default: return EXCEPTION_CONTINUE_SEARCH;
    }
    if (InterlockedIncrement(&g_reports) > 4) return EXCEPTION_CONTINUE_SEARCH;
    const CONTEXT* c = ep->ContextRecord;
    char where[320];
    Describe(c->Eip, where, sizeof(where));
    if (code == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        LOGE("fault: %s at %s, %s address %08X", what, where, er->ExceptionInformation[0] == 1 ? "writing" : er->ExceptionInformation[0] == 8 ? "executing" : "reading",
             (unsigned)er->ExceptionInformation[1]);
    else
        LOGE("fault: %s at %s", what, where);
    LOGE("fault: eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X", (unsigned)c->Eax, (unsigned)c->Ebx, (unsigned)c->Ecx,
         (unsigned)c->Edx, (unsigned)c->Esi, (unsigned)c->Edi, (unsigned)c->Ebp, (unsigned)c->Esp);
    if (code != EXCEPTION_STACK_OVERFLOW) {
        // Values on the stack that point into code are probably return addresses: the call chain, roughly.
        const DWORD* sp = (const DWORD*)(DWORD_PTR)c->Esp;
        char line[512] = "";
        int found = 0, len = 0;
        for (int i = 0; i < 400 && found < 14; ++i) {
            if (!Readable(sp + i, 4)) break;
            DWORD v = sp[i];
            MEMORY_BASIC_INFORMATION mbi;
            if (v < 0x10000 || !VirtualQuery((LPCVOID)(DWORD_PTR)v, &mbi, sizeof(mbi))) continue;
            if (mbi.State != MEM_COMMIT || mbi.Type != MEM_IMAGE || !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
                continue;
            len += snprintf(line + len, sizeof(line) - len, " %08X", (unsigned)v);
            ++found;
        }
        LOGE("fault: code addresses on the stack:%s", line);
    }
    LogFlush();
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void Install() { AddVectoredExceptionHandler(0, Handler); }

}  // namespace hw::crash
