#include "skin_internal.h"

#include "hook.h"

void *entry[DD_TARGET_COUNT], *storage[DD_GLOBAL_COUNT];
bool verbose;
CRITICAL_SECTION lock;
DWORD init_actor = TLS_OUT_OF_INDEXES;
DWORD act_out_performer = TLS_OUT_OF_INDEXES;
DWORD sprite_setup = TLS_OUT_OF_INDEXES;
char *saved_game_root;
DWORD mount_scope = TLS_OUT_OF_INDEXES;
bool runtime_ready;

void *actor_class(void *actor)
{
    typedef void *(*get_class)(void *);
    return ((get_class)PTR(*(void **)actor, DD_ABI_VT_GET_ACTOR_CLASS))(actor);
}

void *allocate(size_t count, size_t size)
{
    if (!count || count > SIZE_MAX / size)
        return NULL;
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * size);
}

void release(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

bool equal(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool enabled(const WCHAR *name)
{
    WCHAR value[2];
    return GetEnvironmentVariableW(name, value, ARRAYSIZE(value)) == 1 && value[0] == L'1';
}

bool copy_path(char *out, size_t cap, const char *prefix, const char *path)
{
    size_t n = 0;
    while (*prefix && n + 1 < cap)
        out[n++] = *prefix++;
    while (*path && n + 1 < cap)
        out[n++] = *path++;
    out[n] = 0;
    return !*prefix && !*path;
}

// Bounded, stack-local UTF-8 log lines, usable before the CRT is initialized.
void report(const char *event, const char *subject, const char *detail, size_t value)
{
    char buf[DD_LOG_LINE_CAP], digits[DD_U64_DECIMAL_CAP];
    size_t used = 0, n = 0;
    const char *parts[] = {"[skin] ", event, " ", subject, " ", detail};
    for (unsigned i = 0; i < ARRAYSIZE(parts); ++i) {
        const char *p = parts[i];
        while (p && *p && used < sizeof(buf) - sizeof(digits) - 2)
            buf[used++] = *p++;
    }
    if (value != SIZE_MAX) {
        do {
            digits[n++] = (char)('0' + value % 10);
            value /= 10;
        } while (value);
        while (n)
            buf[used++] = digits[--n];
    }
    buf[used] = '\0';
    dd_skin_log_utf8(buf);
}

char *game_root(const WCHAR *host_path)
{
    static const WCHAR steam[] = L"\\_windows\\win64\\Darkest.exe";
    static const WCHAR nosteam[] = L"\\_windowsnosteam\\win64\\Darkest.exe";
    static const WCHAR heroes[] = L"\\heroes";
    WCHAR *path = allocate(DD_WIN_PATH_CAP, sizeof(WCHAR));
    if (!path)
        return NULL;
    size_t length = 0, root = 0;
    while (length < DD_WIN_PATH_CAP - 1 && host_path[length]) {
        WCHAR c = host_path[length];
        path[length++] = c == L'/' ? L'\\' : c;
    }
    const WCHAR *suffix[] = {steam, nosteam};
    const size_t sizes[] = {ARRAYSIZE(steam) - 1, ARRAYSIZE(nosteam) - 1};
    for (unsigned i = 0; i < ARRAYSIZE(suffix); ++i) {
        if (length > sizes[i] &&
            CompareStringOrdinal(path + length - sizes[i], -1, suffix[i], -1, TRUE) == CSTR_EQUAL) {
            root = length - sizes[i];
            for (size_t j = 0; j < ARRAYSIZE(heroes); ++j)
                path[root + j] = heroes[j];
            DWORD attr = GetFileAttributesW(path);
            if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
                root = 0;
            else
                path[root + 1] = L'\0'; // Retain the separator, including for drive roots.
            break;
        }
    }
    if (!root) {
        DWORD n = GetCurrentDirectoryW(DD_WIN_PATH_CAP, path);
        if (!n || n >= DD_WIN_PATH_CAP) {
            release(path);
            return NULL;
        }
    }
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, NULL, 0, NULL, NULL);
    char *utf8 = allocate((size_t)bytes, 1);
    if (utf8 && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, utf8, bytes, NULL, NULL)) {
        release(utf8);
        utf8 = NULL;
    }
    release(path);
    return utf8;
}

void dd_skin_runtime_init(const WCHAR *host_path, void *host_base,
                          const dd_target targets[DD_TARGET_COUNT],
                          const dd_global globals[DD_GLOBAL_COUNT])
{
    if (enabled(L"DD_SKIN_PROBE_ONLY")) {
        dd_skin_log_utf8("[skin] DD_SKIN_PROBE_ONLY=1, no hooks installed");
        return;
    }
    verbose = enabled(L"DD_SKIN_VERBOSE");
    saved_game_root = game_root(host_path);
    if (!saved_game_root) {
        dd_skin_log_utf8("[skin] game root unavailable, no hooks installed");
        return;
    }

    static const struct {
        dd_target_id id;
        void *detour;
    } hooks[] = {
        {DD_LOAD_RESOURCES, load_resources},
        {DD_SET_PALETTE, set_palette},
        {DD_INIT_SPINE_SPRITES, init_spine_sprites},
        {DD_UPDATE_PREVIEW, update_preview},
        {DD_PLAY_ANIMATION, play_animation},
        {DD_PLAY_FX_ON_SPRITE, play_fx_on_sprite},
        {DD_PLAY_TARGET_FX, play_target_fx},
        {DD_START_TELEPORT_ZOOM, start_teleport_zoom},
        {DD_START_SKILL_ZOOM, start_skill_zoom},
        {DD_PERFORM_FRIENDLY_SKILL_PRESENTATION, perform_friendly_skill_presentation},
        {DD_PLAY_FRIENDLY_ATTACK_FX, play_friendly_attack_fx},
        {DD_PLAY_SKILL_FX, play_skill_fx},
        {DD_SETUP_DEAD_HERO, setup_dead_hero},
        {DD_SETUP_PRISONER, setup_prisoner},
        {DD_GET_SPINE_DATA, get_spine_data},
        {DD_SET_OVERRIDE_DIR, set_override_dir},
        {DD_MOUNT_CAMPAIGN_MODS, mount_campaign_mods},
        {DD_UNMOUNT_CAMPAIGN_MODS, unmount_campaign_mods},
        {DD_STORAGE_ADD_ALT_DIR, storage_add_alt_dir},
        {DD_STORAGE_FIND_FILES_ALT_DIR, storage_find_files_alt_dir},
        {DD_STORAGE_RESOLVE_FILE, storage_resolve_file},
        {DD_UNLOAD_CAMPAIGN, unload_campaign}
    };
    init_actor = TlsAlloc();
    act_out_performer = TlsAlloc();
    sprite_setup = TlsAlloc();
    mount_scope = TlsAlloc();
    if (init_actor == TLS_OUT_OF_INDEXES || act_out_performer == TLS_OUT_OF_INDEXES ||
        sprite_setup == TLS_OUT_OF_INDEXES || mount_scope == TLS_OUT_OF_INDEXES) {
        dd_skin_log_utf8("[skin] TLS allocation failed, no hooks installed");
        goto fail;
    }
    InitializeCriticalSection(&lock);
    for (unsigned i = 0; i < DD_GLOBAL_COUNT; ++i)
        storage[i] = AT(host_base, globals[i].rva);
    for (unsigned i = 0; i < DD_TARGET_COUNT; ++i)
        entry[i] = AT(host_base, targets[i].function.begin_rva);

    // Attach precedes the game's worker threads. Leave every detour in
    // pass-through mode until the entire set is installed.
    for (unsigned i = 0; i < ARRAYSIZE(hooks); ++i) {
        dd_target_id id = hooks[i].id;
        if (!dd_hook_install(entry[id], hooks[i].detour, &entry[id])) {
            dd_hook_error error = dd_hook_last_error();
            bool removed = dd_hook_remove_all();
            report("hook failed", targets[id].name, "error=", error);
            dd_skin_log_utf8(removed ? "[skin] rollback complete" :
                                       "[skin] rollback error, remaining detours disabled");
            DeleteCriticalSection(&lock);
            goto fail;
        }
    }
    runtime_ready = true;
    report("runtime", "ready", "verbose=", verbose);
    report("installed", "runtime", "hooks=", ARRAYSIZE(hooks));
    return;

fail:
    if (mount_scope != TLS_OUT_OF_INDEXES)
        TlsFree(mount_scope);
    if (sprite_setup != TLS_OUT_OF_INDEXES)
        TlsFree(sprite_setup);
    if (act_out_performer != TLS_OUT_OF_INDEXES)
        TlsFree(act_out_performer);
    if (init_actor != TLS_OUT_OF_INDEXES)
        TlsFree(init_actor);
    release(saved_game_root);
    saved_game_root = NULL;
}
