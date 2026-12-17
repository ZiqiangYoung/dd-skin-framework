#pragma once

#include <windows.h>

// Called in order on process attach. The check also records the host path.
BOOL dd_skin_probe_check_host(void);
void dd_skin_probe_run(void);
