#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "log.h"
#else
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "skin_pack.h"
#include "game_abi.h"
#include <stdint.h>

// Separate lifetimes for directory enumeration and the immutable scan result.
typedef struct dd_skin_storage {
    struct dd_skin_storage *next;
    _Alignas(max_align_t) unsigned char data[];
} storage;

// Allocation failure is sticky across local rollbacks, including Art parsing.
typedef struct {
    storage *head;
    bool failed;
} arena;

static void *oom(arena *pool)
{
    pool->failed = true;
    return NULL;
}

static void *allocate(void *context, size_t bytes)
{
    arena *pool = context;
    if (bytes > SIZE_MAX - sizeof(storage))
        return oom(pool);
#ifdef _WIN32
    storage *block = HeapAlloc(GetProcessHeap(), 0, sizeof(storage) + bytes);
#else
    storage *block = malloc(sizeof(storage) + bytes);
#endif
    if (!block)
        return oom(pool);
    block->next = pool->head;
    pool->head = block;
    return block->data;
}

static void *array(arena *pool, size_t count, size_t size)
{
    return count > SIZE_MAX / size ? oom(pool) : allocate(pool, count * size);
}

static void release_to(storage **pool, storage *mark)
{
    while (*pool != mark) {
        storage *head = *pool;
        *pool = head->next;
#ifdef _WIN32
        HeapFree(GetProcessHeap(), 0, head);
#else
        free(head);
#endif
    }
}

static size_t length(const char *s)
{
    size_t n = 0;
    while (s[n])
        ++n;
    return n;
}

static int compare(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

// Match conventional directory names and extensions without changing their spelling.
static const char *after_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        if (lower(*s++) != lower(*prefix++))
            return NULL;
    }
    return s;
}

static bool matches(const char *s, const char *name)
{
    const char *tail = after_prefix(s, name);
    return tail && !*tail;
}

// Game pattern (.*)%s_([A-Z])(\\|/) with the normalized class ID as %s.
static bool slot_path(const char *path, const char *class_id)
{
    size_t n = length(path), m = length(class_id);
    if (!m || n < m + 3 || path[n - 3] != '_' ||
        path[n - 2] < 'A' || path[n - 2] > 'Z' ||
        (path[n - 1] != '/' && path[n - 1] != '\\'))
        return false;
    const char *suffix = path + n - 3 - m;
    for (size_t i = 0; i < m; ++i)
        if (suffix[i] != class_id[i])
            return false;
    return true;
}

static bool ends_with(const char *s, const char *suffix)
{
    size_t n = length(s), m = length(suffix);
    return n >= m && matches(s + n - m, suffix);
}

static bool extension(const char *s, const char *ext)
{
    return *s && ends_with(s + 1, ext);
}

static char *join(arena *pool, const char *a, const char *b, const char *c)
{
    size_t na = length(a), nb = length(b), nc = length(c);
    if (na > SIZE_MAX - nb || na + nb >= SIZE_MAX - nc)
        return oom(pool);
    char *result = allocate(pool, na + nb + nc + 1);
    if (!result)
        return NULL;
    char *p = result;
    while (*a) *p++ = *a++;
    while (*b) *p++ = *b++;
    while (*c) *p++ = *c++;
    *p = 0;
    return result;
}

static char *copy(arena *pool, const char *s)
{
    return join(pool, s, "", "");
}

// Preserve the spelling used by the loader, including drive letters and UNC
// prefixes. Do not resolve symlinks or turn a local MOD into an absolute path.
static char *mod_prefix(arena *pool, const char *root)
{
    char *path = join(pool, root, "/", "");
    if (!path)
        return NULL;
    size_t n = 0;
    for (const char *p = root; *p; ++p) {
        char c = *p == '\\' ? '/' : *p;
        if (c == '/' && n > 1 && path[n - 1] == '/')
            continue;
        path[n++] = c;
    }
    if (!n || path[n - 1] != '/')
        path[n++] = '/';
    path[n] = 0;
    return path;
}

static char *mod_name(arena *pool, const char *prefix)
{
    const char *end = prefix + length(prefix) - 1; // Exclude the trailing slash.
    const char *begin = end;
    while (begin > prefix && begin[-1] != '/')
        --begin;
    char *name = copy(pool, begin);
    if (name)
        name[end - begin] = 0;
    return name;
}

typedef struct entry {
    struct entry *next;
    const char *name, *path;
    bool directory, paired;
} entry;

typedef struct {
    entry *first;
    size_t count;
    const char *unreadable;
} directory;

typedef struct {
    const char *root;
    arena temp, result;
    dd_skin_diagnostic diagnostic;
    void *context;
} scan;

static const char *full_path(scan *s, const char *path, const char *suffix)
{
    char drive = lower(path[0]);
    bool absolute = path[0] == '/' ||
                    (drive >= 'a' && drive <= 'z' && path[1] == ':' && path[2] == '/');
    return join(&s->temp, absolute ? "" : s->root, path, suffix);
}

static bool failed(const scan *s)
{
    return s->temp.failed || s->result.failed;
}

static void default_diagnostic(void *context, const char *path, const char *message)
{
    (void)context;
#ifdef _WIN32
    char line[DD_LOG_LINE_CAP];
    const char *parts[] = {"[skin] ", message, " - ", path};
    size_t n = 0;
    for (size_t i = 0; i < ARRAYSIZE(parts); ++i) {
        for (const char *p = parts[i]; *p && n < sizeof(line) - 1; ++p)
            line[n++] = *p;
    }
    line[n] = 0;
    dd_skin_log_utf8(line);
#else
    fprintf(stderr, "[skin] %s - %s\n", message, path);
#endif
}

static bool report(scan *s, const char *path, const char *message)
{
    if (s->diagnostic)
        s->diagnostic(s->context, *path ? path : s->root, message);
    return false;
}

static bool add_entry(scan *s, directory *dir, const char *parent, const char *name, bool is_dir)
{
    if (!compare(name, ".") || !compare(name, ".."))
        return true;
    entry *item = allocate(&s->temp, sizeof(*item));
    if (!item)
        return false;
    item->name = copy(&s->temp, name);
    item->path = join(&s->temp, parent, name, is_dir ? "/" : "");
    if (!item->name || !item->path)
        return false;
    item->directory = is_dir;
    item->paired = false;
    // Directory sizes are small. Keep all traversal independent of OS enumeration order.
    entry **at = &dir->first;
    while (*at && compare((*at)->name, name) < 0)
        at = &(*at)->next;
    item->next = *at;
    *at = item;
    ++dir->count;
    return true;
}

static entry *find(const directory *dir, const char *name, bool is_dir)
{
    entry *fallback = NULL;
    for (entry *e = dir->first; e; e = e->next) {
        if (e->directory != is_dir)
            continue;
        if (!compare(e->name, name))
            return e;
        if (!fallback && matches(e->name, name))
            fallback = e;
    }
    return fallback;
}

#ifdef _WIN32
static WCHAR *native_path(scan *s, const char *path, const char *suffix)
{
    const char *full = full_path(s, path, suffix);
    if (!full)
        return NULL;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full, -1, NULL, 0);
    if (!n)
        return NULL;
    WCHAR *w = allocate(&s->temp, (size_t)n * sizeof(*w));
    if (!w || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full, -1, w, n))
        return NULL;
    for (int i = 0; i < n; ++i) {
        if (w[i] == L'/')
            w[i] = L'\\';
    }
    return w;
}
#endif

// PROBE defers entry errors until the class qualifies as a skin.
typedef enum { DISCOVERY, MOD_ROOT, PROBE, FILES } listing;

static bool enumerate(scan *s, const char *path, directory *dir, listing scope)
{
    dir->first = NULL;
    dir->count = 0;
    dir->unreadable = NULL;
    bool ok = true;
#ifdef _WIN32
    WCHAR *pattern = native_path(s, path, "*");
    if (!pattern)
        return report(s, path, "cannot encode directory path");
    WIN32_FIND_DATAW data;
    HANDLE search = FindFirstFileW(pattern, &data);
    if (search == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND)
            return true;
        return report(s, path, "cannot open directory");
    }
    do {
        char name[4 * MAX_PATH];
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data.cFileName, -1,
                                 name, sizeof(name), NULL, NULL)) {
            if (scope == MOD_ROOT)
                continue;
            if (scope == PROBE) {
                dir->unreadable = path;
                continue;
            }
            report(s, path, "invalid directory entry encoding");
            if (scope == DISCOVERY)
                continue;
            ok = false;
            break;
        }
        if (scope == MOD_ROOT && !matches(name, "heroes"))
            continue;
        if (!add_entry(s, dir, path, name, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)) {
            ok = false;
            break;
        }
    } while (FindNextFileW(search, &data));
    ok = ok && GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(search);
#else
    const char *full = full_path(s, path, "");
    if (!full)
        return false;
    DIR *stream = opendir(full);
    if (!stream)
        return report(s, path, "cannot open directory");
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(stream);
        if (!item) {
            ok = errno == 0;
            break;
        }
        if (scope == MOD_ROOT && !matches(item->d_name, "heroes"))
            continue;
        struct stat st;
        if (fstatat(dirfd(stream), item->d_name, &st, 0) != 0) {
            const char *bad = join(&s->temp, path, item->d_name, "");
            if (bad && scope == PROBE) {
                dir->unreadable = bad;
                continue;
            }
            if (bad)
                report(s, bad, "cannot inspect directory entry");
            if (bad && scope == DISCOVERY)
                continue;
            ok = false;
            break;
        }
        if ((S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)) &&
            !add_entry(s, dir, path, item->d_name, S_ISDIR(st.st_mode))) {
            ok = false;
            break;
        }
    }
    closedir(stream);
#endif
    return ok || report(s, path, "directory enumeration failed");
}

typedef struct {
    char *data;
    size_t size;
} file_text;

// Only Art and atlas files need text. For skeletons and PNGs, verify read access.
static bool read_file(scan *s, const char *path, file_text *text)
{
    bool ok = false;
#ifdef _WIN32
    WCHAR *full = native_path(s, path, "");
    if (!full)
        return report(s, path, "cannot encode file path");
    HANDLE file = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return report(s, path, "cannot open file");
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0)
        goto done;
    uint64_t total = (uint64_t)size.QuadPart;
#else
    const char *full = full_path(s, path, "");
    if (!full)
        return false;
    int file = open(full, O_RDONLY);
    if (file == -1)
        return report(s, path, "cannot open file");
    struct stat st;
    if (fstat(file, &st) || !S_ISREG(st.st_mode) || st.st_size < 0)
        goto done;
    uint64_t total = (uint64_t)st.st_size;
#endif
    if (!text) {
        ok = true;
        goto done;
    }
    if (total > PTRDIFF_MAX)
        goto done;
    text->size = (size_t)total;
    text->data = allocate(&s->temp, text->size + 1);
    if (!text->data)
        goto done;
    text->data[text->size] = 0;
    for (size_t pos = 0; pos < text->size;) {
        size_t remaining = text->size - pos;
#ifdef _WIN32
        DWORD want = remaining > MAXDWORD ? MAXDWORD : (DWORD)remaining;
        DWORD got;
        if (!ReadFile(file, text->data + pos, want, &got, NULL) || !got)
            goto done;
#else
        ssize_t got = read(file, text->data + pos, remaining);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            goto done;
#endif
        pos += (size_t)got;
    }
    ok = true;
done:
#ifdef _WIN32
    CloseHandle(file);
#else
    close(file);
#endif
    return ok || report(s, path, "cannot read file");
}

// Names point into the mutable atlas text in the per-class temporary arena.
typedef struct page {
    const char *name;
    struct page *next;
} page;

static bool atlas_pages(scan *s, const char *path, page **pages)
{
    file_text text;
    if (!read_file(s, path, &text))
        return false;
    char *p = text.data, *end = p + text.size;
    // Skip an optional UTF-8 BOM (EF BB BF).
    if (text.size >= 3 && (unsigned char)p[0] == 0xef && (unsigned char)p[1] == 0xbb &&
        (unsigned char)p[2] == 0xbf)
        p += 3;

    // Spine 2.1 starts a page at the first nonblank line of each block.
    // Region names inside the block can themselves look like filenames.
    bool first = true, any = false;
    while (p < end) {
        char *line = p;
        while (p < end && *p != '\r' && *p != '\n') {
            if (!*p)
                return report(s, path, "NUL in atlas");
            ++p;
        }
        char *tail = p;
        if (p < end && *p++ == '\r' && p < end && *p == '\n')
            ++p;
        while (line < tail && (*line == ' ' || *line == '\t'))
            ++line;
        while (tail > line && (tail[-1] == ' ' || tail[-1] == '\t'))
            --tail;
        if (line == tail) {
            first = true;
            continue;
        }
        if (!first)
            continue;
        *tail = 0;
        if (!extension(line, ".png"))
            return report(s, path, "expected a PNG page in atlas");
        for (const char *q = line; *q; ++q) {
            if (*q == '/' || *q == '\\' || *q == ':' || (unsigned char)*q < ' ')
                return report(s, path, "atlas page must be a local filename");
        }
        page *item = allocate(&s->temp, sizeof(*item));
        if (!item)
            return false;
        item->name = line;
        item->next = *pages;
        *pages = item;
        first = false;
        any = true;
    }
    return any || report(s, path, "atlas has no PNG pages");
}

static bool check_pages(scan *s, const page *pages, const char *dir, const directory *files)
{
    for (const page *p = pages; p; p = p->next) {
        // The game appends the literal page name. A case-insensitive fallback
        // from find() would not resolve on a case-sensitive filesystem.
        const entry *file = find(files, p->name, false);
        bool too_long = length(dir) + length(p->name) >= DD_ABI_RESOURCE_CAP;
        if (too_long || !file || compare(file->name, p->name)) {
            const char *path = join(&s->temp, dir, p->name, "");
            if (!path)
                return false;
            return report(s, path, too_long ?
                          "atlas PNG path exceeds 255 bytes" : "atlas PNG missing or case mismatch");
        }
        if (!read_file(s, file->path, NULL))
            return false;
    }
    return true;
}

// Accept a bare filename or a dot-delimited suffix, e.g. idle.skel or hero.idle.skel.
static bool skeleton_file(const char *file, const char *name)
{
    size_t n = length(file), m = length(name);
    return n >= m && (n == m || file[n - m - 1] == '.') && matches(file + n - m, name);
}

// Only custom animations supply atlas pages to check in each slot.
static bool check_slot_pages(scan *s, const dd_skin_pack *pack, const page *pages)
{
    for (size_t i = 0; i < pack->slot_count; ++i) {
        const char *dir = pack->slots[i].anim_tex_dir;
        storage *mark = s->temp.head;
        directory files;
        bool ok = enumerate(s, dir, &files, FILES) && check_pages(s, pages, dir, &files);
        release_to(&s->temp.head, mark);
        if (!ok)
            return false;
    }
    return true;
}

// Either file type commits the layer to full validation, including lone atlases.
static bool skeletons(scan *s, const entry *folder, dd_skin_pack *pack, bool animation)
{
    if (!folder)
        return true;
    directory files;
    if (!enumerate(s, folder->path, &files, FILES))
        return false;
    static const char skel_ext[] = ".skel";
    size_t skels = 0, atlases = 0;
    const entry *idle = NULL, *dead = NULL;
    for (const entry *e = files.first; e; e = e->next) {
        if (e->directory)
            continue;
        if (extension(e->name, skel_ext)) {
            ++skels;
            if (animation && skeleton_file(e->name, "idle.skel")) {
                if (idle)
                    return report(s, folder->path, "multiple idle skeletons");
                idle = e;
            }
            if (animation && skeleton_file(e->name, "dead.skel")) {
                if (dead)
                    return report(s, folder->path, "multiple dead skeletons");
                dead = e;
            }
        } else if (extension(e->name, ".atlas")) {
            ++atlases;
        } else {
            continue;
        }
        if (length(e->path) >= DD_ABI_RESOURCE_CAP)
            return report(s, e->path, "skeleton or atlas path exceeds 255 bytes");
    }
    if (skels != atlases)
        return report(s, folder->path, "unpaired skeleton or atlas");
    if (!skels)
        return true;
    if (animation && !idle)
        return report(s, folder->path, "missing idle skeleton");
    dd_skin_skeleton *items = array(&s->result, skels, sizeof(*items));
    if (!items)
        return false;
    page *pages = NULL;
    size_t count = 0;
    bool combat = false, walk = false;
    for (const entry *e = files.first; e; e = e->next) {
        if (e->directory || !extension(e->name, skel_ext))
            continue;
        char *stem = copy(&s->temp, e->name);
        if (!stem)
            return false;
        stem[length(stem) - (sizeof(skel_ext) - 1)] = 0;
        const char *atlas_name = join(&s->temp, stem, ".atlas", "");
        if (!atlas_name)
            return false;
        entry *atlas = find(&files, atlas_name, false);
        if (!atlas)
            return report(s, e->path, "missing matching atlas");
        if (atlas->paired)
            return report(s, atlas->path, "multiple skeletons match one atlas");
        atlas->paired = true;
        if (!read_file(s, e->path, NULL) || !atlas_pages(s, atlas->path, &pages))
            return false;
        const char *name = stem;
        for (const char *p = stem; *p; ++p) {
            if (*p == '.')
                name = p + 1;
        }
        dd_skin_skeleton *item = &items[count++];
        item->name = copy(&s->result, name);
        item->skel_path = copy(&s->result, e->path);
        item->atlas_path = copy(&s->result, atlas->path);
        if (!item->name || !item->skel_path || !item->atlas_path)
            return false;
        if (e == idle)
            pack->idle_skel = item->skel_path;
        if (e == dead)
            pack->dead_skel = item->skel_path;
        combat |= matches(name, "combat");
        walk |= matches(name, "walk");
    }
    if (!animation) {
        pack->fx = items;
        pack->fx_count = count;
        return check_pages(s, pages, folder->path, &files);
    }
    if (!combat || !walk)
        return report(s, folder->path, "missing required combat or walk skeleton");
    pack->anim = items;
    pack->anim_count = count;
    return check_slot_pages(s, pack, pages);
}

static bool scan_slots(scan *s, const directory *assets, dd_skin_pack *pack)
{
    size_t count = 0;
    for (const entry *e = assets->first; e; e = e->next)
        if (e->directory && slot_path(e->path, pack->class_id))
            ++count;
    if (!count)
        return false;
    dd_skin_slot *slots = array(&s->result, count, sizeof(*slots));
    if (!slots)
        return false;
    const char *missing = NULL;
    size_t prefix_length = length(pack->mod_root);
    for (const entry *e = assets->first; e; e = e->next) {
        if (!e->directory || !slot_path(e->path, pack->class_id))
            continue;
        storage *mark = s->temp.head;
        directory palette;
        if (!enumerate(s, e->path, &palette, PROBE))
            return false;
        const entry *anim = find(&palette, "anim", true);
        if (!anim) {
            missing = e->path;
        } else {
            if (prefix_length >= DD_ABI_DIRECTORY_CAP)
                return report(s, pack->mod_root, "MOD directory exceeds 511 bytes");
            if (length(anim->path) >= DD_ABI_DIRECTORY_CAP)
                return report(s, e->path, "palette directory with anim/ exceeds 511 bytes");
            dd_skin_slot *slot = &slots[pack->slot_count++];
            slot->palette_dir = copy(&s->result, e->path);
            slot->anim_tex_dir = copy(&s->result, anim->path);
            if (!slot->palette_dir || !slot->anim_tex_dir)
                return false;
            slot->logical_palette_dir = slot->palette_dir + prefix_length;
        }
        release_to(&s->temp.head, mark);
    }
    // Portrait-only classes are ignored. Once a slot has textures, validate
    // all matching slots together, regardless of their enumeration order.
    if (!pack->slot_count)
        return false;
    if (missing)
        return report(s, missing, "missing slot anim directory");
    pack->slots = slots;
    return true;
}

typedef struct {
    size_t index;
    const char *root;
    directory heroes;
} mod_directory;

static bool scan_class(scan *s, const mod_directory *mod, const entry *hero, dd_skin_pack *pack)
{
    directory assets;
    if (!enumerate(s, hero->path, &assets, PROBE))
        return false;
    const char *info = join(&s->temp, hero->name, ".info.darkest", "");
    if (!info || find(&assets, info, false))
        return false;
    char *id = copy(&s->result, hero->name);
    if (!id)
        return false;
    for (char *p = id; *p; ++p)
        *p = lower(*p);

    // A rejected class may have filled this same result entry.
    *pack = (dd_skin_pack){.mod_index = mod->index, .class_id = id,
                           .mod_root = copy(&s->result, mod->root)};
    if (!pack->mod_root || !scan_slots(s, &assets, pack))
        return false;
    if (assets.unreadable)
        return report(s, assets.unreadable, "cannot inspect directory entry");

    pack->pack_name = mod_name(&s->result, mod->root);
    if (!pack->pack_name ||
        !skeletons(s, find(&assets, "anim", true), pack, true) ||
        !skeletons(s, find(&assets, "fx", true), pack, false))
        return false;

    const char *art_name = join(&s->temp, hero->name, ".art.darkest", "");
    if (!art_name)
        return false;
    const entry *art = find(&assets, art_name, false);
    pack->has_art = art != NULL;
    if (art) {
        if (length(art->path) >= DD_ABI_RESOURCE_CAP)
            return report(s, art->path, "Art path exceeds 255 bytes");
        file_text text;
        if (!read_file(s, art->path, &text))
            return false;
        const char *error;
        pack->art = dd_art_parse_ex(text.data, text.size, allocate, &s->result, &error);
        if (!pack->art)
            return report(s, art->path, error);
    }

    return true;
}

static bool discover_mods(scan *s, const char *const *roots, size_t mod_count,
                          dd_skin_pack_list *list)
{
    if (!mod_count)
        return true;
    // Keep the supplied priority order, sorting only within each MOD.
    mod_directory *mods = array(&s->temp, mod_count, sizeof(*mods));
    if (!mods)
        return false;
    size_t count = 0, capacity = 0;
    for (size_t i = 0; i < mod_count; ++i) {
        if (!roots[i] || !*roots[i])
            continue;
        mod_directory *mod = &mods[count];
        mod->index = i;
        mod->root = mod_prefix(&s->temp, roots[i]);
        if (!mod->root)
            return false;
        directory children;
        if (!enumerate(s, mod->root, &children, MOD_ROOT)) {
            if (failed(s))
                return false;
            continue;
        }
        const entry *heroes = find(&children, "heroes", true);
        if (!heroes)
            continue;
        if (!enumerate(s, heroes->path, &mod->heroes, DISCOVERY)) {
            if (failed(s))
                return false;
            continue;
        }
        if (capacity > SIZE_MAX - mod->heroes.count)
            return report(s, mod->root, "too many classes");
        capacity += mod->heroes.count;
        ++count;
    }
    if (!capacity)
        return true;
    dd_skin_pack *items = array(&s->result, capacity, sizeof(*items));
    if (!items)
        return false;
    list->packs = items;
    for (size_t i = 0; i < count; ++i) {
        for (const entry *hero = mods[i].heroes.first; hero; hero = hero->next) {
            if (!hero->directory)
                continue;
            dd_skin_pack *pack = &items[list->count];
            storage *discovery = s->temp.head, *prior = s->result.head;
            bool ok = scan_class(s, &mods[i], hero, pack);
            release_to(&s->temp.head, discovery);
            if (failed(s))
                return false;
            if (ok)
                ++list->count;
            else
                release_to(&s->result.head, prior);
        }
    }
    return true;
}

void dd_skin_packs_free(dd_skin_pack_list *list)
{
    if (!list)
        return;
    release_to(&list->storage, NULL);
    list->packs = NULL;
    list->count = 0;
}

bool dd_skin_packs_scan_mods_ex(const char *game_root, const char *const *mod_roots,
                                size_t mod_count, dd_skin_pack_list *list,
                                dd_skin_diagnostic diagnostic, void *context)
{
    if (!list)
        return false;
    list->storage = NULL;
    list->packs = NULL;
    list->count = 0;
    if (!game_root || !*game_root || (mod_count && !mod_roots))
        return false;
    scan s = {.diagnostic = diagnostic, .context = context};
    char last = game_root[length(game_root) - 1];
    bool separator = last == '/';
#ifdef _WIN32
    separator = separator || last == '\\';
#endif
    s.root = join(&s.temp, game_root, separator ? "" : "/", "");
    bool ok = s.root && discover_mods(&s, mod_roots, mod_count, list);
    if (failed(&s)) {
        report(&s, game_root, "skin scan allocation failed");
        ok = false;
    }
    release_to(&s.temp.head, NULL);
    list->storage = s.result.head;
    if (!ok || !list->count)
        dd_skin_packs_free(list);
    return ok;
}

bool dd_skin_packs_scan_mods(const char *game_root, const char *const *mod_roots,
                             size_t mod_count, dd_skin_pack_list *list)
{
    return dd_skin_packs_scan_mods_ex(game_root, mod_roots, mod_count, list,
                                      default_diagnostic, NULL);
}
