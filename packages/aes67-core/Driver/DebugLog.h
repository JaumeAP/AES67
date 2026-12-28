//
// DebugLog.h
// AES67 macOS Driver - Build #7
// Debug logging utilities
//

#pragma once

#include <stdio.h>
#include <time.h>
#include <sys/time.h>
#include <cstdarg>

namespace AES67 {
namespace Debug {

// Log file location, on macOS
inline const char* GetLogPath() {
    return "/tmp/aes67driver_debug.log";
}

// Write timestamped log message
inline void Log(const char* message) {
#ifndef __APPLE__
    // A driver inside coreaudiod has no output of its own to write to. A
    // program or a service elsewhere does, and there it is the journal that
    // is read: a file in a service's private /tmp is seen by nobody, and
    // nothing bounds its size. The journal stamps the time itself.
    (void)fprintf(stderr, "%s\n", message);
#else
    FILE* f = fopen(GetLogPath(), "a");
    if (f) {
        struct timeval tv;
        gettimeofday(&tv, nullptr);

        char timestamp[64];
        time_t nowtime = tv.tv_sec;
        const struct tm* nowtm = localtime(&nowtime);
        (void)strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", nowtm);

        // A debug line that could not be written is not worth failing over.
        (void)fprintf(f, "[%s.%06d] %s\n", timestamp, (int)tv.tv_usec, message);
        (void)fflush(f);
        (void)fclose(f);
    }
#endif
}

// Log with formatted string
inline void LogF(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    (void)vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    Log(buffer);
}

// Clear log file
inline void ClearLog() {
    FILE* f = fopen(GetLogPath(), "w");
    if (f) {
        (void)fprintf(f, "=== AES67 Driver Debug Log ===\n");
        (void)fclose(f);
    }
}

} // namespace Debug
} // namespace AES67

// Convenience macros
#define AES67_LOG(msg) AES67::Debug::Log(msg)
#define AES67_LOGF(fmt, ...) AES67::Debug::LogF(fmt, __VA_ARGS__)
