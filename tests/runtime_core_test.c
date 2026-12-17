// Exercise the production detours directly, substituting only the game entry
// points and globals. runtime_attach_test checks installation on both PE builds.
#include "skin_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "runtime core line %d: %s\n", __LINE__, #x); \
    exit(1); \
} } while (0)

#define PACK_A "ZIMIK-SKIN-Crusader"
#define PACK_B "ZIMIK-SKIN-Crusader-B"
#define HOUND "ZIMIK-SKIN-Houndmaster"
#define FLAG "Test-Flagellant"
#define DLC "dlc/580100_crimson_court/features/flagellant/heroes/flagellant/"
#define FLAG_SLOT "mods/" FLAG "/heroes/FLAGELLANT/ZIMIK_flagellant_A/"

// Independent Win64 layouts. An incorrect production offset must not move the
// corresponding mock field. MOCK_CLASS is extra storage for the mock getter.
enum {
    MOCK_OBJECT_SIZE = 0x1400, MOCK_CLASS = 0x1320,
    MOCK_GET_CLASS_SLOT = 6, MOCK_REFRESH_SLOT = 8,
    MOCK_ACTOR_SKILL = 0x8e0, MOCK_ACTOR_PALETTE = 0xb68,
    MOCK_ACTOR_ANIM = 0x10c0, MOCK_ACTOR_FX = 0x10c8, MOCK_ACTOR_MODE = 0x1248,
    MOCK_CLASS_ID = 0x08, MOCK_CLASS_HASH = 0xd4, MOCK_CLASS_ANIM = 0xe0,
    MOCK_CLASS_FX = 0xf8, MOCK_CLASS_SHARED = 0x240, MOCK_CLASS_ANIM_PATHS = 0x5b0,
    MOCK_CLASS_FX_PATHS = 0x5c8, MOCK_CLASS_PALETTES = 0x5e0,
    MOCK_CLASS_ROOT = 0x9f8, MOCK_CLASS_MODES = 0xb38,
    MOCK_MODE_SIZE = 0x90, MOCK_MODE_ID = 0x20,
    MOCK_UI_LEFT = 0, MOCK_UI_PARENT = 8, MOCK_UI_RIGHT = 0x10,
    MOCK_UI_NIL = 0x19, MOCK_UI_HASH = 0x20, MOCK_UI_IDLE = 0x60,
    MOCK_VECTOR_END = 8, MOCK_VECTOR_CAP = 0x10
};
enum {
    MOCK_SKILL_ID = 0x08, MOCK_SKILL_ANIM = 0x9c, MOCK_SKILL_FX = 0xdc,
    MOCK_HIT = 0x11c, MOCK_HIT_HEAD = 0x15c, MOCK_HIT_CHEST = 0x19c,
    MOCK_MISS = 0x1dc, MOCK_MISS_HEAD = 0x21c, MOCK_MISS_CHEST = 0x25c,
    MOCK_IS_MOVE = 0x3ac, MOCK_IS_RIPOSTE = 0x3ad
};
enum {
    MOCK_SKELETON = 0x10, MOCK_ANIMATION_STATE = 0x18,
    MOCK_SPRITE_PARTS = 0x20, MOCK_EVENT_MAP = 0x50, MOCK_EVENT_HEAD = 0x58,
    MOCK_EVENT_KEY = 0x10, MOCK_CALLBACKS = 0x18, MOCK_CALLBACK_END = 0x20,
    MOCK_CALLBACK_CAP = 0x28, MOCK_CAPTURE = 8, MOCK_IMPL = 0x38, MOCK_SLOT_SIZE = 0x40
};

// Four raw vanilla slots (filtered to A), two recolours, one slot from A and three from B.
enum { RAW_BASE = 4, BASE = 1, RECOLOUR = BASE, FIRST_PACK = BASE + 2, SECOND_PACK, TOTAL = SECOND_PACK + 3 };
enum { TEST_MODE = 42, CASTER_FLAGS = 17, CASTER_RESULT = 37 };
#define CLASS_HASH_BASE UINT32_C(0xe00000f1)

static _Alignas(8) uint8_t crusader[MOCK_OBJECT_SIZE], hound[MOCK_OBJECT_SIZE], corpse[MOCK_OBJECT_SIZE];
static _Alignas(8) uint8_t hero[MOCK_OBJECT_SIZE], companion[MOCK_OBJECT_SIZE], hunter[MOCK_OBJECT_SIZE];
static _Alignas(8) uint8_t penitent[MOCK_OBJECT_SIZE], skill[1024], flag_node[128];
static _Alignas(8) uint8_t head[128], branch[128], node[128], modes[2 * MOCK_MODE_SIZE];
static void *vtbl[16], *tree = head, *manager = branch, *resource_manager = modes, *flagellant;
static directory paths[] = {{"heroes/crusader/anim/"}, {"dlc/test/heroes/houndmaster/anim/"},
                            {DLC "anim/flagellant.sprite.idle.skel"}};
static directory palettes[ARRAYSIZE(paths)][16];
static handle vanilla_anim[ARRAYSIZE(paths)], vanilla_fx[4], hound_fx[2];
static handle shared[16], flag_fx, flag_shared[8];
static unsigned anim_loads, fx_loads, ensures, refreshes, destroyed, previews, stock_previews;
static unsigned caster_calls, stock_calls, timelines, played;
static const char *last_animation, *last_caster;
static void *last_caster_sprite, *expected_class;
static pack_cache *expected_skin;
static const char *expected_names[3], *expected_bones[3];
static bool fail_asset, fail_single, fail_clone;
static const handles *fail_vector;

static void *get_class(void *actor)
{
    return PTR(actor, MOCK_CLASS);
}

static void refresh(void *actor)
{
    CHECK(actor && PTR(actor, 0) == vtbl);
    // Refresh can immediately dispatch a skill. Both sprites must already match.
    ClassSkinTable *c = registered_class(get_class(actor));
    pack_cache *s = lookup(c, FIELD(actor, MOCK_ACTOR_PALETTE, int32_t));
    CHECK(c && PTR(actor, MOCK_ACTOR_ANIM) && PTR(actor, MOCK_ACTOR_FX));
    CHECK(owner(PTR(actor, MOCK_ACTOR_ANIM)) == (s && s->pack->anim_count ? s : NULL));
    CHECK(owner(PTR(actor, MOCK_ACTOR_FX)) == (s && s->pack->fx_count ? s : NULL));
    ++refreshes;
}

// Each acquisition has a unique identity, including copies in merged FX vectors.
static struct {
    _Alignas(8) uint8_t data[0x20];
    bool owned;
    unsigned releases;
} resources[192];
static int resource_count;

static void prepare(handle *h, const char *path)
{
    CHECK((size_t)resource_count < ARRAYSIZE(resources));
    int index = resource_count++;
    *h = (handle){index, 2, resources[index].data};
    PTR(h->resource, MOCK_SKELETON) = (void *)path;
    PTR(h->resource, MOCK_ANIMATION_STATE) = h->resource;
}

static void resource_release(void *mgr, handle *h)
{
    CHECK(mgr == resource_manager && h->index >= 0 && h->index < resource_count);
    CHECK(h->generation == 2 && h->resource == resources[h->index].data);
    CHECK(resources[h->index].owned && !resources[h->index].releases);
    ++resources[h->index].releases;
}

static void *handle_get(handle *h)
{
    return h->resource;
}

static handle *get_spine(handle *h, const char *path, uint8_t textures, void *fn)
{
    CHECK(!PTR(fn, MOCK_IMPL) && h->generation < 0);
    if (textures) {
        CHECK(strstr(path, "/fx/"));
        ++fx_loads;
    } else {
        CHECK(strstr(path, "/anim/"));
        ++anim_loads;
    }
    prepare(h, path);
    resources[h->index].owned = true;
    if (fail_asset && textures) {
        // Fail after acquiring all animations and the first FX handle.
        fail_asset = false;
        PTR(h->resource, MOCK_ANIMATION_STATE) = NULL;
    }
    return h;
}

static void *find_animation(void *data, const char *name)
{
    char suffix[128];
    snprintf(suffix, sizeof(suffix), ".%s.skel", name);
    return !strcmp(data, name) || strstr(data, suffix) ? data : NULL;
}

static const char *const missing[] = {
    "hit_main", "hit_chest", "hit_head", "miss_main", "miss_chest", "miss_head"
};
static unsigned attempts[ARRAYSIZE(missing)];
static const char *retry_name;

static void ensure_shared(void *object, const char *name)
{
    if (object == flagellant) {
        size_t i = 0;
        while (i < ARRAYSIZE(missing) && !equal(name, missing[i]))
            ++i;
        CHECK(i < ARRAYSIZE(missing)); // Reject caster/death/friendly and existing targets.
        ++attempts[i];
        if (!retry_name) {
            retry_name = name;
            return; // The first call publishes no resource.
        }
    } else {
        CHECK(object == crusader && equal(name, "blood_splatter"));
        ++ensures;
    }
    handles *v = (handles *)AT(object, MOCK_CLASS_SHARED);
    CHECK(v->end < v->cap);
    prepare(v->end++, name);
}

// Native storage layouts are deliberately independent of the runtime helpers.
typedef struct {
    char path[512];
    void *tree, *other_device;
} mock_alt;

typedef struct {
    void **vtable;
    mock_alt *begin, *end, *cap;
    char name[64];
} mock_device;

typedef struct {
    char request[512], selected[512], device[64];
    uint32_t bytes;
    uint32_t guard;
} mock_result;

_Static_assert(sizeof(mock_alt) == 0x210 && offsetof(mock_device, name) == 0x20 &&
               offsetof(mock_result, bytes) == 0x440, "native storage ABI");

#define MOD_A "mods/" PACK_A "/"
#define MOD_B "mods/" PACK_B "/"
#define COLOUR "mods/Recolour/"
#define CLASS_DIR "heroes/crusader/"
#define IDLE CLASS_DIR "anim/crusader.sprite.idle.skel"
#define ART_FILE CLASS_DIR "Crusader.ART.Darkest"
#define SLOT_DIR CLASS_DIR "ZIMIK_crusader_A/"
#define BASE_A CLASS_DIR "crusader_A/"
#define PORTRAIT SLOT_DIR "crusader_portrait_roster.png"
#define HEADER CLASS_DIR "crusader_guild_header.png"

static uint8_t skin_tree[0x208], shared_tree[0x208];
static mock_alt alternatives[] = {
    {MOD_A, skin_tree, NULL}, {MOD_B, NULL, NULL},
    {"mods/NewHero/", shared_tree, NULL}, {COLOUR, NULL, node}, {"mods/Global/", NULL, node}
};
static void *device_vtable[10];
static mock_device device = {device_vtable, alternatives, alternatives + 5, alternatives + 5, "base"};
static int profile;
static unsigned adds, unmounts;
static bool expect_mounted;
static const char *const first_profile[] = {
    "mods\\Recolour", "mods/" PACK_A "//", "mods/NewHero/", "mods\\" PACK_B "\\",
    "mods/" HOUND, "mods/" FLAG, "mods/Global"
};
static const char *const second_profile[] = {
    MOD_B, "mods/Recolour/", MOD_A, ("mods/" FLAG)
};
static const char *const layers_profile[] = {
    "mods/Layers/", "mods/NewHero/", "mods/Global/", COLOUR, "mods/Tint/"
};

static void native_add(void *manager_ptr, uint8_t unused, const char *root, void *vfs)
{
    CHECK(manager_ptr == branch && unused == 7 && root);
    CHECK(vfs == (strstr(root, PACK_A) && !strstr(root, PACK_B) ? skin_tree : NULL));
    ++adds;
}

static DWORD WINAPI add_unrelated(void *unused)
{
    (void)unused;
    CHECK(!TlsGetValue(mount_scope));
    storage_add_alt_dir(branch, 7, "modes/unrelated/", NULL);
    return 0;
}

static void native_mount(void *app)
{
    CHECK(app == branch && TlsGetValue(mount_scope) && !mounted);
    const char *const *roots = profile == 1 ? first_profile : second_profile;
    size_t count = profile == 1 ? ARRAYSIZE(first_profile) : ARRAYSIZE(second_profile);
    if (profile == 0)
        return;
    if (profile == 3) {
        storage_add_alt_dir(app, 7, "mods/Recolour/", NULL);
        return;
    }
    if (profile == 4) {
        roots = layers_profile;
        count = ARRAYSIZE(layers_profile);
    }
    for (size_t i = 0; i < count; ++i) {
        char path[256];
        strcpy(path, roots[i]);
        storage_add_alt_dir(app, 7, path, strstr(path, PACK_A) && !strstr(path, PACK_B) ? skin_tree : NULL);
        memset(path, 0xcc, sizeof(path)); // The native command only borrows its argument.
    }
    if (profile == 1) {
        HANDLE thread = CreateThread(NULL, 0, add_unrelated, NULL, 0, NULL);
        CHECK(thread && WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0);
        CloseHandle(thread);
    }
}

static void native_unmount(void *app)
{
    CHECK(app == branch && (mounted != NULL) == expect_mounted);
    ++unmounts;
}

static void begin_campaign(int number)
{
    profile = number;
    adds = 0;
    mount_campaign_mods(branch);
    CHECK(!TlsGetValue(mount_scope));
    storage_add_alt_dir(branch, 7, "dlc/580100_crimson_court/", NULL);
    storage_add_alt_dir(branch, 7, "modes/radiant/", NULL);
    campaign *state = mounted;
    if (number == 1) {
        CHECK(adds == 10 && state && state->count == 7 && state->packs.count == 5);
        const char *ordered[] = {"mods/Recolour/", MOD_A, "mods/NewHero/", MOD_B,
                                 "mods/" HOUND "/", "mods/" FLAG "/", "mods/Global/"};
        for (size_t i = 0; i < ARRAYSIZE(ordered); ++i)
            CHECK(equal(state->mounted_mods[i], ordered[i]));
        CHECK(state->packs.packs[0].mod_index == 0 && !state->packs.packs[0].anim_count &&
              state->packs.packs[1].mod_index == 1 && state->packs.packs[2].mod_index == 3);
    } else if (number == 2) {
        CHECK(adds == 6 && state && state->count == 4 && state->packs.count == 4);
        CHECK(equal(state->mounted_mods[0], MOD_B) && equal(state->mounted_mods[2], MOD_A));
    } else if (number == 4) {
        CHECK(state && state->count == ARRAYSIZE(layers_profile) && state->packs.count == 4);
    } else {
        CHECK(state && !classes && !bindings && adds == (number == 3 ? 3u : 2u));
        CHECK(state->packs.count == (number == 3 ? 1u : 0u));
    }
}

static unsigned passthroughs, lookups, sizes, finds;
static HANDLE entered_lookup, resume_lookup;
static const char *expected_request;

static const void *native_lookup(const void *tree_root, const char *path)
{
    static const uint32_t hit = 301, empty = 0;
    if (tree_root == skin_tree + 0x200) {
        // This pack has no crusader_A directory.
        CHECK(!strncmp(path, BASE_A, strlen(BASE_A)));
        return NULL;
    }
    CHECK(tree_root == shared_tree + 0x200 && equal(path, expected_request));
    ++lookups;
    if (entered_lookup) {
        SetEvent(entered_lookup);
        CHECK(WaitForSingleObject(resume_lookup, 5000) == WAIT_OBJECT_0);
    }
    if (equal(path, IDLE) || equal(path, "heroes/custom/anim/crusader.sprite.idle.skel"))
        return &hit;
    return equal(path, ART_FILE) ? &empty : NULL;
}

static uint32_t native_size(void *self, const char *path)
{
    CHECK(self == &device);
    ++sizes;
    if (equal(path, expected_request))
        return equal(path, ART_FILE) ? 501 : equal(path, PORTRAIT) ? 502 : 0;
    CHECK(!strncmp(path, "mods/Global/", strlen("mods/Global/")));
    CHECK(equal(path + strlen("mods/Global/"), expected_request));
    return strstr(path, "/fx/") ? 401 : 0;
}

static void native_resolve(void *unused, void *dev, const char *path, void *out)
{
    CHECK(unused == branch && dev == &device && equal(path, expected_request));
    ++passthroughs;
    ((mock_result *)out)->bytes = 601;
}

static void check_resolve(const char *path, const char *selected, uint32_t size, unsigned size_calls)
{
    mock_result result;
    memset(&result, 0xcc, sizeof(result));
    expected_request = path;
    passthroughs = lookups = sizes = 0;
    storage_resolve_file(branch, &device, path, &result);
    CHECK(result.guard == 0xcccccccc && result.bytes == size && sizes == size_calls);
    if (!selected) {
        CHECK(passthroughs == 1 && !lookups);
        return;
    }
    CHECK(!passthroughs && lookups == 1);
    CHECK(equal(result.request, path) && equal(result.selected, selected) && equal(result.device, "base"));
}

static DWORD WINAPI resolve_worker(void *unused)
{
    (void)unused;
    check_resolve(ART_FILE, ART_FILE, 501, 2);
    return 0;
}

static void check_resolution(void)
{
    CHECK(GetFileAttributesW(L"测试 Game/" MOD_A "modfiles.txt") != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(L"测试 Game/" MOD_B "modfiles.txt") == INVALID_FILE_ATTRIBUTES);
    check_resolve(IDLE, "mods/NewHero/" IDLE, 301, 0);
    check_resolve(CLASS_DIR "fx/swing.atlas", "mods/Global/" CLASS_DIR "fx/swing.atlas", 401, 1);
    check_resolve(ART_FILE, ART_FILE, 501, 2);
    check_resolve("HEROES\\CRUSADER\\ANIM\\unknown", "HEROES\\CRUSADER\\ANIM\\unknown", 0, 2);
    check_resolve(SLOT_DIR "anim/idle.png", SLOT_DIR "anim/idle.png", 0, 2);
    check_resolve(PORTRAIT, PORTRAIT, 502, 2);
    check_resolve(BASE_A "anim/a.png", BASE_A "anim/a.png", 0, 2);
    const char *native[] = {
        ">" IDLE, ">" PORTRAIT, MOD_A IDLE, MOD_B PORTRAIT, COLOUR BASE_A "anim/a.png",
        "Z:/workshop/123/" PORTRAIT, "/workshop/123/" IDLE, HEADER, CLASS_DIR "crusader_A_extra/icon",
        CLASS_DIR "other.art.darkest", CLASS_DIR "crusader.art.darkest.bak",
        CLASS_DIR "fx_extra/clip", CLASS_DIR "animations/clip", "heroes/crusader2/anim/idle",
        "heroes/custom/anim/idle.skel", "heroes/bad/anim/idle.skel", "panels/anim/sheet.png"
    };
    for (size_t i = 0; i < ARRAYSIZE(native); ++i)
        check_resolve(native[i], NULL, 601, 0);
    puts("tree and loose resolution, native priority, base fallback and result ABI PASS");
}

// Emulate the native in-place full-path replacement and a vector reallocation.
typedef struct { char path[256]; } mock_path;
typedef struct { mock_path *begin, *end, *cap; } mock_paths;
static mock_path moved[32];
static const char *const *find_items;
static size_t find_count;

static void native_find(void *unused, void *out, void *dev, uint32_t index, const char *dir,
                        const char *filter, uint32_t mode, int32_t depth, uint32_t flags)
{
    CHECK(unused == branch && dev == &device && index < ARRAYSIZE(alternatives));
    CHECK(equal(filter, "*") && depth >= 0 && flags <= 1);
    ++finds;
    mock_paths *v = out;
    if (v->begin != moved) {
        size_t n = (size_t)(v->end - v->begin);
        memcpy(moved, v->begin, n * sizeof(*moved));
        *v = (mock_paths){moved, moved + n, moved + ARRAYSIZE(moved)};
    }
    for (size_t i = 0; i < find_count; ++i) {
        const char *item = find_items[i];
        const char *name = mode == 0 ? strrchr(item, '/') : NULL;
        if (name && name[1])
            item = name + 1;
        mock_path *dest = v->end;
        if (mode == 1) {
            for (mock_path *p = v->begin; p < v->end; ++p)
                if (strstr(p->path, item)) {
                    dest = p;
                    break;
                }
        }
        CHECK(dest < v->cap);
        if (dest == v->end)
            ++v->end;
        snprintf(dest->path, sizeof(dest->path), "%s%s", mode == 1 ? alternatives[index].path : "", item);
    }
    (void)dir;
}

static void check_enumeration(void)
{
    const char *recursive[] = {IDLE, ART_FILE, CLASS_DIR "fx/swing.skel", SLOT_DIR, PORTRAIT,
                               HEADER, "heroes/custom/anim/idle.skel", "heroes/bad/anim/idle.skel"};
    const char *direct[] = {"anim/", "FX", "Crusader.ART.Darkest", "ZIMIK_crusader_A/", "icon.png"};
    const char *relative[] = {"crusader/anim/a.skel", "crusader/fx/b.atlas", "crusader/crusader.art.darkest",
                              "crusader/ZIMIK_crusader_A/anim/body.png", "custom/anim/a.skel"};
    const mock_path prior[] = {{"base/" IDLE}, {ART_FILE}, {"base/" HEADER}};
    const uint32_t indices[] = {0, 1, 3};
    for (size_t k = 0; k < ARRAYSIZE(indices); ++k) {
        uint32_t i = indices[k];
        mock_path old[ARRAYSIZE(prior)];
        memcpy(old, prior, sizeof(old));
        finds = 0;
        mock_paths paths_out = {old, old + 3, old + 3};
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "/heroes/CRUSADER/Anim", "*", 1, 0, 0);
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "heroes\\crusader\\FX\\sub", "*", 1, 1, 0);
        storage_find_files_alt_dir(branch, &paths_out, &device, i, SLOT_DIR "anim/", "*", 1, 0, 0);
        CHECK(!finds && paths_out.begin == old && paths_out.end == old + 3);
        find_items = recursive;
        find_count = ARRAYSIZE(recursive);
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "heroes/", "*", 1, 4, 0);
        CHECK(finds == 1 && paths_out.begin == moved && paths_out.end == moved + 5);
        CHECK(equal(moved[0].path, prior[0].path) && equal(moved[1].path, prior[1].path));
        CHECK(equal(moved[2].path, i == 3 ? COLOUR HEADER : i ? MOD_B HEADER : MOD_A HEADER));
        CHECK(strstr(moved[3].path, "heroes/custom/") && strstr(moved[4].path, "heroes/bad/"));

        memcpy(old, prior, sizeof(old));
        paths_out = (mock_paths){old, old + 3, old + 3};
        storage_find_files_alt_dir(branch, &paths_out, &device, i, NULL, "*", 1, 5, 1);
        CHECK(paths_out.end == moved + 6 && equal(moved[1].path, ART_FILE));
        CHECK(equal(moved[2].path, "base/" HEADER));
        find_items = direct;
        find_count = ARRAYSIZE(direct);
        paths_out.end = moved;
        storage_find_files_alt_dir(branch, &paths_out, &device, i, CLASS_DIR, "*", 0, 0, 0);
        CHECK(paths_out.end == moved + 1 && equal(moved[0].path, "icon.png"));
        find_items = relative;
        find_count = ARRAYSIZE(relative);
        paths_out.end = moved;
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "heroes", "*", 2, 3, 0);
        CHECK(paths_out.end == moved + 1 && equal(moved[0].path, relative[4]));
        paths_out.end = moved;
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "heroes/", "*", 0, 3, 0);
        CHECK(paths_out.end == moved + 1 && equal(moved[0].path, "a.skel"));

        find_count = 0;
        finds = 0;
        storage_find_files_alt_dir(branch, &paths_out, &device, i, MOD_A SLOT_DIR "anim/", "*", 1, 0, 0);
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "heroes/custom/anim", "*", 1, 0, 0);
        storage_find_files_alt_dir(branch, &paths_out, &device, i, "panels/", "*", 1, 0, 0);
        storage_find_files_alt_dir(branch, &paths_out, &device, 2, CLASS_DIR "fx", "*", 1, 0, 0);
        CHECK(finds == 4);
    }
    puts("tree and loose enumeration isolate slots and portraits while preserving shared UI and prior results PASS");
    const char *global[] = {CLASS_DIR "fx/swing.atlas"};
    find_items = global;
    find_count = ARRAYSIZE(global);
    mock_paths out = {moved, moved, moved + ARRAYSIZE(moved)};
    storage_find_files_alt_dir(branch, &out, &device, 4, CLASS_DIR "fx", "*", 1, 0, 0);
    CHECK(out.end == moved + 1 && equal(moved[0].path, "mods/Global/" CLASS_DIR "fx/swing.atlas"));
    find_count = 0;
    puts("global edits without palettes remain visible to class enumeration and resolution PASS");
}

static unsigned pushes;
static directory relocated[16];

static void push_palette(directories *v, const directory *slot)
{
    CHECK(slot->path[0] && slot->path[511] == 0);
    if (v->end == v->cap) {
        size_t n = palette_count(v);
        CHECK(v->begin != relocated && n < ARRAYSIZE(relocated));
        memcpy(relocated, v->begin, n * sizeof(directory));
        *v = (directories){relocated, relocated + n, relocated + ARRAYSIZE(relocated)};
    }
    *v->end++ = *slot;
    ++pushes;
}

static size_t append_bases;
static unsigned loads_without_palettes;

static void load(void *object, uint8_t with_palettes)
{
    CHECK(object == crusader || object == hound || object == flagellant || object == corpse);
    if (!with_palettes)
        ++loads_without_palettes;
    if (with_palettes && append_bases) {
        directories *v = (directories *)AT(object, MOCK_CLASS_PALETTES);
        for (size_t i = 0; i < append_bases; ++i) {
            CHECK(v->end < v->cap);
            snprintf(v->end++->path, sizeof(directory), CLASS_DIR "crusader_%c/", 'A' + (int)i);
        }
        append_bases = 0;
    }
}

typedef struct {
    uint8_t padding[MOCK_SPRITE_PARTS];
    handle *parts;
    handle first;
    // Reserve the rest of the native sprite, then append test-owned storage.
    uint8_t events[0xd8 - MOCK_SPRITE_PARTS - sizeof(handle *) - sizeof(handle)];
    uint8_t sentinel[0x10], event[0x30], slot[MOCK_SLOT_SIZE];
    char textures[sizeof(directory) + sizeof("anim/")];
    bool is_preview, queued;
} mock_sprite;

// Retain queued sprites for identity checks until the process exits.
static mock_sprite sprites[128], stock_idle, flag_idle;
static mock_sprite *native_anim, *native_fx, *native_step_sprite;
static unsigned sprite_count, emplacements, clones, unloads;
// Deliberately synthetic. The detour must read the injected global key.
static uint32_t step_hash = 0x8d21af37;
static void *step_vtable[1];

static mock_sprite *make_sprite(handle *first)
{
    CHECK(sprite_count < ARRAYSIZE(sprites));
    mock_sprite *sprite = &sprites[sprite_count++];
    sprite->first = *first;
    sprite->parts = &sprite->first;
    PTR(sprite, MOCK_EVENT_HEAD) = sprite->sentinel;
    PTR(sprite->sentinel, 0) = sprite->sentinel;
    return sprite;
}

static void insert_step_event(mock_sprite *sprite)
{
    CHECK(!sprite->queued && PTR(sprite->sentinel, 0) == sprite->sentinel);
    PTR(sprite->sentinel, 0) = sprite->event;
    PTR(sprite->event, 0) = sprite->sentinel;
    FIELD(sprite->event, MOCK_EVENT_KEY, uint32_t) = step_hash;
}

static void install_step_slot(mock_sprite *sprite, void *actor)
{
    uint8_t *slot = sprite->slot;
    CHECK(!PTR(sprite->event, MOCK_CALLBACKS));
    PTR(sprite->event, MOCK_CALLBACKS) = slot;
    PTR(sprite->event, MOCK_CALLBACK_END) = slot + sizeof(sprite->slot);
    PTR(sprite->event, MOCK_CALLBACK_CAP) = slot + sizeof(sprite->slot);
    PTR(slot, 0) = step_vtable;
    PTR(slot, MOCK_CAPTURE) = actor;
    PTR(slot, MOCK_IMPL) = slot;
}

static void check_step(void *actor)
{
    mock_sprite *sprite = PTR(actor, MOCK_ACTOR_ANIM);
    CHECK(sprite && !sprite->queued && PTR(sprite, MOCK_EVENT_HEAD) == sprite->sentinel);
    CHECK(PTR(sprite->sentinel, 0) == sprite->event && PTR(sprite->event, 0) == sprite->sentinel);
    CHECK(FIELD(sprite->event, MOCK_EVENT_KEY, uint32_t) == step_hash);
    CHECK(PTR(sprite->event, MOCK_CALLBACKS) == sprite->slot);
    CHECK(PTR(sprite->event, MOCK_CALLBACK_END) == sprite->slot + sizeof(sprite->slot));
    CHECK(PTR(sprite->slot, 0) == step_vtable && PTR(sprite->slot, MOCK_CAPTURE) == actor);
    CHECK(PTR(sprite->slot, MOCK_IMPL) == sprite->slot);
}

static dd_spine_event_result *try_emplace(void *map, dd_spine_event_result *out, const uint32_t *key)
{
    CHECK(!TlsGetValue(init_actor) && *key == step_hash);
    mock_sprite *sprite = (mock_sprite *)((uint8_t *)map - MOCK_EVENT_MAP);
    insert_step_event(sprite);
    ++emplacements;
    *out = (dd_spine_event_result){sprite->event, 1};
    return out;
}

static void *reallocate_step(void *vector, void *end, const void *source)
{
    uint8_t *event = (uint8_t *)vector - MOCK_CALLBACKS;
    mock_sprite *sprite = (mock_sprite *)(event - offsetof(mock_sprite, event));
    CHECK(!end && !PTR(vector, 0) && !PTR(vector, MOCK_VECTOR_END) && !PTR(vector, MOCK_VECTOR_CAP));
    CHECK(PTR(sprite->sentinel, 0) == sprite->event && !sprite->queued);
    void *actor = PTR(source, MOCK_CAPTURE);
    mock_sprite *old = PTR(actor, MOCK_ACTOR_ANIM);
    CHECK(source == old->slot && old != sprite);
    check_step(actor); // The source must still be live at the time of the clone.
    if (fail_clone) {
        fail_clone = false;
        return NULL;
    }
    install_step_slot(sprite, actor);
    ++clones;
    return sprite->slot;
}

static void *create_vector(const handles *v, uint8_t preview)
{
    CHECK(!preview && v->begin != v->end);
    if (v == fail_vector) {
        fail_vector = NULL;
        return NULL;
    }
    return make_sprite(v->begin);
}

static void *create_single(handle *h, uint8_t flip_y)
{
    CHECK(!flip_y && strstr(skeleton(h), ".idle.skel"));
    if (fail_single) {
        fail_single = false;
        return NULL;
    }
    ++previews;
    mock_sprite *sprite = make_sprite(h);
    sprite->is_preview = true;
    return sprite;
}

static uint8_t set_animation(void *sprite, const char *name, uint8_t loop, uint8_t restart)
{
    CHECK(sprite && equal(name, "idle") && loop && !restart);
    return 1;
}

static void override_dir(void *sprite, const char *path)
{
    mock_sprite *s = sprite;
    CHECK(s && !s->queued && path && strlen(path) < sizeof(s->textures));
    strcpy(s->textures, path); // The stock fallback supplies a stack-local path.
}

static void destroy(void *queue, void **slot)
{
    mock_sprite *s = *slot;
    CHECK(queue == head && s && s != &stock_idle && s != &flag_idle && !s->queued);
    s->queued = true;
    ++destroyed;
}

static void native_unload(void *app)
{
    // The native UI teardown must see its own idles, with all framework work done.
    CHECK(app == branch && !mounted && !classes && !bindings);
    CHECK(PTR(node, MOCK_UI_IDLE) == &stock_idle && PTR(flag_node, MOCK_UI_IDLE) == &flag_idle);
    for (unsigned i = 0; i < sprite_count; ++i)
        CHECK(!sprites[i].is_preview || sprites[i].queued);
    for (int i = 0; i < resource_count; ++i)
        CHECK(resources[i].releases == (unsigned)resources[i].owned);
    ++unloads;
}

static void palette(void *actor, int32_t index)
{
    mock_sprite *anim = PTR(actor, MOCK_ACTOR_ANIM);
    if (anim && index >= 0) {
        directories *dirs = (directories *)AT(get_class(actor), MOCK_CLASS_PALETTES);
        CHECK((size_t)index < palette_count(dirs));
        snprintf(anim->textures, sizeof(anim->textures), "%sanim/", dirs->begin[index].path);
    }
    FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) = index;
}

static void preview(void *panel, void *actor)
{
    ClassSkinTable *c = registered_class(get_class(actor));
    int32_t index = FIELD(actor, MOCK_ACTOR_PALETTE, int32_t);
    CHECK(panel == head && c && (index < 0 || ((size_t)index < c->slot_count && !lookup(c, index))));
    CHECK(PTR(c->node, MOCK_UI_IDLE) == c->original_idle);
    ++stock_previews;
}

static void init_actor_sprites(void *actor)
{
    void *object = get_class(actor);
    unsigned before = refreshes;
    native_anim = create_vector((handles *)AT(object, MOCK_CLASS_ANIM), 0);
    PTR(actor, MOCK_ACTOR_ANIM) = native_anim;
    set_palette(actor, FIELD(actor, MOCK_ACTOR_PALETTE, int32_t));
    CHECK(refreshes == before);
    // Native init assigns the FX sprite after SetPaletteIndex.
    native_fx = create_vector((handles *)AT(object, MOCK_CLASS_FX), 0);
    PTR(actor, MOCK_ACTOR_FX) = native_fx;
    native_step_sprite = PTR(actor, MOCK_ACTOR_ANIM);
    insert_step_event(native_step_sprite);
    install_step_slot(native_step_sprite, actor);
}

static void animation(void *actor, const char *name, const void *source, uint8_t loop, uint8_t random)
{
    CHECK(actor && source == head && loop && random);
    last_animation = name;
}

static uint32_t caster(void *mgr, void *tl, uint32_t flags, void *sprite, const char *name,
                       void *mode, void *actor, const char *bone, uint8_t destroy_when_done)
{
    CHECK(mgr == manager && tl == node && flags == CASTER_FLAGS && sprite == PTR(actor, MOCK_ACTOR_FX));
    CHECK(mode == modes && bone && destroy_when_done <= 1);
    ++caster_calls;
    last_caster = name;
    last_caster_sprite = sprite;
    return CASTER_RESULT;
}

static void *timeline(void)
{
    ++timelines;
    return node;
}

static void original_target(void *context, void *actor, void *target, const void *source, uint8_t hit)
{
    CHECK(context == head && actor && target == companion && source == skill && hit);
    ++stock_calls;
}

static uint32_t play(void *mgr, void *tl, uint32_t flags, const handles *fx, handles *globals,
                     const char *name, void *mode, void *target, const char *bone)
{
    CHECK(mgr == manager && tl == node && !flags && target == companion);
    CHECK(mode == modes + MOCK_MODE_SIZE);
    CHECK(played < ARRAYSIZE(expected_names) && timelines == played + 1);
    CHECK(equal(name, expected_names[played]) && equal(bone, expected_bones[played]));
    CHECK(expected_skin && fx == &expected_skin->merged_fx_handles);
    const dd_skin_pack *pack = expected_skin->pack;
    void *object = expected_class;
    handles *base = (handles *)AT(object, MOCK_CLASS_FX);
    CHECK(globals == (handles *)AT(object, MOCK_CLASS_SHARED));
    CHECK(handle_count(fx) == pack->fx_count + handle_count(base) && fx->cap == fx->end);
    for (size_t i = 0; i < pack->fx_count; ++i)
        CHECK(equal(skeleton(&fx->begin[i]), pack->fx[i].skel_path));
    for (size_t i = 0; i < handle_count(base); ++i)
        CHECK(same_handle(&fx->begin[pack->fx_count + i], &base->begin[i]));
    CHECK(has_fx(fx, name) || has_fx(globals, name));
    ++played;
    return 1;
}

// Assert every routed name and attachment in order, including empty overrides.
static void targets(void *actor, uint8_t hit, const char *main_fx, const char *chest, const char *face)
{
    const char *names[] = {main_fx, chest, face};
    const char *bones[] = {"fxskill", "fxchest", "fxhead"};
    unsigned count = 0, before = stock_calls;
    for (unsigned i = 0; i < ARRAYSIZE(names); ++i) {
        if (names[i]) {
            expected_names[count] = names[i];
            expected_bones[count++] = bones[i];
        }
    }
    expected_skin = owner(PTR(actor, MOCK_ACTOR_ANIM));
    expected_class = get_class(actor);
    timelines = played = 0;
    play_target_fx(head, actor, companion, skill, hit);
    CHECK(stock_calls == before && played == count && timelines == count);
}

static void set_skill(const char *id, const char *anim, const char *fx)
{
    memset(skill, 0, sizeof(skill));
    strcpy((char *)skill + MOCK_SKILL_ID, id);
    strcpy((char *)skill + MOCK_SKILL_ANIM, anim);
    strcpy((char *)skill + MOCK_SKILL_FX, fx);
}

static void setup_actor(void *actor, void *object)
{
    PTR(actor, 0) = vtbl;
    PTR(actor, MOCK_CLASS) = object;
    PTR(actor, MOCK_ACTOR_SKILL) = skill;
    FIELD(actor, MOCK_ACTOR_MODE, uint32_t) = TEST_MODE;
}

static void setup_class(void *object, unsigned i, const char *id, size_t originals)
{
    strcpy((char *)object + MOCK_CLASS_ID, id);
    FIELD(object, MOCK_CLASS_HASH, uint32_t) = CLASS_HASH_BASE + i;
    FIELD(object, MOCK_CLASS_ANIM_PATHS, directories) = (directories){paths+i, paths+i+1, paths+i+1};
    FIELD(object, MOCK_CLASS_FX_PATHS, directories) = FIELD(object, MOCK_CLASS_ANIM_PATHS, directories);
    directory *dirs = palettes[i];
    FIELD(object, MOCK_CLASS_PALETTES, directories) =
        (directories){dirs, dirs + originals, dirs + ARRAYSIZE(palettes[i])};
    PTR(object, MOCK_CLASS_MODES) = modes;
    PTR(object, MOCK_CLASS_MODES + MOCK_VECTOR_END) = modes + sizeof(modes);
    handle *h = &vanilla_anim[i];
    prepare(h, "stock");
    FIELD(object, MOCK_CLASS_ANIM, handles) = (handles){h, h+1, h+1};

    // A matching ID and even a literal heroes/ animation path are insufficient.
    strcpy((char *)object + MOCK_CLASS_ROOT, "monsters");
    load_resources(object, 1);
    CHECK(!registered_class(object));
    CHECK(palette_count((directories *)AT(object, MOCK_CLASS_PALETTES)) == originals);
    strcpy((char *)object + MOCK_CLASS_ROOT, "heroes");
    load_resources(object, 1);
    load_resources(object, 1);
}

static void setup(void)
{
    InitializeCriticalSection(&lock);
    init_actor = TlsAlloc();
    act_out_performer = TlsAlloc();
    CHECK(init_actor != TLS_OUT_OF_INDEXES && act_out_performer != TLS_OUT_OF_INDEXES);
    mount_scope = TlsAlloc();
    CHECK(mount_scope != TLS_OUT_OF_INDEXES);
    saved_game_root = game_root(L"测试 Game\\_windows\\win64\\Darkest.exe");
    CHECK(saved_game_root && equal(saved_game_root, "测试 Game\\"));
    runtime_ready = true;
    entry[DD_STORAGE_ADD_ALT_DIR] = native_add;
    entry[DD_MOUNT_CAMPAIGN_MODS] = native_mount;
    entry[DD_UNMOUNT_CAMPAIGN_MODS] = native_unmount;
    entry[DD_STORAGE_RESOLVE_FILE] = native_resolve;
    entry[DD_STORAGE_FIND_FILES_ALT_DIR] = native_find;
    entry[DD_VFS_TREE_LOOKUP] = native_lookup;
    device_vtable[4] = native_size;
    check_resolve(IDLE, NULL, 601, 0);
    begin_campaign(1);
    puts("TLS mount order excludes DLC, modes and other threads PASS");

    storage[DD_FX_MANAGER] = &manager;
    storage[DD_RESOURCE_MANAGER] = &resource_manager;
    storage[DD_HERO_UI_ASSETS_MAP] = &tree;
    storage[DD_SPINE_SPRITE_DESTROY_QUEUE] = head;
    storage[DD_HERO_STEP_HASH] = &step_hash;
    storage[DD_HERO_STEP_VTABLE] = step_vtable;
    entry[DD_SPINE_EVENT_TRY_EMPLACE] = try_emplace;
    entry[DD_SPINE_CALLBACK_REALLOCATE] = reallocate_step;
    entry[DD_UNLOAD_CAMPAIGN] = native_unload;
    entry[DD_LOAD_RESOURCES] = load;
    entry[DD_VECTOR512_PUSH_BACK] = push_palette;
    entry[DD_SET_PALETTE] = palette;
    entry[DD_INIT_SPINE_SPRITES] = init_actor_sprites;
    entry[DD_UPDATE_PREVIEW] = preview;
    entry[DD_PLAY_ANIMATION] = animation;
    entry[DD_PLAY_FX_ON_SPRITE] = caster;
    entry[DD_PLAY_TARGET_FX] = original_target;
    entry[DD_PLAY_SKILL_FX] = play;
    entry[DD_GET_BATTLE_TIMELINE] = timeline;
    entry[DD_RESOURCE_HANDLE_GET] = handle_get;
    entry[DD_RESOURCE_HANDLE_RELEASE] = resource_release;
    entry[DD_GET_SPINE_DATA] = get_spine;
    entry[DD_ENSURE_FX_LOADED] = ensure_shared;
    entry[DD_FIND_ANIMATION] = find_animation;
    entry[DD_CREATE_VECTOR] = create_vector;
    entry[DD_CREATE_SINGLE] = create_single;
    entry[DD_SET_ANIMATION] = set_animation;
    entry[DD_SET_OVERRIDE_DIR] = override_dir;
    entry[DD_DESTROY] = destroy;

    vtbl[MOCK_GET_CLASS_SLOT] = get_class;
    vtbl[MOCK_REFRESH_SLOT] = refresh;
    setup_actor(hero, crusader);
    setup_actor(companion, crusader);
    setup_actor(hunter, hound);
    FIELD(modes + MOCK_MODE_SIZE, MOCK_MODE_ID, uint32_t) = TEST_MODE;
    FIELD(head, MOCK_UI_NIL, uint8_t) = 1;
    PTR(head, MOCK_UI_PARENT) = branch;
    FIELD(branch, MOCK_UI_HASH, uint32_t) = CLASS_HASH_BASE - 1;
    PTR(branch, MOCK_UI_RIGHT) = node;
    PTR(branch, MOCK_UI_LEFT) = head;
    FIELD(node, MOCK_UI_HASH, uint32_t) = CLASS_HASH_BASE;
    PTR(node, MOCK_UI_IDLE) = &stock_idle;
    PTR(node, MOCK_UI_RIGHT) = flag_node;
    FIELD(flag_node, MOCK_UI_HASH, uint32_t) = CLASS_HASH_BASE + 2;
    PTR(flag_node, MOCK_UI_IDLE) = &flag_idle;

    const char *raw_slots[] = {
        BASE_A, CLASS_DIR "crusader_B/", CLASS_DIR "crusader_C/", CLASS_DIR "crusader_D/"
    };
    const char *slots[] = {
        BASE_A,
        COLOUR SLOT_DIR, COLOUR BASE_A, MOD_A SLOT_DIR,
        MOD_B CLASS_DIR "Second_crusader_A/", MOD_B SLOT_DIR, MOD_B BASE_A
    };
    for (size_t i = 0; i < RAW_BASE; ++i) {
        strcpy(palettes[0][i].path, raw_slots[i]);
        snprintf(palettes[1][i].path, sizeof(directory), "heroes/houndmaster/houndmaster_%c/", 'A' + (int)i);
    }
    setup_class(crusader, 0, "crusader", RAW_BASE);
    setup_class(hound, 1, "Houndmaster", RAW_BASE);
    ClassSkinTable *c = registered_class(crusader);
    CHECK(c && c->base_count == BASE && c->slot_count == TOTAL && c->fallback_palette == 0);
    CHECK(pushes == TOTAL - BASE + 1); // Both LoadResources calls saw the same vector.
    for (size_t i = 0; i < ARRAYSIZE(slots); ++i) {
        CHECK(equal(palettes[0][i].path, slots[i]) && equal(c->slots[i].palette.path, slots[i]));
        CHECK((lookup(c, (int32_t)i) != NULL) == (i >= BASE));
    }
    CHECK(!lookup(c, RECOLOUR)->pack->anim_count && lookup(c, RECOLOUR) == lookup(c, RECOLOUR+1));
    CHECK(equal(lookup(c, FIRST_PACK)->pack->pack_name, PACK_A));
    CHECK(equal(lookup(c, SECOND_PACK)->pack->pack_name, PACK_B));
    CHECK(lookup(c, SECOND_PACK) == lookup(c, TOTAL-1));
    CHECK(equal(c->slots[SECOND_PACK].anim_tex_dir, MOD_B CLASS_DIR "Second_crusader_A/anim/"));
    puts("vanilla B-D hidden, A kept and same-name slots coexist per MOD in campaign order PASS");
    FIELD(crusader, MOCK_CLASS_SHARED, handles) = (handles){shared, shared, shared + ARRAYSIZE(shared)};
}

static void check_abi_lookups(void)
{
    // The sentinel also contains a zero key. It must never satisfy a lookup.
    CHECK(!ui_node(0));
    _Alignas(8) uint8_t left[sizeof(branch)] = {0};
    PTR(branch, MOCK_UI_LEFT) = left;
    CHECK(ui_node(0) == left);
    PTR(branch, MOCK_UI_LEFT) = head;
    CHECK(ui_node(CLASS_HASH_BASE) == node);
    CHECK(!ui_node(CLASS_HASH_BASE + 1));
    CHECK(ui_node(CLASS_HASH_BASE + 2) == flag_node);

    // Match the second record, then an absent ID and an empty vector.
    CHECK(performer_mode(crusader, hero) == modes + MOCK_MODE_SIZE);
    FIELD(hero, MOCK_ACTOR_MODE, uint32_t) = TEST_MODE + 1;
    CHECK(!performer_mode(crusader, hero));
    FIELD(hero, MOCK_ACTOR_MODE, uint32_t) = TEST_MODE;
    PTR(crusader, MOCK_CLASS_MODES + MOCK_VECTOR_END) = modes;
    CHECK(!performer_mode(crusader, hero));
    PTR(crusader, MOCK_CLASS_MODES + MOCK_VECTOR_END) = modes + sizeof(modes);
}

static void check_textures(void *actor, const mock_sprite *sprite)
{
    directories *dirs = (directories *)AT(get_class(actor), MOCK_CLASS_PALETTES);
    int32_t index = FIELD(actor, MOCK_ACTOR_PALETTE, int32_t);
    CHECK(index >= 0 && (size_t)index < palette_count(dirs));
    char path[sizeof(directory) + sizeof("anim/")];
    snprintf(path, sizeof(path), "%sanim/", dirs->begin[index].path);
    CHECK(equal(sprite->textures, path));
}

static void check_actor(void *actor, const char *pack_name)
{
    mock_sprite *anim = PTR(actor, MOCK_ACTOR_ANIM), *fx = PTR(actor, MOCK_ACTOR_FX);
    CHECK(anim && fx && !anim->queued && !fx->queued);
    check_step(actor);
    pack_cache *s = owner(anim);
    CHECK(owner(fx) == s);
    if (!pack_name) {
        CHECK(!s && equal(skeleton(anim->parts), "stock"));
        // A live companion retains its own copy across a class FX reload.
        CHECK(equal(skeleton(fx->parts), "smite"));
        return;
    }
    CHECK(s && equal(s->pack->pack_name, pack_name));
    CHECK(equal(skeleton(anim->parts), s->pack->anim[0].skel_path));
    CHECK(equal(skeleton(fx->parts), s->pack->fx[0].skel_path));
    check_textures(actor, anim);
}

static void *check_preview(void *actor, const char *pack_name)
{
    update_preview(head, actor);
    mock_sprite *idle = PTR(node, MOCK_UI_IDLE);
    if (pack_name) {
        CHECK(idle && idle != &stock_idle);
        char path[128];
        snprintf(path, sizeof(path), "mods/%s/heroes/crusader/", pack_name);
        CHECK(strstr(skeleton(idle->parts), path));
        check_textures(actor, idle);
    } else {
        CHECK(idle == &stock_idle);
    }
    return idle;
}

static void coexistence(void)
{
    CHECK(palette_count((directories *)AT(crusader, MOCK_CLASS_PALETTES)) == TOTAL);
    CHECK(palette_count((directories *)AT(hound, MOCK_CLASS_PALETTES)) == BASE + 1);
    CHECK(equal(palettes[0][FIRST_PACK].path, MOD_A SLOT_DIR));
    CHECK(equal(palettes[1][BASE].path, "mods/" HOUND "/heroes/houndmaster/ZIMIK_houndmaster_A/"));
    set_palette(hero, FIRST_PACK);
    CHECK(!anim_loads && !fx_loads);
    void *first = check_preview(hero, PACK_A);
    CHECK(previews == 1 && anim_loads == 14 && fx_loads == 2 && !ensures);
    check_preview(companion, NULL);
    CHECK(stock_previews == 1 && check_preview(hero, PACK_A) == first && previews == 1);

    prepare(vanilla_fx, "smite");
    prepare(vanilla_fx + 1, "stunning_blow_target");
    prepare(vanilla_fx + 2, "inspiring_cry");
    prepare(vanilla_fx + 3, "battle_heal");
    handle *end = vanilla_fx + ARRAYSIZE(vanilla_fx);
    FIELD(crusader, MOCK_CLASS_FX, handles) = (handles){vanilla_fx, end, end};
    init_spine_sprites(hero);
    init_spine_sprites(companion);
    CHECK(!emplacements && !clones);
    CHECK(ensures == 1 && anim_loads == 14 && fx_loads == 2 && !refreshes && destroyed == 2);
    check_actor(hero, PACK_A);
    check_actor(companion, NULL);
    mock_sprite *anim = PTR(hero, MOCK_ACTOR_ANIM), *fx = PTR(hero, MOCK_ACTOR_FX);
    CHECK(!step_slot(anim, companion, step_hash) && !step_slot(anim, hero, step_hash ^ 1u));
    PTR(anim->slot, 0) = vtbl;
    CHECK(!step_slot(anim, hero, step_hash));
    PTR(anim->slot, 0) = step_vtable;
    set_palette(hero, FIRST_PACK);
    CHECK(anim == PTR(hero, MOCK_ACTOR_ANIM) && fx == PTR(hero, MOCK_ACTOR_FX) && !refreshes);
    puts("Crusader coexistence and preview before raid PASS");
}

static void crusader_skills(void)
{
    set_skill("bulwark_of_faith", "attack_scroll", "bulwark_of_faith");
    play_animation(hero, "attack_scroll", head, 1, 1);
    CHECK(equal(last_animation, "attack_heal"));
    play_animation(companion, "attack_scroll", head, 1, 1);
    CHECK(equal(last_animation, "attack_scroll"));
    set_skill("battle_heal", "attack_heal", "battle_heal");
    play_animation(hero, "attack_heal", head, 1, 1);
    CHECK(equal(last_animation, "attack_banner"));
    play_animation(companion, "attack_heal", head, 1, 1);
    CHECK(equal(last_animation, "attack_heal"));
    play_animation(hero, "idle", head, 1, 1);
    CHECK(equal(last_animation, "idle"));

    void *fx = PTR(hero, MOCK_ACTOR_FX);
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, fx, "battle_heal", modes, hero, "fxskill", 0)
          == UINT32_MAX);
    CHECK(!caster_calls);
    puts("deleted caster FX returns UINT32_MAX PASS");
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, fx, "battle_heal", modes, hero, "fxskill", 1)
          == CASTER_RESULT);
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, fx, "battle_heal", modes, hero, "fxhead", 0)
          == CASTER_RESULT);
    CHECK(caster_calls == 2 && equal(last_caster, "battle_heal"));

    strcpy((char *)skill + MOCK_HIT, "battle_heal_target");
    strcpy((char *)skill + MOCK_MISS_CHEST, "stock_miss");
    targets(hero, 1, "inspiring_cry", NULL, NULL);
    targets(hero, 0, NULL, NULL, NULL);
    set_skill("zealous_accusation", "attack_scroll", "zealous_accusation");
    targets(hero, 1, NULL, "SK2FX", NULL);
    set_skill("stunning_blow", "attack_stun", "stunning_blow");
    targets(hero, 1, NULL, NULL, "stunning_blow_target");
    set_skill("smite", "attack_sword", "smite");
    targets(hero, 1, NULL, "blood_splatter", NULL);
    play_target_fx(head, companion, companion, skill, 1);
    CHECK(stock_calls == 1);
    PTR(hero, MOCK_CLASS) = corpse;
    play_target_fx(head, hero, companion, skill, 1);
    CHECK(stock_calls == 2);
    PTR(hero, MOCK_CLASS) = crusader;
    puts("animation remap, caster removal and target FX PASS");
}

static void switch_to(int32_t index, const char *name, unsigned expected_refreshes)
{
    mock_sprite *old = PTR(hero, MOCK_ACTOR_ANIM);
    unsigned before = clones, inserted = emplacements;
    set_palette(hero, index);
    CHECK(FIELD(hero, MOCK_ACTOR_PALETTE, int32_t) == index && refreshes == expected_refreshes);
    CHECK(old->queued && PTR(hero, MOCK_ACTOR_ANIM) != old);
    CHECK(clones == before + 1 && emplacements == inserted + 1);
    check_actor(hero, name);
    check_preview(hero, name);
    check_actor(companion, NULL);
}

static void caster_rebuild_failure(void)
{
    pack_cache *s = owner(PTR(hero, MOCK_ACTOR_ANIM));
    // Simulate the game replacing just the FX sprite outside the detours.
    destroy_sprite(&PTR(hero, MOCK_ACTOR_FX));
    mock_sprite *stock = make_sprite(vanilla_fx);
    PTR(hero, MOCK_ACTOR_FX) = stock;
    CHECK(s && !owner(stock));
    fail_vector = &s->merged_fx_handles;
    unsigned before = caster_calls;
    const char *name = TEXT_AT(skill, MOCK_SKILL_FX);
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, stock, name, modes, hero, "fxskill", 0)
          == CASTER_RESULT);
    CHECK(!fail_vector && caster_calls == before + 1 && !stock->queued);
    CHECK(last_caster_sprite == stock && last_caster == name && equal(last_caster, "smite"));
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, stock, name, modes, hero, "fxskill", 0)
          == CASTER_RESULT);
    CHECK(caster_calls == before + 2 && stock->queued && owner(last_caster_sprite) == s);
    CHECK(equal(last_caster, "SK2FX"));
    puts("failed caster rebuild preserves sprite and name, retry replaces both PASS");
}

static void live_switches(void)
{
    switch_to(0, NULL, 1);
    switch_to(FIRST_PACK, PACK_A, 2);
    void *first = PTR(node, MOCK_UI_IDLE);
    switch_to(SECOND_PACK, PACK_B, 3);
    CHECK(PTR(node, MOCK_UI_IDLE) != first && previews == 2);
    CHECK(anim_loads == 28 && fx_loads == 4 && ensures == 1);

    // The second pack supplies an independent art file with a caster replacement.
    set_skill("smite", "attack_sword", "smite");
    void *fx = PTR(hero, MOCK_ACTOR_FX);
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, fx, "smite", modes, hero, "fxskill", 0)
          == CASTER_RESULT);
    CHECK(equal(last_caster, "SK2FX") && caster_calls == 3);
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, fx, "other", modes, hero, "fxskill", 0)
          == CASTER_RESULT);
    CHECK(equal(last_caster, "other") && caster_calls == 4);
    targets(hero, 0, "inspiring_cry", "SK2FX", "stunning_blow_target");
    caster_rebuild_failure();
    switch_to(0, NULL, 4);
    switch_to(SECOND_PACK, PACK_B, 5);
    switch_to(FIRST_PACK, PACK_A, 6);
    CHECK(PTR(node, MOCK_UI_IDLE) == first && previews == 2 && anim_loads == 28);
    puts("live vanilla/A/B/vanilla, caster replacement and miss bones PASS");
    puts("single native step and one clone per live rebuild PASS");
}

static void reload_and_reuse(void)
{
    pack_cache *s = owner(PTR(hero, MOCK_ACTOR_ANIM));
    handles *base = (handles *)AT(crusader, MOCK_CLASS_FX);
    handles *globals = (handles *)AT(crusader, MOCK_CLASS_SHARED);
    globals->end = globals->begin;
    base->end = base->begin;
    check_preview(hero, PACK_A);
    CHECK(handle_count(&s->merged_fx_handles) == 2 && !s->shared_ready);
    base->end = base->cap;
    vanilla_fx[0].resource = NULL;
    unsigned before = stock_calls;
    play_target_fx(head, hero, companion, skill, 1);
    CHECK(stock_calls == before + 1 && handle_count(&s->merged_fx_handles) == 2);
    prepare(vanilla_fx, "smite");
    targets(hero, 1, NULL, "blood_splatter", NULL);
    CHECK(s->shared_ready && ensures == 2 && anim_loads == 28);
    // No skill override: the replacement must still precede the namesake stock FX.
    set_skill("unlisted", "idle", "");
    strcpy((char *)skill + MOCK_HIT_CHEST, "inspiring_cry");
    strcpy((char *)skill + MOCK_MISS_HEAD, "SK2FX");
    targets(hero, 1, NULL, "inspiring_cry", NULL);
    targets(hero, 0, NULL, NULL, "SK2FX");
    PTR(PTR(hero, MOCK_ACTOR_ANIM), MOCK_SPRITE_PARTS) = vanilla_anim;
    CHECK(!owner(PTR(hero, MOCK_ACTOR_ANIM)));
    switch_to(FIRST_PACK, PACK_A, 7);
    CHECK(owner(PTR(hero, MOCK_ACTOR_ANIM)) == s);
    puts("FX reload, missing art entry and recycled sprite PASS");
}

static void no_art(void)
{
    prepare(hound_fx, "blackjack");
    prepare(hound_fx + 1, "whistle");
    handle *end = hound_fx + ARRAYSIZE(hound_fx);
    FIELD(hound, MOCK_CLASS_FX, handles) = (handles){hound_fx, end, end};
    set_palette(hunter, BASE);
    init_spine_sprites(hunter);
    check_actor(hunter, HOUND);
    pack_cache *s = owner(PTR(hunter, MOCK_ACTOR_ANIM));
    CHECK(!s->pack->has_art && !s->pack->art && s->pack->fx_count == 7);
    set_skill("blackjack", "attack_club", "blackjack");
    play_animation(hunter, "attack_club", head, 1, 1);
    CHECK(equal(last_animation, "attack_club"));
    // A native FX-only rebuild still needs the pack sprite for stock names.
    destroy_sprite(&PTR(hunter, MOCK_ACTOR_FX));
    mock_sprite *stock = make_sprite(hound_fx);
    PTR(hunter, MOCK_ACTOR_FX) = stock;
    const char *name = TEXT_AT(skill, MOCK_SKILL_FX);
    CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, stock, name, modes, hunter, "fxskill", 0)
          == CASTER_RESULT);
    CHECK(stock->queued && owner(last_caster_sprite) == s && last_caster == name);
    // Independent ABI offsets, in memory order (main/head/chest). Use distinct
    // names to catch swapped bones and collisions with the two class resources.
    strcpy((char *)skill + MOCK_HIT, "blackjack");
    strcpy((char *)skill + MOCK_HIT_HEAD, "guard_dog");
    strcpy((char *)skill + MOCK_HIT_CHEST, "hounds_rush");
    strcpy((char *)skill + MOCK_MISS, "lick_wounds");
    strcpy((char *)skill + MOCK_MISS_HEAD, "whistle");
    strcpy((char *)skill + MOCK_MISS_CHEST, "hounds_harry");
    targets(hunter, 1, "blackjack", "hounds_rush", "guard_dog");
    prepare(hound_fx, "blackjack"); // Force a refresh without another palette change.
    targets(hunter, 0, "lick_wounds", "hounds_harry", "whistle");
    CHECK(ensures == 2);
    puts("Houndmaster without art, pack-first hit and miss FX PASS");
}

static void init_failure(bool fail_step)
{
    _Alignas(8) uint8_t actor[MOCK_OBJECT_SIZE] = {0};
    setup_actor(actor, crusader);
    set_palette(actor, FIRST_PACK);
    pack_cache *s = lookup(registered_class(crusader), FIRST_PACK);
    fail_vector = &s->merged_fx_handles;
    fail_clone = fail_step;
    unsigned before = refreshes, steps = clones;
    init_spine_sprites(actor);
    CHECK(!fail_vector && !fail_clone && !TlsGetValue(init_actor));
    CHECK(refreshes == before + 1 && clones == steps + 1);
    CHECK(FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) == 0);
    CHECK(native_step_sprite != native_anim && native_step_sprite->queued);
    CHECK(same_handle(native_step_sprite->parts, s->anim_handles.begin));
    CHECK((PTR(actor, MOCK_ACTOR_ANIM) != native_anim) == fail_step);
    CHECK(PTR(actor, MOCK_ACTOR_FX) == native_fx && !native_fx->queued);
    CHECK(native_anim->queued == fail_step);
    check_actor(actor, NULL);
    check_textures(actor, PTR(actor, MOCK_ACTOR_ANIM));
    puts(fail_step ? "failed step restore retries animation alone and preserves native FX PASS" :
                     "init FX failure restores native sprites, palette and step PASS");
}

static void failed_live_switch(void)
{
    mock_sprite *anim = PTR(hero, MOCK_ACTOR_ANIM), *fx = PTR(hero, MOCK_ACTOR_FX);
    int32_t index = FIELD(hero, MOCK_ACTOR_PALETTE, int32_t);
    unsigned before = refreshes, created = sprite_count;
    // A corrupt borrowed suffix must never reach the native constructor.
    handle *last = &vanilla_fx[ARRAYSIZE(vanilla_fx) - 1];
    void *saved = last->resource;
    last->resource = NULL;
    set_palette(hero, 0);
    last->resource = saved;
    CHECK(sprite_count == created && refreshes == before);
    CHECK(FIELD(hero, MOCK_ACTOR_PALETTE, int32_t) == index);
    CHECK(PTR(hero, MOCK_ACTOR_ANIM) == anim && PTR(hero, MOCK_ACTOR_FX) == fx);
    fail_clone = true;
    set_palette(hero, SECOND_PACK);
    CHECK(!fail_clone && refreshes == before && FIELD(hero, MOCK_ACTOR_PALETTE, int32_t) == index);
    CHECK(PTR(hero, MOCK_ACTOR_ANIM) == anim && PTR(hero, MOCK_ACTOR_FX) == fx);
    CHECK(sprite_count == created + 2 && sprites[created].queued && sprites[created+1].queued);
    check_actor(hero, PACK_A);
    puts("live switch rollback on invalid class FX and failed step clone PASS");
}

static void recolour_and_rebase(void)
{
    ClassSkinTable *c = registered_class(crusader);
    pack_cache *s = lookup(c, RECOLOUR), *a = lookup(c, FIRST_PACK);
    unsigned before = anim_loads, before_fx = fx_loads, native = stock_calls;
    void *preview_a = a->preview;
    handle *anim_a = a->anim_handles.begin;
    mock_sprite *anim = PTR(companion, MOCK_ACTOR_ANIM);
    mock_sprite *fx = PTR(companion, MOCK_ACTOR_FX);
    unsigned created = sprite_count, steps = emplacements, copied = clones, updated = refreshes;
    set_palette(companion, RECOLOUR);
    CHECK(!owner(anim) && !owner(fx) && PTR(companion, MOCK_ACTOR_ANIM) == anim);
    CHECK(s->loaded && !s->anim_handles.begin && !s->merged_fx_handles.begin && !s->idle_handle && !s->preview);
    CHECK(equal(skeleton(anim->parts), "stock") && equal(anim->textures, COLOUR SLOT_DIR "anim/"));
    update_preview(head, companion);
    CHECK(PTR(node, MOCK_UI_IDLE) == &stock_idle && equal(stock_idle.textures, COLOUR SLOT_DIR "anim/"));
    set_palette(companion, RECOLOUR + 1);
    CHECK(PTR(companion, MOCK_ACTOR_ANIM) == anim && equal(anim->textures, COLOUR BASE_A "anim/"));
    play_animation(companion, "idle", head, 1, 1);
    play_target_fx(head, companion, companion, skill, 1);
    CHECK(equal(last_animation, "idle") && stock_calls == native + 1);
    set_palette(companion, 0);
    check_actor(companion, NULL);
    CHECK(PTR(companion, MOCK_ACTOR_ANIM) == anim && PTR(companion, MOCK_ACTOR_FX) == fx);
    CHECK(equal(anim->textures, BASE_A "anim/") && sprite_count == created && refreshes == updated);
    CHECK(anim_loads == before && fx_loads == before_fx && steps == emplacements && clones == copied);
    puts("same-name recolours change only textures with zero sprite builds or step clones PASS");

    directories *dirs = (directories *)AT(crusader, MOCK_CLASS_PALETTES);
    append_bases = RAW_BASE + 1;
    load_resources(crusader, 1);
    CHECK(c == registered_class(crusader) && c->base_count == BASE + 1 && c->slot_count == TOTAL + 1);
    CHECK(palette_count(dirs) == c->slot_count && equal(dirs->begin[BASE].path, CLASS_DIR "crusader_E/"));
    CHECK(!lookup(c, BASE) && lookup(c, RECOLOUR + 1) == s && lookup(c, FIRST_PACK + 1) == a);
    CHECK(equal(dirs->begin[FIRST_PACK+1].path, MOD_A SLOT_DIR));
    strcpy(dirs->end++->path, CLASS_DIR "crusader_F/");
    load_resources(crusader, 1);
    CHECK(c->base_count == BASE + 2 && equal(dirs->begin[BASE+1].path, CLASS_DIR "crusader_F/"));
    CHECK(lookup(c, FIRST_PACK + 2) == a && palette_count(dirs) == TOTAL + 2);
    for (size_t i = 0; i < RAW_BASE; ++i)
        snprintf(dirs->begin[i].path, sizeof(directory), CLASS_DIR "crusader_%c/", 'A' + (int)i);
    dirs->end = dirs->begin + RAW_BASE;
    load_resources(crusader, 1);
    CHECK(c->base_count == BASE && c->slot_count == TOTAL && lookup(c, FIRST_PACK) == a &&
          a->anim_handles.begin == anim_a);
    CHECK(check_preview(hero, PACK_A) == preview_a && anim_loads == before && fx_loads == before_fx);
    puts("native append and reset rebase slots while retaining live caches PASS");
}

static pack_cache *register_flagellant(size_t originals)
{
    // Reconstruct both the class and its palette vector in the same storage.
    memset(flagellant, 0, sizeof(crusader));
    memset(palettes[2], 0, sizeof(palettes[2]));
    for (size_t i = 0; i < originals; ++i)
        snprintf(palettes[2][i].path, sizeof(directory), DLC "flagellant_%c/", 'A' + (int)i);
    setup_class(flagellant, 2, "Flagellant", originals);
    size_t kept = originals >= RAW_BASE ? originals - 3 : originals;
    directories *dirs = (directories *)AT(flagellant, MOCK_CLASS_PALETTES);
    ClassSkinTable *c = registered_class(flagellant);
    CHECK(c && c->base_count == kept && c->fallback_palette == 0 && palette_count(dirs) == kept + 1);
    CHECK(!lookup(c, (int32_t)kept - 1) && equal(dirs->begin[kept].path, FLAG_SLOT));
    pack_cache *s = lookup(c, (int32_t)kept);
    CHECK(s && !s->loaded && !s->failed);
    CHECK(equal(s->pack->class_id, "flagellant") && equal(s->pack->pack_name, FLAG));
    prepare(&flag_fx, "stock_target");
    prepare(flag_shared, "already_shared");
    FIELD(flagellant, MOCK_CLASS_FX, handles) = (handles){&flag_fx, &flag_fx+1, &flag_fx+1};
    FIELD(flagellant, MOCK_CLASS_SHARED, handles) =
        (handles){flag_shared, flag_shared + 1, flag_shared + ARRAYSIZE(flag_shared)};
    memset(penitent, 0, sizeof(penitent));
    setup_actor(penitent, flagellant);
    return s;
}

static void fallback_preview(int32_t index)
{
    unsigned before = stock_previews;
    flag_idle.textures[0] = '\0';
    set_palette(penitent, index); // Before sprite init, the saved index is still unvalidated.
    CHECK(FIELD(penitent, MOCK_ACTOR_PALETTE, int32_t) == index);
    update_preview(head, penitent);
    CHECK(stock_previews == before && PTR(flag_node, MOCK_UI_IDLE) == &flag_idle);
    CHECK(equal(flag_idle.textures, DLC "flagellant_A/anim/"));
}

static void finish_campaign(unsigned expected_previews)
{
    unsigned before = destroyed, forwarded = unloads, pending = 0;
    for (unsigned i = 0; i < sprite_count; ++i)
        if (sprites[i].is_preview && !sprites[i].queued)
            ++pending;
    CHECK(pending == expected_previews);
    unload_campaign(branch);
    CHECK(unloads == forwarded + 1 && destroyed == before + expected_previews);
}

static void check_priority_change(void)
{
    // Same object address, fresh native vector and a different campaign order.
    directories *dirs = (directories *)AT(crusader, MOCK_CLASS_PALETTES);
    for (size_t i = 0; i < RAW_BASE; ++i)
        snprintf(dirs->begin[i].path, sizeof(directory), CLASS_DIR "crusader_%c/", 'A' + (int)i);
    dirs->end = dirs->cap = dirs->begin + RAW_BASE;
    load_resources(crusader, 1);
    ClassSkinTable *c = registered_class(crusader);
    pack_cache *s = lookup(c, BASE);
    CHECK(c && c->base_count == BASE && c->fallback_palette == 0 && c->slot_count == TOTAL);
    CHECK(dirs->begin == relocated && palette_count(dirs) == TOTAL);
    CHECK(s && equal(s->pack->pack_name, PACK_B) && lookup(c, BASE+2) == s);
    CHECK(!lookup(c, 0) && lookup(c, 1) == s && !registered_class(hound));
    CHECK(equal(dirs->begin[BASE+2].path, MOD_B BASE_A));
    CHECK(equal(dirs->begin[BASE+4].path, COLOUR BASE_A));
    CHECK(equal(dirs->begin[TOTAL-1].path, MOD_A SLOT_DIR));
    puts("campaign reorder and vector relocation keep every physical slot PASS");

    _Alignas(8) uint8_t actor[MOCK_OBJECT_SIZE] = {0};
    setup_actor(actor, crusader);
    set_palette(actor, BASE);
    fail_asset = true;
    update_preview(head, actor);
    CHECK(!fail_asset && s->failed && PTR(node, MOCK_UI_IDLE) == &stock_idle);
    CHECK(equal(stock_idle.textures, BASE_A "anim/"));
    init_spine_sprites(actor);
    CHECK(FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) == 0 && !owner(PTR(actor, MOCK_ACTOR_ANIM)));
    set_palette(actor, INT32_MAX);
    CHECK(FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) == 0);
    dirs->end = dirs->begin;
    load_resources(crusader, 1);
    CHECK(c->fallback_palette == -1 && lookup(c, 0) == s);
    set_palette(actor, 0);
    CHECK(FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) == -1);
    puts("failed skin falls back to first base slot or minus one PASS");
}

static void standalone_unmount(void)
{
    begin_campaign(1);
    load_resources(hound, 1);
    CHECK(registered_class(hound) && registered_class(hound)->slot_count == BASE + 1);
    CHECK(palette_count((directories *)AT(hound, MOCK_CLASS_PALETTES)) == BASE + 1);
    entered_lookup = CreateEventW(NULL, TRUE, FALSE, NULL);
    resume_lookup = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(entered_lookup && resume_lookup);
    // An IO callback may arrive while a game hook holds the sprite lock.
    EnterCriticalSection(&lock);
    HANDLE thread = CreateThread(NULL, 0, resolve_worker, NULL, 0, NULL);
    CHECK(thread && WaitForSingleObject(entered_lookup, 5000) == WAIT_OBJECT_0);
    LeaveCriticalSection(&lock);
    expect_mounted = true;
    unmount_campaign_mods(branch);
    CHECK(!mounted && !classes && !bindings);
    begin_campaign(0);
    CHECK(SetEvent(resume_lookup) && WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    CloseHandle(entered_lookup);
    CloseHandle(resume_lookup);
    entered_lookup = resume_lookup = NULL;
    puts("in-flight IO survives standalone unmount and campaign change PASS");

    expect_mounted = false;
    for (int i = 0; i < 2; ++i) {
        if (i)
            begin_campaign(3);
        directories *v = (directories *)AT(hound, MOCK_CLASS_PALETTES);
        for (size_t j = 0; j < RAW_BASE; ++j)
            snprintf(v->begin[j].path, sizeof(directory), "heroes/houndmaster/houndmaster_%c/", 'A' + (int)j);
        v->end = v->begin + RAW_BASE;
        load_resources(hound, 1);
        ClassSkinTable *h = registered_class(hound);
        CHECK(h && !h->skins && h->slot_count == BASE && h->base_count == BASE);
        CHECK(h->fallback_palette == 0 && equal(h->slots[0].palette.path, "heroes/houndmaster/houndmaster_A/"));
        strcpy((char *)corpse + MOCK_CLASS_ROOT, "heroes");
        strcpy((char *)corpse + MOCK_CLASS_ID, "custom");
        load_resources(corpse, 0);
        CHECK(!registered_class(corpse));
        load_resources(corpse, 1);
        CHECK(registered_class(corpse) && registered_class(corpse)->fallback_palette == -1);
        v = (directories *)AT(crusader, MOCK_CLASS_PALETTES);
        for (size_t j = 0; j < RAW_BASE; ++j)
            snprintf(palettes[0][j].path, sizeof(directory), CLASS_DIR "crusader_%c/", 'A' + (int)j);
        *v = (directories){palettes[0], palettes[0] + RAW_BASE, palettes[0] + ARRAYSIZE(palettes[0])};
        load_resources(crusader, 1);
        ClassSkinTable *c = registered_class(crusader);
        CHECK(c && c->base_count == BASE && c->slot_count == BASE + (i ? 2 : 0));
        if (i) {
            CHECK(lookup(c, BASE) && !lookup(c, BASE)->pack->anim_count);
            CHECK(equal(v->begin[BASE+1].path, COLOUR BASE_A));
        } else {
            check_resolve(IDLE, NULL, 601, 0);
        }
        finds = 0;
        mock_path old[1];
        mock_paths found = {old, old, old + 1};
        storage_find_files_alt_dir(branch, &found, &device, 3, CLASS_DIR "anim", "*", 1, 0, 0);
        CHECK(finds == (i ? 0u : 1u));
        finish_campaign(0);
        unmount_campaign_mods(branch);
    }
    CHECK(unmounts == 4);
    puts("empty and recolour-only campaigns register every hero class PASS");
}

static void independent_layers(void)
{
    begin_campaign(4);
    directories *dirs = (directories *)AT(crusader, MOCK_CLASS_PALETTES);
    dirs->end = dirs->begin;
    unsigned calls = loads_without_palettes, pushed = pushes;
    append_bases = RAW_BASE;
    load_resources(crusader, 0);
    CHECK(loads_without_palettes == calls + 1 && append_bases == RAW_BASE);
    CHECK(!registered_class(crusader) && !palette_count(dirs) && pushes == pushed);
    load_resources(crusader, 1);
    ClassSkinTable *c = registered_class(crusader);
    CHECK(c && c->base_count == BASE && c->slot_count == BASE + 7 && pushes == pushed + 7);
    CHECK(equal(dirs->begin[0].path, BASE_A) && equal(dirs->begin[BASE].path, "mods/Layers/" BASE_A));
    for (size_t i = 0; i < 4; ++i) {
        char want[DD_ABI_DIRECTORY_CAP];
        snprintf(want, sizeof(want), "mods/Tint/" CLASS_DIR "crusader_%c/", 'A' + (int)i);
        CHECK(equal(dirs->begin[BASE + 3 + i].path, want));
    }
    palette_binding *slots = c->slots;
    load_resources(crusader, 0);
    CHECK(loads_without_palettes == calls + 2 && c->slots == slots && pushes == pushed + 7);
    puts("LoadResources without palettes defers registration and preserves an existing table PASS");

    pack_cache *s = lookup(c, BASE);
    CHECK(s && !s->pack->anim_count && s->pack->fx_count == 2 && s->pack->has_art);
    unsigned steps = clones, inserts = emplacements, updates = refreshes, loads = anim_loads;
    _Alignas(8) uint8_t actor[MOCK_OBJECT_SIZE] = {0};
    setup_actor(actor, crusader);
    set_palette(actor, BASE);
    fail_vector = &s->merged_fx_handles;
    init_spine_sprites(actor);
    CHECK(!fail_vector && !s->failed && s->loaded && !s->anim_handles.begin);
    CHECK(FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) == 0 && native_anim == native_step_sprite);
    CHECK(PTR(actor, MOCK_ACTOR_ANIM) == native_anim && PTR(actor, MOCK_ACTOR_FX) == native_fx);
    check_actor(actor, NULL);
    check_textures(actor, native_anim);
    unsigned created = sprite_count;
    fail_vector = &s->merged_fx_handles;
    set_palette(actor, BASE);
    CHECK(!fail_vector && FIELD(actor, MOCK_ACTOR_PALETTE, int32_t) == 0);
    CHECK(PTR(actor, MOCK_ACTOR_FX) == native_fx && !native_fx->queued);
    check_textures(actor, native_anim);
    set_palette(actor, BASE);
    mock_sprite *fx = PTR(actor, MOCK_ACTOR_FX);
    CHECK(native_fx->queued && owner(fx) == s && sprite_count == created + 1);
    CHECK(equal(native_anim->textures, "mods/Layers/" BASE_A "anim/"));
    set_palette(actor, BASE + 2);
    mock_sprite *base_fx = PTR(actor, MOCK_ACTOR_FX);
    CHECK(fx->queued && !owner(base_fx) && equal(native_anim->textures, COLOUR BASE_A "anim/"));
    set_palette(actor, BASE + 3);
    CHECK(equal(native_anim->textures, "mods/Tint/" BASE_A "anim/"));
    CHECK(lookup(c, BASE + 2) != lookup(c, BASE + 3));
    set_palette(actor, BASE + 4);
    CHECK(equal(native_anim->textures, "mods/Tint/" CLASS_DIR "crusader_B/anim/"));
    set_palette(actor, BASE + 6);
    CHECK(equal(native_anim->textures, "mods/Tint/" CLASS_DIR "crusader_D/anim/"));
    set_palette(actor, 0);
    CHECK(PTR(actor, MOCK_ACTOR_ANIM) == native_anim && PTR(actor, MOCK_ACTOR_FX) == base_fx);
    CHECK(!base_fx->queued && sprite_count == created + 2);
    check_step(actor);

    _Alignas(8) uint8_t other[MOCK_OBJECT_SIZE] = {0};
    setup_actor(other, crusader);
    set_palette(other, BASE);
    init_spine_sprites(other);
    CHECK(PTR(other, MOCK_ACTOR_ANIM) == native_anim && native_step_sprite == native_anim);
    CHECK(native_fx->queued && owner(PTR(other, MOCK_ACTOR_FX)) == s);
    CHECK(sprite_count == created + 5 && anim_loads == loads && refreshes == updates);
    CHECK(clones == steps && emplacements == inserts);
    check_step(other);
    check_textures(other, native_anim);
    puts("FX-only changes and init rollback keep the original animation and step PASS");

    // The class definition remains visible behind a skin with the same slot name.
    strcpy(alternatives[0].path, "mods/Layers/");
    alternatives[1] = alternatives[2];
    device.end = alternatives + 2;
    const char *idle = "heroes/custom/anim/crusader.sprite.idle.skel";
    check_resolve(idle, "mods/NewHero/heroes/custom/anim/crusader.sprite.idle.skel", 301, 0);
    check_resolve("heroes/custom/custom.info.darkest", NULL, 601, 0);
    const char *items[] = {"heroes/custom/custom_A/"};
    find_items = items;
    find_count = 1;
    mock_paths found = {moved, moved, moved + ARRAYSIZE(moved)};
    storage_find_files_alt_dir(branch, &found, &device, 0, "heroes/custom", "*", 1, 0, 0);
    CHECK(found.end == moved);
    storage_find_files_alt_dir(branch, &found, &device, 1, "heroes/custom", "*", 1, 0, 0);
    CHECK(found.end == moved + 1 && equal(moved[0].path, "mods/NewHero/heroes/custom/custom_A/"));
    strcpy(palettes[2][0].path, moved[0].path);
    setup_class(corpse, 2, "custom", 1);
    c = registered_class(corpse);
    s = lookup(c, 1);
    CHECK(c && c->base_count == 1 && c->slot_count == 2 && !lookup(c, 0));
    CHECK(s && s->pack->anim_count && !s->pack->fx_count);
    CHECK(equal(c->slots[1].palette.path, "mods/Layers/heroes/custom/custom_A/"));
    FIELD(corpse, MOCK_CLASS_FX, handles) = FIELD(crusader, MOCK_CLASS_FX, handles);
    _Alignas(8) uint8_t custom[MOCK_OBJECT_SIZE] = {0};
    setup_actor(custom, corpse);
    init_spine_sprites(custom);
    CHECK(equal(native_anim->textures, "mods/NewHero/heroes/custom/custom_A/anim/"));
    created = sprite_count;
    set_palette(custom, 1);
    CHECK(owner(PTR(custom, MOCK_ACTOR_ANIM)) == s && !s->merged_fx_handles.begin);
    CHECK(PTR(custom, MOCK_ACTOR_FX) == native_fx && !native_fx->queued);
    check_textures(custom, PTR(custom, MOCK_ACTOR_ANIM));
    set_palette(custom, 0);
    CHECK(!owner(PTR(custom, MOCK_ACTOR_ANIM)) && PTR(custom, MOCK_ACTOR_FX) == native_fx);
    CHECK(sprite_count == created + 2 && clones == steps + 2 && refreshes == updates + 2);
    check_step(custom);
    puts("new hero definition supplies the base and a separate skeleton skin keeps its FX PASS");
    finish_campaign(0);
}

static void campaign_reload(void)
{
    flagellant = malloc(sizeof(crusader));
    CHECK(flagellant);
    pack_cache *s = register_flagellant(RAW_BASE);
    int partial = resource_count;
    fail_asset = true;
    fallback_preview(BASE);
    CHECK(!fail_asset && s->failed && !s->loaded && !s->idle_handle);
    CHECK(resource_count - partial == (int)s->pack->anim_count + 1);
    for (int i = 0; i < resource_count; ++i)
        CHECK(resources[i].releases == (unsigned)(i >= partial));
    int after = resource_count;
    fallback_preview(BASE);
    CHECK(resource_count == after); // Disabled for the remainder of this campaign.

    ClassSkinTable *c = registered_class(crusader);
    pack_cache *a = lookup(c, FIRST_PACK), *b = lookup(c, SECOND_PACK);
    CHECK(a->preview && b->preview && a->preview != b->preview);
    CHECK(c->original_idle == &stock_idle && PTR(node, MOCK_UI_IDLE) == a->preview);
    CHECK(handle_count(&a->merged_fx_handles) == a->pack->fx_count + ARRAYSIZE(vanilla_fx));
    CHECK(handle_count(&b->merged_fx_handles) == b->pack->fx_count + ARRAYSIZE(vanilla_fx));
    finish_campaign(2);
    puts("restore UI, queue each preview once and release only owned handles PASS");

    unmount_campaign_mods(branch);
    CHECK(unmounts == 1 && !mounted);
    begin_campaign(2);
    check_priority_change();
    s = register_flagellant(RAW_BASE + 1);
    set_palette(penitent, BASE); // The failed extended slot is now native flagellant_E.
    unsigned before = stock_previews;
    update_preview(head, penitent);
    CHECK(stock_previews == before + 1 && !s->loaded && PTR(flag_node, MOCK_UI_IDLE) == &flag_idle);
    puts("same address and hash, reset failed pack and rebase slots from 1 to 2 PASS");

    // Fail preview construction before the class acquires its raid FX.
    handles *base = (handles *)AT(flagellant, MOCK_CLASS_FX);
    base->end = base->begin;
    fail_single = true;
    fallback_preview(BASE + 1);
    CHECK(!fail_single && s->loaded && !s->failed && !s->preview && !retry_name);
    base->end = base->cap;
}

static void shared_retry_and_preview(void)
{
    pack_cache *s = lookup(registered_class(flagellant), BASE + 1);
    const dd_skin_art_table *art = s->pack->art;
    CHECK(art && art->has_act_out_display && !*art->attack_friendly_targchestfx);
    CHECK(equal(art->deathfx, "death_only") && equal(art->attack_friendly_fx, "friendly_only"));
    CHECK(art->skill_count == 3 && equal(art->skills[0].fx, "transform"));
    update_preview(head, penitent);
    mock_sprite *idle = PTR(flag_node, MOCK_UI_IDLE);
    CHECK(idle && idle == s->preview && idle != &flag_idle);
    CHECK(equal(skeleton(idle->parts), s->pack->idle_skel) && equal(idle->textures, FLAG_SLOT "anim/"));
    CHECK(retry_name && !s->shared_ready);
    handles *globals = (handles *)AT(flagellant, MOCK_CLASS_SHARED);
    CHECK(!has_fx(globals, retry_name));
    for (size_t i = 0; i < ARRAYSIZE(missing); ++i)
        CHECK(attempts[i] == 1);
    update_preview(head, penitent);
    CHECK(s->shared_ready && handle_count(globals) == 1 + ARRAYSIZE(missing));
    for (size_t i = 0; i < ARRAYSIZE(missing); ++i) {
        CHECK(has_fx(globals, missing[i]));
        CHECK(attempts[i] == (equal(missing[i], retry_name) ? 2u : 1u));
    }
    puts("six missing targets only, retry failed ensure before shared_ready PASS");

    fallback_preview(INT32_MAX);
    puts("safe original directory on load failure, creation failure and invalid index PASS");

    set_palette(penitent, BASE);
    init_spine_sprites(penitent);
    CHECK(!owner(PTR(penitent, MOCK_ACTOR_ANIM)) && !owner(PTR(penitent, MOCK_ACTOR_FX)));
    set_palette(penitent, BASE + 1);
    CHECK(FIELD(penitent, MOCK_ACTOR_PALETTE, int32_t) == BASE + 1);
    check_actor(penitent, FLAG);
    update_preview(head, penitent);
    CHECK(PTR(flag_node, MOCK_UI_IDLE) == idle);
}

static void dlc_skills(void)
{
    static const struct {
        uint8_t move, riposte;
        const char *anim, *fx, *main, *chest, *face;
    } cases[] = {
        {0, 0, "attack_punish", "transform", "hit_main", "hit_chest", "hit_head"},
        {1, 0, "walk", "punish", "redeem_target", NULL, NULL},
        {0, 1, "attack_suffer", "redeem_target", "stock_target", NULL, "already_shared"}
    };
    set_skill("same", "base_anim", "base_fx");
    for (size_t i = 0; i < ARRAYSIZE(cases); ++i) {
        skill[MOCK_IS_MOVE] = cases[i].move;
        skill[MOCK_IS_RIPOSTE] = cases[i].riposte;
        play_animation(penitent, "base_anim", head, 1, 1);
        CHECK(equal(last_animation, cases[i].anim));
        void *fx = PTR(penitent, MOCK_ACTOR_FX);
        CHECK(play_fx_on_sprite(manager, node, CASTER_FLAGS, fx, "base_fx", modes, penitent, "fxskill", 0)
              == CASTER_RESULT);
        CHECK(last_caster_sprite == fx && equal(last_caster, cases[i].fx));
        targets(penitent, 1, cases[i].main, cases[i].chest, cases[i].face);
        if (!i)
            targets(penitent, 0, "miss_main", "miss_chest", "miss_head");
        else
            targets(penitent, 0, NULL, NULL, NULL);
    }
    for (size_t i = 0; i < ARRAYSIZE(missing); ++i)
        CHECK(attempts[i] == (equal(missing[i], retry_name) ? 2u : 1u));
    puts("DLC hero and uppercase pack, monsters excluded, live skin and preview PASS");
    puts("same ID combat, move and riposte animation, caster and target overrides PASS");
}

static void check_base_palette_filtering(void)
{
    begin_campaign(4);
    directories *dirs = (directories *)AT(corpse, MOCK_CLASS_PALETTES);

    // 1. MOD hero classes (relative mods/ and external/Workshop paths) keep all A-D slots.
    const char *mod_prefixes[] = {"mods/NewHero/", "Z:/workshop/12345/"};
    for (size_t p = 0; p < ARRAYSIZE(mod_prefixes); ++p) {
        memset(corpse, 0, sizeof(corpse));
        for (size_t i = 0; i < RAW_BASE; ++i)
            snprintf(palettes[2][i].path, sizeof(directory), "%sheroes/custom/custom_%c/",
                     mod_prefixes[p], 'A' + (int)i);
        setup_class(corpse, 2, "custom", RAW_BASE);
        ClassSkinTable *c = registered_class(corpse);
        CHECK(c && c->base_count == RAW_BASE && c->slot_count == RAW_BASE + 1);
        CHECK(palette_count(dirs) == RAW_BASE + 1);
        for (size_t i = 0; i < RAW_BASE; ++i) {
            char want[DD_ABI_DIRECTORY_CAP];
            snprintf(want, sizeof(want), "%sheroes/custom/custom_%c/", mod_prefixes[p], 'A' + (int)i);
            CHECK(!lookup(c, (int32_t)i) && equal(dirs->begin[i].path, want));
        }
        CHECK(lookup(c, RAW_BASE) && equal(dirs->begin[RAW_BASE].path, "mods/Layers/heroes/custom/custom_A/"));
        clear_registry();
    }

    // 2. Official DLC (multi-segment and single-segment, mixed case and backslashes) hides B-D.
    memset(corpse, 0, sizeof(corpse));
    const char *dlc_slots[] = {
        "dlc/1117860_arena_mp/heroes/musketeer/musketeer_A/",
        "DLC\\445700_Musketeer\\Heroes\\Musketeer\\MUSKETEER_B\\",
        "dlc/445700_musketeer/heroes/musketeer/musketeer_C/",
        "dlc/445700_musketeer/heroes/musketeer/musketeer_D/"
    };
    for (size_t i = 0; i < ARRAYSIZE(dlc_slots); ++i)
        strcpy(palettes[2][i].path, dlc_slots[i]);
    setup_class(corpse, 2, "musketeer", ARRAYSIZE(dlc_slots));
    ClassSkinTable *c = registered_class(corpse);
    CHECK(c && c->base_count == 1 && c->slot_count == 1 && palette_count(dirs) == 1);
    CHECK(equal(dirs->begin[0].path, dlc_slots[0]));

    // 3. Repeated LoadResources: hidden-first re-append and lone hidden append remain idempotent.
    const char *hidden_first[] = {dlc_slots[1], dlc_slots[0], dlc_slots[2], dlc_slots[3]};
    for (size_t i = 0; i < ARRAYSIZE(hidden_first); ++i)
        strcpy(dirs->end++->path, hidden_first[i]);
    load_resources(corpse, 1);
    CHECK(c->base_count == 1 && c->slot_count == 1 && palette_count(dirs) == 1);
    CHECK(equal(dirs->begin[0].path, dlc_slots[0]));
    strcpy(dirs->end++->path, dlc_slots[2]);
    load_resources(corpse, 1);
    CHECK(c->base_count == 1 && c->slot_count == 1 && palette_count(dirs) == 1);
    CHECK(equal(dirs->begin[0].path, dlc_slots[0]));
    clear_registry();

    // 4. Non-B/C/D and prefixed vanilla slots stay alongside A.
    memset(corpse, 0, sizeof(corpse));
    const char *mixed[] = {
        BASE_A, CLASS_DIR "crusader_B/", CLASS_DIR "crusader_C/", CLASS_DIR "crusader_D/",
        CLASS_DIR "crusader_E/", CLASS_DIR "extra_crusader_B/"
    };
    for (size_t i = 0; i < ARRAYSIZE(mixed); ++i)
        strcpy(palettes[2][i].path, mixed[i]);
    setup_class(corpse, 2, "crusader", ARRAYSIZE(mixed));
    c = registered_class(corpse);
    CHECK(c && c->base_count == 3 && c->slot_count == 3 + 7);
    CHECK(equal(dirs->begin[0].path, BASE_A) &&
          equal(dirs->begin[1].path, CLASS_DIR "crusader_E/") &&
          equal(dirs->begin[2].path, CLASS_DIR "extra_crusader_B/"));
    clear_registry();

    // 5. Safety guard: a vanilla class missing A keeps its B-D slots instead of emptying base.
    memset(corpse, 0, sizeof(corpse));
    for (size_t i = 0; i < 3; ++i)
        snprintf(palettes[2][i].path, sizeof(directory), "heroes/jester/jester_%c/", 'B' + (int)i);
    setup_class(corpse, 2, "jester", 3);
    c = registered_class(corpse);
    CHECK(c && c->base_count == 3 && c->slot_count == 3 && palette_count(dirs) == 3);
    CHECK(equal(dirs->begin[0].path, "heroes/jester/jester_B/") &&
          equal(dirs->begin[2].path, "heroes/jester/jester_D/"));
    clear_registry();

    // 6. Old saved out-of-range index (e.g. 3 after B-D hidden) clamps safely to A.
    memset(corpse, 0, sizeof(corpse));
    for (size_t i = 0; i < RAW_BASE; ++i)
        snprintf(palettes[2][i].path, sizeof(directory), "heroes/jester/jester_%c/", 'A' + (int)i);
    setup_class(corpse, 2, "jester", RAW_BASE);
    FIELD(corpse, MOCK_CLASS_FX, handles) = FIELD(crusader, MOCK_CLASS_FX, handles);
    _Alignas(8) uint8_t saved_hero[MOCK_OBJECT_SIZE] = {0};
    setup_actor(saved_hero, corpse);
    set_palette(saved_hero, 3);
    init_spine_sprites(saved_hero);
    CHECK(FIELD(saved_hero, MOCK_ACTOR_PALETTE, int32_t) == 0);
    CHECK(equal(native_anim->textures, "heroes/jester/jester_A/anim/"));
    finish_campaign(0);
    puts("vanilla/DLC B-D filtering preserves MOD classes, extra slots, guard and idempotency PASS");
}

int main(void)
{
    setup();
    check_resolution();
    check_enumeration();
    check_abi_lookups();
    coexistence();
    crusader_skills();
    live_switches();
    reload_and_reuse();
    no_art();
    init_failure(false);
    init_failure(true);
    failed_live_switch();
    recolour_and_rebase();
    campaign_reload();
    shared_retry_and_preview();
    dlc_skills();
    finish_campaign(1);
    free(flagellant);
    standalone_unmount();
    independent_layers();
    check_base_palette_filtering();
    release(saved_game_root);
    TlsFree(mount_scope);
    TlsFree(act_out_performer);
    TlsFree(init_actor);
    DeleteCriticalSection(&lock);
    puts("runtime core PASS");
    return 0;
}
