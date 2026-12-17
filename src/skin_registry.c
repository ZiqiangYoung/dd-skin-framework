#include "skin_internal.h"

ClassSkinTable *classes;

ClassSkinTable *registered_class(void *object)
{
    for (ClassSkinTable *c = classes; c; c = c->next) {
        if (c->object == object && c->hash == FIELD(object, DD_ABI_CLASS_HASH, uint32_t))
            return c;
    }
    return NULL;
}

pack_cache *lookup(const ClassSkinTable *c, int32_t index)
{
    return c && index >= 0 && (size_t)index < c->slot_count ? c->slots[index].skin : NULL;
}

size_t palette_count(const directories *v)
{
    return ((uintptr_t)v->end - (uintptr_t)v->begin) / sizeof(directory);
}

// Native palette consumers index the live vector without checking its bounds.
int32_t checked_palette(const ClassSkinTable *c, int32_t index)
{
    size_t count = palette_count((directories *)AT(c->object, DD_ABI_CLASS_PALETTES));
    if (index < 0 || ((size_t)index < c->slot_count && (size_t)index < count))
        return index;
    return count ? c->fallback_palette : -1;
}

// LoadResources builds the native palette search from the base ID.
static const char *base_id(void *object)
{
    const char *base = TEXT_AT(object, DD_ABI_CLASS_BASE_ID);
    return *base ? base : TEXT_AT(object, DD_ABI_CLASS_ID);
}

ClassSkinTable *registered_base_class(const char *id)
{
    for (ClassSkinTable *c = classes; c; c = c->next)
        if (matches_class(base_id(c->object), id))
            return c;
    return NULL;
}

static void free_table(ClassSkinTable *c)
{
    release_skins(c);
    release(c->slots);
    release(c);
}

void clear_registry(void)
{
    EnterCriticalSection(&lock);
    ClassSkinTable *retired = classes;
    classes = NULL;
    clear_bindings();
    LeaveCriticalSection(&lock);

    restore_previews(retired);
    while (retired) {
        ClassSkinTable *c = retired;
        retired = c->next;
        free_table(c);
    }
}

// Build the cache list once, in scan order. Slots from the same pack share
// its resources, even when a later LoadResources moves their indices.
static ClassSkinTable *new_table(void *object, const campaign *state)
{
    ClassSkinTable *c = allocate(1, sizeof(*c));
    if (!c)
        return NULL;
    c->object = object;
    c->hash = FIELD(object, DD_ABI_CLASS_HASH, uint32_t);
    const char *id = base_id(object);
    pack_cache **next = &c->skins;
    for (size_t i = 0; i < state->packs.count; ++i) {
        const dd_skin_pack *pack = &state->packs.packs[i];
        if (!matches_class(id, pack->class_id))
            continue;
        *next = allocate(1, sizeof(**next));
        if (!*next) {
            free_table(c);
            return NULL;
        }
        (*next)->pack = pack;
        next = &(*next)->next;
    }
    return c;
}

static bool same_palettes(const directory *dirs, const palette_binding *slots, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (!equal(dirs[i].path, slots[i].palette.path))
            return false;
    return true;
}

// A reused vector may still contain physical entries from an earlier
// registration. A matching logical name alone always belongs to the base.
static bool pack_directory(const ClassSkinTable *c, const char *path)
{
    for (pack_cache *s = c->skins; s; s = s->next)
        for (size_t j = 0; j < s->pack->slot_count; ++j)
            if (equal(path, s->pack->slots[j].palette_dir))
                return true;
    return false;
}

static bool separator(char ch)
{
    return ch == '/' || ch == '\\';
}

static char ascii_lower(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (char)(ch + 'a' - 'A') : ch;
}

static const char *after_name(const char *path, const char *name, char delimiter)
{
    while (*name)
        if (ascii_lower(*path++) != ascii_lower(*name++))
            return NULL;
    if (delimiter == '/' ? !separator(*path) : *path != delimiter)
        return NULL;
    return path + 1;
}

static bool hidden_base_palette(const char *path, const char *id)
{
    while (separator(*path))
        ++path;
    const char *heroes = after_name(path, "heroes", '/');
    if (!heroes) {
        // Only DLC roots may have intervening directories before heroes/.
        path = after_name(path, "dlc", '/');
        if (!path)
            return false;
        do {
            const char *part = path;
            while (*path && !separator(*path))
                ++path;
            if (!*path || path == part || (path - part == 2 && part[0] == '.' && part[1] == '.'))
                return false;
            heroes = after_name(++path, "heroes", '/');
        } while (!heroes);
    }
    const char *slot = after_name(heroes, id, '/');
    const char *letter = slot ? after_name(slot, id, '_') : NULL;
    return letter && *letter >= 'B' && *letter <= 'D' && separator(letter[1]) && !letter[2];
}

static size_t filter_base_palettes(palette_binding *slots, size_t count, const char *id)
{
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *path = slots[i].palette.path;
        if (hidden_base_palette(path, id))
            continue;
        if (kept != i)
            copy_path(slots[kept].palette.path, sizeof(directory), "", path);
        ++kept;
    }
    // If every base slot was hidden, nothing was overwritten. Keep them all.
    return kept ? kept : count;
}

static bool register_skins(ClassSkinTable *c, directories *dirs)
{
    size_t count = palette_count(dirs), start = 0;
    if (count > INT32_MAX)
        return false;
    const char *id = base_id(c->object);

    // Native LoadResources pushes each discovered directory. It may leave
    // the vector intact, append a fresh base list, or receive a reset vector.
    if (c->slot_count && count >= c->slot_count && same_palettes(dirs->begin, c->slots, c->slot_count)) {
        if (count == c->slot_count)
            return true;
        // A repeated enumeration may start with hidden slots before the
        // first retained directory. A new directory alone extends the base.
        for (size_t i = c->slot_count; i < count; ++i) {
            const char *path = dirs->begin[i].path;
            for (size_t j = 0; j < c->base_count; ++j) {
                if (equal(path, c->slots[j].palette.path)) {
                    start = c->slot_count;
                    break;
                }
            }
            if (start || !hidden_base_palette(path, id))
                break;
        }
    }

    size_t capacity = count - start;
    for (pack_cache *s = c->skins; s; s = s->next) {
        if (s->pack->slot_count > INT32_MAX - capacity)
            return false;
        capacity += s->pack->slot_count;
    }
    palette_binding *slots = allocate(capacity, sizeof(*slots));
    if (capacity && !slots)
        return false;
    size_t base = 0;
    for (size_t i = start; i < count; ++i) {
        const char *path = dirs->begin[i].path;
        if (!pack_directory(c, path))
            copy_path(slots[base++].palette.path, sizeof(directory), "", path);
    }
    base = filter_base_palettes(slots, base, id);
    size_t index = base;
    for (pack_cache *s = c->skins; s; s = s->next) {
        for (size_t j = 0; j < s->pack->slot_count; ++j) {
            const dd_skin_slot *slot = &s->pack->slots[j];
            palette_binding *b = &slots[index++];
            b->skin = s;
            b->anim_tex_dir = slot->anim_tex_dir;
            copy_path(b->palette.path, sizeof(directory), "", slot->palette_dir);
        }
    }

    // Commit only after all storage is ready. PushBack reads a full 512
    // bytes and can move the vector. HeroUIAssets uses these paths verbatim.
    if (base != count) {
        for (size_t i = 0; i < base; ++i)
            copy_path(dirs->begin[i].path, sizeof(directory), "", slots[i].palette.path);
        dirs->end = base ? dirs->begin + base : dirs->begin;
    }
    for (size_t i = base; i < index; ++i)
        GAME(DD_VECTOR512_PUSH_BACK)(dirs, &slots[i].palette);

    release(c->slots);
    c->slots = slots;
    c->base_count = base;
    c->slot_count = index;
    c->fallback_palette = base ? 0 : -1;
    return true;
}

static bool register_class(void *object, const campaign *state)
{
    directories *dirs = (directories *)AT(object, DD_ABI_CLASS_PALETTES);
    ClassSkinTable *c = registered_class(object);
    if (c)
        return register_skins(c, dirs);
    c = new_table(object, state);
    if (!c)
        return false;
    if (!register_skins(c, dirs)) {
        free_table(c);
        return false;
    }
    c->next = classes;
    classes = c;
    return true;
}

void load_resources(void *object, uint8_t load_palettes)
{
    GAME(DD_LOAD_RESOURCES)(object, load_palettes);
    // Both game builds skip the native palette enumeration when this is zero.
    if (!load_palettes || !mounted || !matches_path(TEXT_AT(object, DD_ABI_CLASS_ROOT), "heroes"))
        return;
    campaign *state = pin_campaign();
    if (!state)
        return;
    EnterCriticalSection(&lock);
    if (state == mounted && !register_class(object, state))
        report("registration failed", TEXT_AT(object, DD_ABI_CLASS_ID), "", SIZE_MAX);
    LeaveCriticalSection(&lock);
    release_campaign(state);
}
