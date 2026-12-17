#pragma once

#include <windows.h>

// Space for a Windows long path including NUL, a stack-local diagnostic
// and the decimal rendering of a 64-bit unsigned value (20 digits + NUL).
enum { DD_WIN_PATH_CAP = 32768, DD_LOG_LINE_CAP = 1024, DD_U64_DECIMAL_CAP = 21 };

// Open once on attach. Concurrent calls write one UTF-8 line each.
void dd_skin_log_open(const WCHAR *host_path);
void dd_skin_log(const WCHAR *message, const WCHAR *detail);
void dd_skin_log_utf8(const char *line);
void dd_skin_log_close(void);
