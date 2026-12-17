#pragma once

#include <stdbool.h>

typedef struct dd_hook dd_hook;

typedef enum {
    DD_HOOK_OK,
    DD_HOOK_INVALID,
    DD_HOOK_CONFLICT,
    DD_HOOK_CAPACITY,
    DD_HOOK_DECODE,
    DD_HOOK_UNSAFE_BRANCH,
    DD_HOOK_UNSAFE_REFERENCE,
    DD_HOOK_NO_NEAR_PAGE,
    DD_HOOK_PROTECTION,
    DD_HOOK_FLUSH
} dd_hook_error;

// The caller must serialize changes and quiesce all users of the affected
// code, including detours and trampolines, during install/remove. Entry writes
// are not atomic. No unwind metadata is registered for the copied prefix.
// Returns NULL on failure. The output and handle are valid only from successful
// installation until removal. Use the target's exact ABI for both functions.
dd_hook *dd_hook_install(void *target, void *detour, void **out_trampoline);
bool dd_hook_remove(dd_hook *h);
bool dd_hook_remove_all(void);
dd_hook_error dd_hook_last_error(void);
