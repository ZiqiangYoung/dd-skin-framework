#define WIN32_LEAN_AND_MEAN
#include "log.h"

static HANDLE log_file = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION log_lock;
// Each UTF-16 code unit needs at most three UTF-8 bytes. Reserve additional
// space for the diagnostic prefix and CRLF, outside the stack frame.
enum { LOG_PREFIX_RESERVE = 128 };
static char line[3 * DD_WIN_PATH_CAP + LOG_PREFIX_RESERVE];

void dd_skin_log_open(const WCHAR *host_path)
{
    static WCHAR path[DD_WIN_PATH_CAP];
    DWORD length = GetEnvironmentVariableW(L"DD_SKIN_LOG_PATH", path, ARRAYSIZE(path));
    if (length >= ARRAYSIZE(path))
        return;
    if (!length) {
        static const WCHAR filename[] = L"dd_skin_framework.log";
        size_t dir = 0;
        for (size_t i = 0; host_path[i]; ++i) {
            if (host_path[i] == L'\\' || host_path[i] == L'/')
                dir = i + 1;
        }
        if (!dir || dir + ARRAYSIZE(filename) > ARRAYSIZE(path))
            return;
        for (size_t i = 0; i < dir; ++i)
            path[i] = host_path[i];
        for (size_t i = 0; i < ARRAYSIZE(filename); ++i)
            path[dir + i] = filename[i];
    }

    log_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log_file != INVALID_HANDLE_VALUE)
        InitializeCriticalSection(&log_lock);
}

static void write_locked(DWORD length)
{
    line[length++] = '\r';
    line[length++] = '\n';
    DWORD written;
    if (WriteFile(log_file, line, length, &written, NULL))
        FlushFileBuffers(log_file);
}

void dd_skin_log_utf8(const char *text)
{
    if (log_file == INVALID_HANDLE_VALUE || !text)
        return;
    EnterCriticalSection(&log_lock);
    DWORD length = 0;
    while (length < sizeof(line) - 2 && text[length]) {
        line[length] = text[length];
        ++length;
    }
    if (!text[length])
        write_locked(length);
    LeaveCriticalSection(&log_lock);
}

void dd_skin_log(const WCHAR *message, const WCHAR *detail)
{
    if (log_file == INVALID_HANDLE_VALUE)
        return;

    EnterCriticalSection(&log_lock);
    int prefix = WideCharToMultiByte(CP_UTF8, 0, message, -1, line, sizeof(line) - 1, NULL, NULL);
    if (prefix) {
        int suffix = WideCharToMultiByte(CP_UTF8, 0, detail, -1, line + prefix - 1,
                                         sizeof(line) - prefix, NULL, NULL);
        if (suffix)
            write_locked((DWORD)(prefix + suffix - 2));
    }
    LeaveCriticalSection(&log_lock);
}

void dd_skin_log_close(void)
{
    if (log_file != INVALID_HANDLE_VALUE) {
        CloseHandle(log_file);
        log_file = INVALID_HANDLE_VALUE;
        DeleteCriticalSection(&log_lock);
    }
}
