#pragma once

#include "targets.h"
#include <windows.h>

// Called once during process attach, after both resolution passes succeed.
void dd_skin_runtime_init(const WCHAR *host_path, void *host_base,
                          const dd_target targets[DD_TARGET_COUNT],
                          const dd_global globals[DD_GLOBAL_COUNT]);
