#include "trace/probe.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "runtime.h"

namespace hw::trace::probe {

namespace {

struct Site {
    unsigned reads = 0, writes = 0;
    unsigned minX = ~0u, minY = ~0u, maxX = 0, maxY = 0;
    unsigned firstX = 0, firstY = 0;
};

unsigned kPerSiteBudget = 48;    // trapped accesses per instruction before the pages it touches are simply opened ([debug] lock_probe sets it)
unsigned kTotalBudget = 60000;   // trapped accesses per lock before the probe gives up and opens everything
const size_t kPage = 4096;

BYTE* g_pixels = nullptr;   // first pixel of the surface
BYTE* g_lo = nullptr;       // protected range (whole pages inside the surface)
size_t g_size = 0;
LONG g_pitch = 0;
DWORD g_width = 0, g_height = 0;
unsigned g_frame = 0;
volatile bool g_active = false;
bool g_gaveUp = false;
PVOID g_handler = nullptr;
std::map<DWORD, Site>* g_sites = nullptr;
unsigned g_total = 0;
DWORD g_ownerThread = 0;

// page(s) opened for the instruction being single-stepped
BYTE* g_openPage = nullptr;
size_t g_openSize = 0;

void Protect(BYTE* p, size_t n, DWORD prot) {
    DWORD old;
    VirtualProtect(p, n, prot, &old);
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;

    if (er->ExceptionCode == EXCEPTION_SINGLE_STEP && g_openPage && GetCurrentThreadId() == g_ownerThread) {
        if (g_active) Protect(g_openPage, g_openSize, PAGE_NOACCESS);
        g_openPage = nullptr;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (!g_active || er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;

    BYTE* addr = (BYTE*)er->ExceptionInformation[1];
    if (addr < g_lo || addr >= g_lo + g_size) return EXCEPTION_CONTINUE_SEARCH;

    bool write = er->ExceptionInformation[0] == 1;
    Site& s = (*g_sites)[ep->ContextRecord->Eip];
    unsigned off = (unsigned)(addr - g_pixels);
    unsigned y = off / (unsigned)g_pitch, x = (off % (unsigned)g_pitch) / 4;
    if (s.reads + s.writes == 0) {
        s.firstX = x;
        s.firstY = y;
    }
    s.minX = std::min(s.minX, x);
    s.maxX = std::max(s.maxX, x);
    s.minY = std::min(s.minY, y);
    s.maxY = std::max(s.maxY, y);
    if (write) ++s.writes;
    else ++s.reads;
    ++g_total;

    if (g_total > kTotalBudget) {
        Protect(g_lo, g_size, PAGE_READWRITE);
        g_gaveUp = true;
        g_active = false;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    // open the page (and the next one: an access may straddle a boundary)
    BYTE* page = (BYTE*)((ULONG_PTR)addr & ~(kPage - 1));
    size_t n = kPage * 2;
    if (page + n > g_lo + g_size) n = (size_t)(g_lo + g_size - page);
    Protect(page, n, PAGE_READWRITE);

    // Another thread, or an instruction already seen often enough: leave the page open.
    if (GetCurrentThreadId() != g_ownerThread || s.reads + s.writes > kPerSiteBudget) return EXCEPTION_CONTINUE_EXECUTION;

    g_openPage = page;
    g_openSize = n;
    ep->ContextRecord->EFlags |= 0x100;   // single-step this instruction, then close the page again
    return EXCEPTION_CONTINUE_EXECUTION;
}

}  // namespace

void Begin(void* pixels, LONG pitch, DWORD width, DWORD height, unsigned frame) {
    if (g_active || !pixels || pitch <= 0) return;
    BYTE* lo = (BYTE*)(((ULONG_PTR)pixels + kPage - 1) & ~(kPage - 1));
    BYTE* hi = (BYTE*)(((ULONG_PTR)pixels + (size_t)pitch * height) & ~(kPage - 1));
    if (hi <= lo) return;
    if (!g_sites) {
        g_sites = new std::map<DWORD, Site>();
        int n = g_rt.ini.GetInt(L"debug", L"lock_probe", 48);
        if (n > 1) {
            kPerSiteBudget = (unsigned)n;
            if (kTotalBudget < kPerSiteBudget * 8) kTotalBudget = kPerSiteBudget * 8;
        }
    }
    g_sites->clear();
    g_total = 0;
    g_gaveUp = false;
    g_openPage = nullptr;
    g_pixels = (BYTE*)pixels;
    g_lo = lo;
    g_size = (size_t)(hi - lo);
    g_pitch = pitch;
    g_width = width;
    g_height = height;
    g_frame = frame;
    g_ownerThread = GetCurrentThreadId();
    if (!g_handler) g_handler = AddVectoredExceptionHandler(1, Handler);
    DWORD old = 0;
    if (!VirtualProtect(g_lo, g_size, PAGE_NOACCESS, &old)) {
        LOGI("probe: cannot protect the surface memory (error %lu)", GetLastError());
        return;
    }
    g_active = true;
}

void End() {
    if (!g_sites || (!g_active && !g_gaveUp)) return;
    if (g_active) {
        g_active = false;
        Protect(g_lo, g_size, PAGE_READWRITE);
    }
    g_gaveUp = false;
    LOGI("probe: f%u frame surface %ux%u: %u trapped accesses from %u instructions%s", g_frame, (unsigned)g_width, (unsigned)g_height,
         g_total, (unsigned)g_sites->size(), g_total > kTotalBudget ? " (budget reached, list may be incomplete)" : "");
    for (auto& kv : *g_sites) {
        const Site& s = kv.second;
        LOGI("probe:   eip=%08X %s reads=%u writes=%u first=(%u,%u) box=(%u,%u)-(%u,%u)", (unsigned)kv.first,
             s.reads && s.writes ? "RW" : s.reads ? "R " : "W ", s.reads, s.writes, s.firstX, s.firstY, s.minX, s.minY, s.maxX, s.maxY);
    }
}

}  // namespace hw::trace::probe
