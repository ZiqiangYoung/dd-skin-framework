#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "log.h"
#include "probe_main.h"

static HMODULE proxy;
static INIT_ONCE resolve_once = INIT_ONCE_STATIC_INIT;

// Named exports can have different ordinals on Windows and Proton.
static const LPCSTR lookup[] = {
#define WINMM_EXPORT(symbol, slot, ordinal) [slot] = ordinal ? MAKEINTRESOURCEA(ordinal) : #symbol,
#include "winmm_exports.inc"
#undef WINMM_EXPORT
};

static FARPROC targets[ARRAYSIZE(lookup)];
FARPROC *winmm_table; // Read by proxy_winmm_stubs.S after publication.

// An absent platform-specific export must not disable unrelated functions.
static INT_PTR WINAPI missing_export(void)
{
    RaiseException(HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND), EXCEPTION_NONCONTINUABLE, 0, NULL);
    return 0;
}

static BOOL CALLBACK resolve_all(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once;
    (void)parameter;
    (void)context;

    static const WCHAR suffix[] = L"\\winmm.dll";
    WCHAR path[MAX_PATH + ARRAYSIZE(suffix)];
    UINT length = GetSystemDirectoryW(path, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return FALSE;
    for (size_t i = 0; i < ARRAYSIZE(suffix); ++i)
        path[length + i] = suffix[i];

    // Keep this reference for the lifetime of the dispatch table.
    HMODULE real = LoadLibraryW(path);
    if (!real || real == proxy)
        return FALSE;

    for (size_t i = 0; i < ARRAYSIZE(lookup); ++i) {
        FARPROC target = GetProcAddress(real, lookup[i]);
        targets[i] = target ? target : missing_export;
    }
    __atomic_store_n(&winmm_table, targets, __ATOMIC_RELEASE);
    return TRUE;
}

FARPROC winmm_resolve(unsigned slot)
{
    DWORD saved_error = GetLastError();
    if (!InitOnceExecuteOnce(&resolve_once, resolve_all, NULL, NULL)) {
        RaiseException(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND), EXCEPTION_NONCONTINUABLE, 0, NULL);
        return NULL;
    }
    SetLastError(saved_error);
    return targets[slot];
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        proxy = instance;
        if (dd_skin_probe_check_host())
            dd_skin_probe_run();
    } else if (reason == DLL_PROCESS_DETACH && !reserved) {
        dd_skin_log_close();
    }
    return TRUE;
}
