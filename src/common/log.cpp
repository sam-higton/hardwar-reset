#include "common/log.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <share.h>

namespace hw {

static FILE* s_file = nullptr;
static int s_level = LOG_OFF;
static CRITICAL_SECTION s_cs;
static bool s_csInit = false;
static DWORD s_t0 = 0;
static int s_unflushed = 0;
static bool s_console = false;

void LogInit(const wchar_t* path, int level) {
    if (!s_csInit) {
        InitializeCriticalSection(&s_cs);
        s_csInit = true;
        s_t0 = GetTickCount();
    }
    s_level = level;
    if (level > LOG_OFF && path && !s_file) s_file = _wfsopen(path, L"w", _SH_DENYWR);
}

void LogToConsole(bool on) { s_console = on; }

int LogLevelNow() { return s_file || s_console ? s_level : LOG_OFF; }

void Logf(int level, const char* fmt, ...) {
    if (level > s_level || (!s_file && !s_console) || !s_csInit) return;
    EnterCriticalSection(&s_cs);
    DWORD t = GetTickCount() - s_t0;
    static const char tags[] = "?EIDT";
    va_list ap;
    if (s_file) {
        fprintf(s_file, "%6u.%03u %c ", (unsigned)(t / 1000), (unsigned)(t % 1000), tags[level < 5 ? level : 0]);
        va_start(ap, fmt);
        vfprintf(s_file, fmt, ap);
        va_end(ap);
        fputc('\n', s_file);
        if (level <= LOG_INFO || ++s_unflushed > 200) {
            fflush(s_file);
            s_unflushed = 0;
        }
    }
    if (s_console) {
        fprintf(stderr, "%c ", tags[level < 5 ? level : 0]);
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        fputc('\n', stderr);
    }
    LeaveCriticalSection(&s_cs);
}

void LogFlush() {
    if (!s_file) return;
    EnterCriticalSection(&s_cs);
    fflush(s_file);
    s_unflushed = 0;
    LeaveCriticalSection(&s_cs);
}

}  // namespace hw
