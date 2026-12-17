#define WIN32_LEAN_AND_MEAN
#include "probe_main.h"
#include "log.h"
#include "skin_runtime.h"
#include "targets.h"

static WCHAR host_path[DD_WIN_PATH_CAP];

BOOL dd_skin_probe_check_host(void)
{
    DWORD length = GetModuleFileNameW(NULL, host_path, ARRAYSIZE(host_path));
    if (!length || length >= ARRAYSIZE(host_path))
        host_path[0] = L'\0';

    WCHAR force[2];
    if (GetEnvironmentVariableW(L"DD_SKIN_FORCE_PROBE", force, ARRAYSIZE(force)) == 1 &&
        force[0] == L'1')
        return TRUE;

    const WCHAR *name = host_path;
    for (const WCHAR *p = host_path; *p; ++p) {
        if (*p == L'\\' || *p == L'/')
            name = p + 1;
    }
    return CompareStringOrdinal(name, -1, L"Darkest.exe", -1, TRUE) == CSTR_EQUAL;
}

// Bound PE reads to the host allocation independently of SizeOfImage.
static size_t module_span(HMODULE module)
{
    size_t span = 0;
    MEMORY_BASIC_INFORMATION region;
    while (VirtualQuery((const void *)((uintptr_t)module + span), &region, sizeof(region)) &&
           region.AllocationBase == module && region.RegionSize)
        span += region.RegionSize;
    return span;
}

// One probe result, including its symbol name, RVA, VA and size.
enum { PROBE_LINE_CAP = 192 };
typedef struct {
    char text[PROBE_LINE_CAP];
    size_t used;
} log_line;

static void append(log_line *line, const char *str)
{
    while (*str && line->used + 1 < sizeof(line->text))
        line->text[line->used++] = *str++;
    line->text[line->used] = '\0';
}

static void number(log_line *line, uint64_t value, unsigned radix)
{
    if (radix < 10 || radix > 16)
        return;
    char digits[DD_U64_DECIMAL_CAP];
    char *p = digits + sizeof(digits);
    *--p = '\0';
    do {
        *--p = "0123456789abcdef"[value % radix];
        value /= radix;
    } while (value);
    append(line, p);
}

static void log_symbol(const char *name, dd_target_status status, uint32_t rva,
                       uint32_t size, uintptr_t base)
{
    log_line line;
    line.used = 0;
    append(&line, "[");
    append(&line, dd_target_status_name(status));
    append(&line, "] ");
    append(&line, name);
    append(&line, " rva=0x");
    number(&line, rva, 16);
    append(&line, " va=0x");
    number(&line, rva ? base + rva : 0, 16);
    if (size) {
        append(&line, " size=0x");
        number(&line, size, 16);
    }
    dd_skin_log_utf8(line.text);
}

void dd_skin_probe_run(void)
{
    HMODULE host = GetModuleHandleW(NULL);
    UINT_PTR address = (UINT_PTR)host;
    WCHAR hex[] = L"0x0000000000000000";
    for (size_t i = ARRAYSIZE(hex) - 1; i > 2; address >>= 4)
        hex[--i] = L"0123456789ABCDEF"[address & 15];

    dd_skin_log_open(host_path);
    dd_skin_log(L"[probe] host=", host_path[0] ? host_path : L"<unknown>");
    dd_skin_log(L"[probe] module_base=", hex);
    dd_skin_log(L"[probe] probe_ready=", host && host_path[0] ? L"yes" : L"no");

    dd_pe_image image;
    log_line line;
    bool valid = host && dd_pe_init_mapped(&image, host, module_span(host));
    if (valid) {
        line.used = 0;
        append(&line, "[probe] timestamp=0x");
        number(&line, image.timestamp, 16);
        append(&line, " size_of_image=0x");
        number(&line, image.size_of_image, 16);
        append(&line, " pdata_count=");
        number(&line, image.pdata_count, 10);
        dd_skin_log_utf8(line.text);
    } else {
        dd_skin_log_utf8("[probe] invalid or unsupported AMD64 PE32+ image");
    }

    dd_target targets[DD_TARGET_COUNT];
    unsigned resolved = dd_targets_resolve_all(valid ? &image : NULL, targets);
    dd_global globals[DD_GLOBAL_COUNT];
    unsigned found = dd_globals_resolve_all(valid ? &image : NULL, targets, globals);
    for (unsigned i = 0; i < DD_TARGET_COUNT; ++i) {
        dd_pe_function fn = targets[i].function;
        log_symbol(targets[i].name, targets[i].status, fn.begin_rva,
                   fn.end_rva - fn.begin_rva, (uintptr_t)host);
    }
    for (unsigned i = 0; i < DD_GLOBAL_COUNT; ++i)
        log_symbol(globals[i].name, globals[i].status, globals[i].rva, 0, (uintptr_t)host);

    line.used = 0;
    append(&line, "[probe] summary resolved=");
    number(&line, resolved, 10);
    append(&line, "/");
    number(&line, DD_TARGET_COUNT, 10);
    append(&line, " globals=");
    number(&line, found, 10);
    append(&line, "/");
    number(&line, DD_GLOBAL_COUNT, 10);
    bool pass = resolved == DD_TARGET_COUNT && found == DD_GLOBAL_COUNT;
    append(&line, pass ? " status=PASS" : " status=FAIL");
    dd_skin_log_utf8(line.text);
    if (pass)
        dd_skin_runtime_init(host_path, host, targets, globals);
}
