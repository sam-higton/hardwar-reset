#pragma once
// Small thread-safe file logger shared by the runtime and the launcher.
namespace hw {

enum LogLevel { LOG_OFF = 0, LOG_ERROR = 1, LOG_INFO = 2, LOG_DEBUG = 3, LOG_TRACE = 4 };

void LogInit(const wchar_t* path, int level);   // path may be null: no file
void LogToConsole(bool on);                    // every line also goes to stderr
int  LogLevelNow();
void Logf(int level, const char* fmt, ...);
void LogFlush();

}  // namespace hw

#define LOGE(...) ::hw::Logf(::hw::LOG_ERROR, __VA_ARGS__)
#define LOGI(...) ::hw::Logf(::hw::LOG_INFO, __VA_ARGS__)
#define LOGD(...) do { if (::hw::LogLevelNow() >= ::hw::LOG_DEBUG) ::hw::Logf(::hw::LOG_DEBUG, __VA_ARGS__); } while (0)
#define LOGT(...) do { if (::hw::LogLevelNow() >= ::hw::LOG_TRACE) ::hw::Logf(::hw::LOG_TRACE, __VA_ARGS__); } while (0)
