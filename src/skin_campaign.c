#include "skin_internal.h"

// Storage runs on IO threads, sometimes while a game callback is waiting
// for them. Pin one immutable scan per operation. This lock protects only
// publication and the initial reference, never a game call or a disk access.
static SRWLOCK campaign_lock = SRWLOCK_INIT;
_Atomic(campaign *) mounted;

campaign *pin_campaign(void)
{
    AcquireSRWLockShared(&campaign_lock);
    campaign *state = mounted;
    if (state)
        InterlockedIncrement(&state->refs);
    ReleaseSRWLockShared(&campaign_lock);
    return state;
}

void release_campaign(campaign *state)
{
    if (!state || InterlockedDecrement(&state->refs))
        return;
    dd_skin_packs_free(&state->packs);
    for (size_t i = 0; i < state->count; ++i)
        release((void *)state->mounted_mods[i]);
    release(state->mounted_mods);
    release(state);
}

static void clear_campaign(void)
{
    // Stop new readers before detaching the registry. In-flight IO retains
    // its own reference and never has to wait for sprite or handle teardown.
    AcquireSRWLockExclusive(&campaign_lock);
    campaign *state = mounted;
    mounted = NULL;
    ReleaseSRWLockExclusive(&campaign_lock);
    if (!state)
        return;
    clear_registry();
    release_campaign(state);
}

void unload_campaign(void *app)
{
    if (mounted)
        clear_campaign();
    GAME(DD_UNLOAD_CAMPAIGN)(app);
}

static bool capture_root(campaign *state, const char *root)
{
    if (state->count == state->capacity) {
        size_t capacity = state->capacity ? 2 * state->capacity : 8;
        const char **roots = allocate(capacity, sizeof(*roots));
        if (!roots)
            return false;
        for (size_t i = 0; i < state->count; ++i)
            roots[i] = state->mounted_mods[i];
        release(state->mounted_mods);
        state->mounted_mods = roots;
        state->capacity = capacity;
    }
    size_t n = 0;
    while (root[n])
        ++n;
    char *path = allocate(n + 2, 1);
    if (!path)
        return false;
    n = 0;
    while (*root) {
        char ch = *root++;
        if (ch == '\\')
            ch = '/';
        if (ch != '/' || n < 2 || path[n - 1] != '/')
            path[n++] = ch;
    }
    if (path[n - 1] != '/')
        path[n++] = '/';
    path[n] = 0;
    state->mounted_mods[state->count++] = path;
    return true;
}

void storage_add_alt_dir(void *manager, uint8_t unused, const char *root, void *tree)
{
    campaign *state = runtime_ready ? TlsGetValue(mount_scope) : NULL;
    if (state && !state->failed && root && *root && !capture_root(state, root))
        state->failed = true; // A partial order could bind the wrong provider.
    GAME(DD_STORAGE_ADD_ALT_DIR)(manager, unused, root, tree);
}

void mount_campaign_mods(void *app)
{
    if (!runtime_ready) {
        GAME(DD_MOUNT_CAMPAIGN_MODS)(app);
        return;
    }
    clear_campaign();
    campaign *state = allocate(1, sizeof(*state));
    if (state)
        state->refs = 1;
    void *previous = TlsGetValue(mount_scope);
    bool capturing = TlsSetValue(mount_scope, state);
    GAME(DD_MOUNT_CAMPAIGN_MODS)(app);
    TlsSetValue(mount_scope, previous); // MountDLCs and modes are outside this scope.

    if (!state || !capturing || state->failed ||
        !dd_skin_packs_scan_mods(saved_game_root, state->mounted_mods, state->count, &state->packs)) {
        dd_skin_log_utf8("[skin] campaign scan failed, using native assets");
        release_campaign(state);
        return;
    }
    report("campaign", "mounted", "packs=", state->packs.count);
    AcquireSRWLockExclusive(&campaign_lock);
    mounted = state;
    ReleaseSRWLockExclusive(&campaign_lock);
}

void unmount_campaign_mods(void *app)
{
    GAME(DD_UNMOUNT_CAMPAIGN_MODS)(app);
    if (runtime_ready)
        clear_campaign();
}

static char ascii_lower(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (char)(ch + 'a' - 'A') : ch;
}

static bool separator(char ch)
{
    return ch == '/' || ch == '\\';
}

// Compare normalized components without changing the original path passed
// to the VFS. A trailing separator is optional on a directory.
static const char *skip_slashes(const char *p)
{
    while (separator(*p))
        ++p;
    return p;
}

static const char *strip_directory(const char *path, const char *dir)
{
    while (*dir) {
        if (separator(*dir)) {
            dir = skip_slashes(dir);
            if (!*dir)
                break;
            if (!separator(*path))
                return NULL;
            path = skip_slashes(path);
        } else if (ascii_lower(*dir++) != ascii_lower(*path++)) {
            return NULL;
        }
    }
    return !*path || separator(*path) ? skip_slashes(path) : NULL;
}

bool matches_path(const char *path, const char *dir)
{
    const char *tail = strip_directory(path, dir);
    return tail && !*tail;
}

bool matches_class(const char *a, const char *b)
{
    while (*a && ascii_lower(*a) == ascii_lower(*b)) {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

// Only logical requests enter the filter. An explicit MOD path already
// selects its provider and must reach the original storage implementation.
typedef enum { VISIBLE, ANCESTOR, HIDDEN } visibility;

static visibility classify(const campaign *state, const char *root, const char *logical)
{
    const char *id = *logical ? strip_directory(logical, "heroes") : "";
    if (!id)
        return VISIBLE;
    for (size_t i = 0; i < state->packs.count; ++i) {
        const dd_skin_pack *pack = &state->packs.packs[i];
        const char *file = *id ? strip_directory(id, pack->class_id) : "";
        if (!file || (root && !matches_path(root, pack->mod_root)))
            continue;
        if (!*file)
            return ANCESTOR;
        if (strip_directory(file, "anim") || strip_directory(file, "fx"))
            return HIDDEN;
        const char *suffix = file, *name = pack->class_id;
        while (*name && *name == ascii_lower(*suffix)) {
            ++name;
            ++suffix;
        }
        if (!*name && matches_class(suffix, ".art.darkest"))
            return HIDDEN;
        for (size_t j = 0; j < pack->slot_count; ++j)
            if (strip_directory(logical, pack->slots[j].logical_palette_dir))
                return HIDDEN;
    }
    return VISIBLE;
}

static const void *alt_dir(void *device, size_t index)
{
    const void *dirs = AT(device, DD_ABI_STORAGE_DEVICE_ALT_DIRS);
    const uint8_t *begin = PTR(dirs, DD_ABI_VECTOR_BEGIN);
    const uint8_t *end = PTR(dirs, DD_ABI_VECTOR_END);
    size_t count = ((uintptr_t)end - (uintptr_t)begin) / DD_ABI_ALT_DIR_SIZE;
    return index < count ? begin + index * DD_ABI_ALT_DIR_SIZE : NULL;
}

void storage_resolve_file(void *unused, void *device, const char *path, void *out)
{
    const char *logical = path ? skip_slashes(path) : "";
    campaign *state = mounted && strip_directory(logical, "heroes") ? pin_campaign() : NULL;
    if (!state || classify(state, NULL, logical) != HIDDEN) {
        release_campaign(state);
        GAME(DD_STORAGE_RESOLVE_FILE)(unused, device, path, out);
        return;
    }

    typedef uint32_t (*get_size_fn)(void *, const char *);
    char *selected = (char *)out + DD_ABI_RESOLVE_DEVICE_PATH;
    uint32_t size = 0;
    for (size_t i = 0; !size; ++i) {
        const void *alt = alt_dir(device, i);
        if (!alt)
            break;
        const char *root = TEXT_AT(alt, DD_ABI_ALT_DIR_PATH);
        if (classify(state, root, logical) == HIDDEN ||
            !copy_path(selected, DD_ABI_DIRECTORY_CAP, root, path))
            continue;
        void *tree = PTR(alt, DD_ABI_ALT_DIR_VFS_TREE);
        if (tree) {
            const void *file = GAME(DD_VFS_TREE_LOOKUP)(AT(tree, DD_ABI_VFS_TREE_ROOT), path);
            if (file)
                size = FIELD(file, DD_ABI_VFS_FILE_SIZE, uint32_t);
        } else {
            // ResolveFile always calls the owning device, unlike enumeration.
            size = ((get_size_fn)PTR(*(void **)device, DD_ABI_STORAGE_VT_GET_FILE_SIZE))(device, selected);
        }
    }
    if (!size) {
        copy_path(selected, DD_ABI_DIRECTORY_CAP, "", path);
        size = ((get_size_fn)PTR(*(void **)device, DD_ABI_STORAGE_VT_GET_FILE_SIZE))(device, path);
    }
    copy_path((char *)out + DD_ABI_RESOLVE_REQUEST_PATH, DD_ABI_DIRECTORY_CAP, "", path);
    copy_path((char *)out + DD_ABI_RESOLVE_DEVICE_NAME, DD_ABI_RESOLVE_DEVICE_CAP, "",
              TEXT_AT(device, DD_ABI_STORAGE_DEVICE_NAME));
    FIELD(out, DD_ABI_RESOLVE_FILE_SIZE, uint32_t) = size;
    release_campaign(state);
}

typedef struct {
    char path[DD_ABI_RESOURCE_CAP];
} file_path;

typedef struct {
    file_path *begin, *end, *cap;
} file_paths;

enum { NAME_ONLY = 0, FULL_PATH = 1, RELATIVE_PATH = 2 };

// An ancestor query can return full paths, logical paths or names relative
// to the requested directory. Never match "heroes/" in an unrelated subtree.
static bool hidden_result(const campaign *state, const char *root, const char *dir, const char *path)
{
    if (*path == '>')
        ++path;
    const char *logical = strip_directory(path, root);
    if (!logical)
        logical = skip_slashes(path);
    char joined[DD_ABI_DIRECTORY_CAP + DD_ABI_RESOURCE_CAP + 1];
    if (*dir && !strip_directory(logical, "heroes")) {
        size_t n = 0;
        while (dir[n] && n < DD_ABI_DIRECTORY_CAP) {
            joined[n] = dir[n];
            ++n;
        }
        joined[n++] = '/';
        copy_path(joined + n, sizeof(joined) - n, "", logical);
        logical = joined;
    }
    return classify(state, root, logical) == HIDDEN;
}

static void copy_record(file_path *to, const file_path *from)
{
    for (size_t i = 0; i < sizeof(to->path); ++i)
        to->path[i] = from->path[i];
}

// Mirror FindFilesInAltDir's full-path merge only after filtering. With
// flags & 1, an exact logical match is removed and appended at the end.
static void merge_record(file_paths *v, const file_path *item, const char *root,
                         uint32_t mode, uint32_t flags)
{
    const char *key = mode == FULL_PATH ? strip_directory(item->path, root) : NULL;
    if (!key || !*key)
        key = item->path;
    for (file_path *p = v->begin; p != v->end; ++p) {
        if (mode != FULL_PATH) {
            if (equal(p->path, key))
                return;
            continue;
        }
        const char *match = p->path;
        while (*match) {
            size_t n = 0;
            while (key[n] && match[n] == key[n])
                ++n;
            if (!key[n])
                break;
            ++match;
        }
        if (!*match)
            continue;
        if (!(flags & 1)) {
            copy_record(p, item);
            return;
        }
        if (match == p->path) {
            --v->end;
            for (; p != v->end; ++p)
                copy_record(p, p + 1);
        }
        break;
    }
    copy_record(v->end++, item);
}

void storage_find_files_alt_dir(void *unused, void *out, void *device, uint32_t index,
                                const char *directory, const char *filter,
                                uint32_t mode, int32_t depth, uint32_t flags)
{
    const char *dir = directory ? skip_slashes(directory) : "";
    const char *id = mounted ? strip_directory(dir, "heroes") : NULL;
    campaign *state = mounted && (id || !*dir) ? pin_campaign() : NULL;
    const void *alt = state ? alt_dir(device, index) : NULL;
    const char *root = alt ? TEXT_AT(alt, DD_ABI_ALT_DIR_PATH) : NULL;
    visibility action = root ? classify(state, root, dir) : VISIBLE;
    if (action == VISIBLE)
        goto passthrough;
    if (action == HIDDEN) {
        release_campaign(state);
        return;
    }

    file_paths *v = out;
    size_t prior = ((uintptr_t)v->end - (uintptr_t)v->begin) / sizeof(file_path);
    // The native full-path merge can overwrite or erase prior results, and
    // only the game may reallocate this vector. Reserve the prefix as empty
    // entries, then merge the filtered suffix back into the restored prefix.
    // Recursive name-only queries need the relative path until this point.
    bool names = mode == NAME_ONLY && depth > 0;
    bool merge = mode == FULL_PATH || names;
    file_path *saved = NULL;
    if (merge && prior) {
        saved = allocate(prior, sizeof(*saved));
        if (!saved) {
            release_campaign(state);
            return;
        }
        for (size_t i = 0; i < prior; ++i) {
            copy_record(&saved[i], &v->begin[i]);
            v->begin[i].path[0] = 0;
        }
    }
    GAME(DD_STORAGE_FIND_FILES_ALT_DIR)(unused, out, device, index, directory, filter,
                                        names ? RELATIVE_PATH : mode, depth, flags);
    if (saved) {
        for (size_t i = 0; i < prior; ++i)
            copy_record(&v->begin[i], &saved[i]);
        release(saved);
    }
    file_path *end = v->end;
    v->end = prior ? v->begin + prior : v->begin;
    for (file_path *p = v->end; p != end; ++p) {
        if (hidden_result(state, root, dir, p->path))
            continue;
        if (names) {
            const char *name = p->path;
            for (const char *q = name; *q; ++q)
                if (separator(*q) && q[1])
                    name = q + 1;
            copy_path(p->path, sizeof(p->path), "", name);
        }
        if (merge)
            merge_record(v, p, root, mode, flags);
        else
            copy_record(v->end++, p);
    }
    release_campaign(state);
    return;

passthrough:
    release_campaign(state);
    GAME(DD_STORAGE_FIND_FILES_ALT_DIR)(unused, out, device, index, directory, filter, mode, depth, flags);
}
