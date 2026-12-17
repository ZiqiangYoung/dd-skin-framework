// Exercise the hero roster and scenes under Proton with the local winmm.dll attached.
// 1. All 18 real workspace ZIMIK-SKIN-* packs loaded simultaneously (including DLC).
// 2. Same-class 3-skeleton coexistence (Vanilla + ZIMIK + synthetic 2nd pack).
// 3. RaidResults::SetupDeadHero end-to-end (missing/valid/broken dead.skel, stock, nested).
// 4. PrisonerCurio::SetupHero end-to-end (custom, broken/failed idle.skel, OOB, stock).
#include "skin_internal.h"

#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "roster and scenes line %d: %s\n", __LINE__, #x); \
    exit(1); \
} } while (0)

#define ZIMIK "ZIMIK-SKIN-"
#define DLC_FLAG "dlc/580100_crimson_court/features/flagellant/"
#define DLC_MUSK "dlc/445700_musketeer/"
#define DLC_SB   "dlc/702540_shieldbreaker/"

enum { VANILLA = 4, STOCK5 = 5, KEPT_VANILLA = 1, FX_ID = 41, TARGET_ID = 73, FX_FLAGS = 19 };

// Pin class, actor and UI offsets independently of runtime helper macros.
_Static_assert(DD_ABI_CLASS_ID == 0x08 && DD_ABI_CLASS_BASE_ID == 0x48 &&
               DD_ABI_CLASS_PALETTES == 0x5e0 && DD_ABI_CLASS_ROOT == 0x9f8,
               "hero class ABI");
_Static_assert(DD_ABI_ACTOR_PALETTE == 0xb68 && DD_ABI_ACTOR_ANIM == 0x10c0 &&
               DD_ABI_ACTOR_FX == 0x10c8 && DD_ABI_UI_NODE_IDLE == 0x60,
               "actor/UI ABI");

typedef struct {
    _Alignas(8) uint8_t data[0x20];
    char path[DD_ABI_RESOURCE_CAP];
    uint8_t *bytes;
    size_t size;
    bool owned, invalid;
    unsigned releases;
} resource;

typedef struct {
    _Alignas(8) uint8_t data[0xa0];
    const handles *source;
    handle single_handle;
    char textures[STOCK_DIR_CAP];
    char anim_name[64];
    bool has_textures, is_preview, retired;
} sprite;

typedef struct {
    _Alignas(8) uint8_t data[0xb60];
    directory path, palettes[12];
    handle anim, fx, shared[32];
} class_fixture;

typedef struct {
    _Alignas(8) uint8_t data[0x80];
} ui_node_fixture;

typedef struct {
    _Alignas(8) uint8_t data[0x1300];
    class_fixture *object;
} actor;

typedef struct {
    char path[DD_ABI_RESOURCE_CAP];
    uint8_t textures;
    bool invalid;
} spine_call;

typedef struct {
    const char *id;
    const char *pack;
    const char *mount;
    const char *stock_fx;
    size_t orig_palettes;
    size_t added_slots;
    bool expect_fx;
    bool expect_art;
} class_spec;

static const class_spec ROSTER[18] = {
    {"abomination",   ZIMIK "Abomination",   "",       "transform",        VANILLA, 1, false, true},
    {"antiquarian",   ZIMIK "Antiquarian",   "",       "flashpowder",      VANILLA, 1, true,  true},
    {"arbalest",      ZIMIK "Arbalest",      "",       "sniper_shot",      VANILLA, 1, true,  true},
    {"bounty_hunter", ZIMIK "Bounty_Hunter", "",       "collect_bounty",   VANILLA, 1, true,  true},
    {"crusader",      ZIMIK "Crusader",      "",       "smite",            VANILLA, 7, true,  true},
    {"flagellant",    ZIMIK "Flagellant",    DLC_FLAG, "punish",           VANILLA, 1, true,  true},
    {"grave_robber",  ZIMIK "Grave_Robber",  "",       "pick_to_the_face", VANILLA, 1, true,  true},
    {"hellion",       ZIMIK "Hellion",       "",       "wicked_hack",      VANILLA, 1, false, true},
    {"highwayman",    ZIMIK "Highwayman",    "",       "wicked_slice",     VANILLA, 2, false, true},
    {"houndmaster",   ZIMIK "Houndmaster",   "",       "blackjack",        VANILLA, 1, true,  false},
    {"jester",        ZIMIK "Jester",        "",       "dirk_stab",        VANILLA, 1, true,  true},
    {"leper",         ZIMIK "Leper",         "",       "withstand",        VANILLA, 1, false, true},
    {"man_at_arms",   ZIMIK "Man-at-Arms",   "",       "riposte",          VANILLA, 1, true,  true},
    {"musketeer",     ZIMIK "Musketeer",     DLC_MUSK, "aimed_shot",       VANILLA, 1, true,  true},
    {"occultist",     ZIMIK "Occultist",     "",       "sacrificial_stab", VANILLA, 2, true,  true},
    {"plague_doctor", ZIMIK "Plague_Doctor", "",       "noxious_blast",    STOCK5,  1, true,  true},
    {"shieldbreaker", ZIMIK "Shieldbreaker", DLC_SB,   "pierce",           VANILLA, 1, true,  true},
    {"vestal",        ZIMIK "Vestal",        "",       "mace_bash",        VANILLA, 2, true,  true},
};

enum {
    IDX_ARBALEST = 2, IDX_CRUSADER = 4, IDX_FLAGELLANT = 5,
    IDX_HIGHWAYMAN = 8, IDX_OCCULTIST = 14, IDX_PLAGUE_DOCTOR = 15, IDX_VESTAL = 17
};

static resource resources[2048];
static sprite sprites[512], stock_idles[18];
static ui_node_fixture ui_head, ui_nil, ui_nodes[18];
static class_fixture roster[18], zero_stock_class;
static actor roster_heroes[18], roster_vanilla[18], victim;
static _Alignas(8) uint8_t skill[1024];
static void *vtbl[10], *ui_tree = &ui_head, *manager = &sprites, *resource_manager = &resources;
static uint32_t step_hash = 0x51a3c9e7u;
static void *step_vtable[1];
static int timeline, queue, panel, prisoner_prop;

static unsigned resource_count, sprite_count, invalid_releases;
static unsigned preview_creates, stock_preview_calls, refresh_calls;
static spine_call spine_log[16];
static unsigned spine_log_count;

static void reset_spine_log(void)
{
    spine_log_count = 0;
}

static resource *prepare(handle *h, const char *path)
{
    CHECK(resource_count < ARRAYSIZE(resources));
    resource *r = &resources[resource_count];
    memset(r, 0, sizeof(*r));
    *h = (handle){(int)resource_count++, 1, r};
    PTR(r, DD_ABI_SPINE_SKELETON_DATA) = r;
    PTR(r, DD_ABI_SPINE_ANIMATION_STATE_DATA) = r;
    snprintf(r->path, sizeof(r->path), "%s", path);
    return r;
}

static handle *native_get_spine(handle *h, const char *path, uint8_t textures, void *fn)
{
    CHECK(!PTR(fn, DD_ABI_FUNCTION_IMPL) && path && *path);
    resource *r = prepare(h, path);
    if (!strncmp(path, "mods/", 5)) {
        CHECK(strstr(path, textures ? "/fx/" : "/anim/") != NULL);
        FILE *file = fopen(path, "rb");
        CHECK(file && !fseek(file, 0, SEEK_END));
        long length = ftell(file);
        CHECK(length > 0 && !fseek(file, 0, SEEK_SET));
        r->size = (size_t)length;
        r->bytes = malloc(r->size);
        CHECK(r->bytes && fread(r->bytes, 1, r->size, file) == r->size);
        fclose(file);
        r->owned = true;
        if (r->size >= 12 && !memcmp(r->bytes, "BROKEN_SPINE", 12)) {
            r->invalid = true;
            PTR(r, DD_ABI_SPINE_ANIMATION_STATE_DATA) = NULL;
        }
    }
    if (spine_log_count < ARRAYSIZE(spine_log)) {
        spine_call *c = &spine_log[spine_log_count++];
        snprintf(c->path, sizeof(c->path), "%s", path);
        c->textures = textures;
        c->invalid = r->invalid;
    }
    return h;
}

static void *get_resource(handle *h)
{
    return h->resource;
}

static void release_resource(void *mgr, handle *h)
{
    CHECK(mgr == resource_manager && h->index >= 0 && (unsigned)h->index < resource_count);
    resource *r = h->resource;
    CHECK(r == &resources[h->index] && r->owned && !r->releases && r->bytes);
    ++r->releases;
    if (r->invalid)
        ++invalid_releases;
    free(r->bytes);
    r->bytes = NULL;
}

static void release_if_owned(handle *h)
{
    if (h->index >= 0 && (unsigned)h->index < resource_count && resources[h->index].owned)
        release_handle(h);
}

static void *find_animation(void *data, const char *name)
{
    resource *r = data;
    if (!r->bytes)
        return equal(r->path, name) ? r : NULL;
    size_t n = strlen(name);
    for (size_t i = 0; i + n < r->size; ++i)
        if (r->bytes[i] == n + 1 && !memcmp(r->bytes + i + 1, name, n))
            return r;
    return NULL;
}

static resource *resolve(const handles *v, const char *name)
{
    for (handle *h = v->begin; h != v->end; ++h) {
        resource *r = find_animation(skeleton(h), name);
        if (r)
            return r;
    }
    return NULL;
}

static void ensure_shared(void *object, const char *name)
{
    handles *v = (handles *)AT(object, DD_ABI_CLASS_SHARED);
    CHECK(*name && v->end < v->cap && !resolve(v, name));
    prepare(v->end++, name);
}

static void *create_vector(const handles *v, uint8_t flip)
{
    CHECK(!flip && handle_count(v) && sprite_count < ARRAYSIZE(sprites));
    sprite *s = &sprites[sprite_count++];
    memset(s, 0, sizeof(*s));
    PTR(s, DD_ABI_SPRITE_PARTS) = v->begin;
    s->source = v;
    return s;
}

static void *create_single(handle *h, uint8_t flip)
{
    CHECK(!flip && skeleton(h) && sprite_count < ARRAYSIZE(sprites));
    sprite *s = &sprites[sprite_count++];
    memset(s, 0, sizeof(*s));
    s->single_handle = *h;
    PTR(s, DD_ABI_SPRITE_PARTS) = &s->single_handle;
    s->is_preview = true;
    ++preview_creates;
    return s;
}

static uint8_t native_set_animation(void *p, const char *name, uint8_t loop, uint8_t restart)
{
    sprite *s = p;
    CHECK(s && !s->retired && name && loop == 1 && !restart);
    snprintf(s->anim_name, sizeof(s->anim_name), "%s", name);
    return 1;
}

static void retire(void *q, void **p)
{
    sprite *s = *p;
    CHECK(q == &queue && s && !s->retired);
    s->retired = true;
}

static void native_set_override_dir(void *p, const char *path)
{
    sprite *s = p;
    CHECK(s && !s->retired);
    s->has_textures = path != NULL;
    if (path)
        snprintf(s->textures, sizeof(s->textures), "%s", path);
    else
        s->textures[0] = '\0';
}

static void *get_class(void *a)
{
    return ((actor *)a)->object;
}

static void refresh_anim(void *a)
{
    ClassSkinTable *c = registered_class(get_class(a));
    pack_cache *s = lookup(c, FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t));
    CHECK(c && PTR(a, DD_ABI_ACTOR_ANIM) && PTR(a, DD_ABI_ACTOR_FX));
    CHECK(owner(PTR(a, DD_ABI_ACTOR_ANIM)) == (s && s->pack->anim_count ? s : NULL));
    CHECK(owner(PTR(a, DD_ABI_ACTOR_FX)) == (s && s->pack->fx_count ? s : NULL));
    ++refresh_calls;
}

static void native_add(void *manager, uint8_t unused, const char *root, void *tree)
{
    CHECK(manager == &queue && unused == 1 && root && !tree);
}

static void native_mount(void *app)
{
    for (size_t i = 0; i < ARRAYSIZE(ROSTER); ++i) {
        char path[128];
        snprintf(path, sizeof(path), "mods/%s/", ROSTER[i].pack);
        storage_add_alt_dir(app, 1, path, NULL);
    }
    const char *names[] = {"Test-Crusader-Second", "Test-Dead-Valid",
                           "Test-Dead-Broken", "Test-Idle-Broken", "Test-Recolour",
                           "Test-FX", "Test-Art", "Test-ArtFX", "Test-BrokenFX"};
    for (size_t i = 0; i < ARRAYSIZE(names); ++i) {
        char path[128];
        snprintf(path, sizeof(path), "mods/%s/", names[i]);
        storage_add_alt_dir(app, 1, path, NULL);
    }
}

static void native_load(void *object, uint8_t palettes)
{
    CHECK(palettes && equal(TEXT_AT(object, DD_ABI_CLASS_ROOT), "heroes"));
    // Only the base directories prepared by setup_class are visible.
}

static void push_palette(directories *v, const directory *slot)
{
    CHECK(v->end < v->cap && !strncmp(slot->path, "mods/", 5));
    *v->end++ = *slot;
}

static void native_palette(void *a, int32_t index)
{
    class_fixture *c = get_class(a);
    ClassSkinTable *reg = registered_class(c);
    CHECK(index == -1 || (index >= 0 && (size_t)index < palette_count(
        (directories *)AT(c, DD_ABI_CLASS_PALETTES)) && !lookup(reg, index)));
    FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t) = index;
    sprite *anim = PTR(a, DD_ABI_ACTOR_ANIM);
    if (anim) {
        char dir[STOCK_DIR_CAP];
        if (index >= 0) {
            snprintf(dir, sizeof(dir), "%sanim/", c->palettes[index].path);
            set_override_dir(anim, dir);
        } else {
            set_override_dir(anim, NULL);
        }
    }
}

static void native_init(void *a)
{
    void *object = get_class(a);
    PTR(a, DD_ABI_ACTOR_ANIM) = create_vector((handles *)AT(object, DD_ABI_CLASS_ANIM), 0);
    set_palette(a, FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t));
    PTR(a, DD_ABI_ACTOR_FX) = create_vector((handles *)AT(object, DD_ABI_CLASS_FX), 0);
}

static void native_update_preview(void *p, void *hero)
{
    CHECK(p == &panel);
    class_fixture *c = get_class(hero);
    int32_t idx = FIELD(hero, DD_ABI_ACTOR_PALETTE, int32_t);
    void *node = ui_node(FIELD(c, DD_ABI_CLASS_HASH, uint32_t));
    CHECK(node);
    sprite *idle = PTR(node, DD_ABI_UI_NODE_IDLE);
    char dir[STOCK_DIR_CAP];
    if (idx >= 0) {
        snprintf(dir, sizeof(dir), "%sanim/", c->palettes[idx].path);
        set_override_dir(idle, dir);
    } else {
        set_override_dir(idle, NULL);
    }
    ++stock_preview_calls;
}

static void *build_ui_tree(int lo, int hi)
{
    if (lo > hi)
        return &ui_nil;
    int mid = lo + (hi - lo) / 2;
    ui_node_fixture *n = &ui_nodes[mid];
    PTR(n, DD_ABI_UI_NODE_LEFT) = build_ui_tree(lo, mid - 1);
    PTR(n, DD_ABI_UI_NODE_RIGHT) = build_ui_tree(mid + 1, hi);
    FIELD(n, DD_ABI_UI_NODE_IS_NIL, uint8_t) = 0;
    FIELD(n, DD_ABI_UI_NODE_KEY, uint32_t) = 0x1000u + (uint32_t)mid;
    PTR(n, DD_ABI_UI_NODE_IDLE) = &stock_idles[mid];
    return n;
}

static int find_pack_slot(class_fixture *c, const char *pack_name)
{
    ClassSkinTable *reg = registered_class(c);
    directories *dirs = (directories *)AT(c, DD_ABI_CLASS_PALETTES);
    CHECK(reg);
    for (size_t i = 0; i < palette_count(dirs); ++i) {
        pack_cache *s = lookup(reg, (int32_t)i);
        if (s && equal(s->pack->pack_name, pack_name))
            return (int)i;
    }
    CHECK(false);
    return -1;
}

static void setup_class(class_fixture *c, const char *id, const char *base_id,
                        const char *mount, const char *stock_fx, uint32_t hash,
                        size_t orig, size_t added)
{
    memset(c, 0, sizeof(*c));
    strcpy((char *)c + DD_ABI_CLASS_ID, id);
    if (base_id)
        strcpy((char *)c + DD_ABI_CLASS_BASE_ID, base_id);
    strcpy((char *)c + DD_ABI_CLASS_ROOT, "heroes");
    FIELD(c, DD_ABI_CLASS_HASH, uint32_t) = hash;
    snprintf(c->path.path, sizeof(directory), "%sheroes/%s/anim/%s.sprite.idle.skel",
             mount, id, id);
    FIELD(c, DD_ABI_CLASS_ANIM_PATHS, directories) = (directories){&c->path, &c->path + 1, &c->path + 1};
    for (size_t i = 0; i < orig; ++i)
        snprintf(c->palettes[i].path, sizeof(directory), "%sheroes/%s/%s_%c/",
                 mount, id, id, (char)('A' + i));
    directories *dirs = (directories *)AT(c, DD_ABI_CLASS_PALETTES);
    *dirs = (directories){c->palettes, c->palettes + orig, c->palettes + ARRAYSIZE(c->palettes)};
    prepare(&c->anim, "idle");
    prepare(&c->fx, stock_fx);
    FIELD(c, DD_ABI_CLASS_ANIM, handles) = (handles){&c->anim, &c->anim + 1, &c->anim + 1};
    FIELD(c, DD_ABI_CLASS_FX, handles) = (handles){&c->fx, &c->fx + 1, &c->fx + 1};
    FIELD(c, DD_ABI_CLASS_SHARED, handles) =
        (handles){c->shared, c->shared, c->shared + ARRAYSIZE(c->shared)};
    load_resources(c, 1);
    size_t kept = orig >= VANILLA ? orig - 3 : orig;
    ClassSkinTable *reg = registered_class(c);
    CHECK(reg && reg->base_count == kept && reg->slot_count == kept + added &&
          palette_count(dirs) == kept + added);
    size_t mapped = 0;
    for (size_t i = 0; i < palette_count(dirs); ++i) {
        pack_cache *s = lookup(reg, (int32_t)i);
        if (i < kept) {
            CHECK(!s);
            char want[DD_ABI_DIRECTORY_CAP];
            snprintf(want, sizeof(want), "%sheroes/%s/%s_%c/",
                     mount, id, id, i == 0 ? 'A' : (char)('D' + i));
            CHECK(equal(dirs->begin[i].path, want));
            continue;
        }
        CHECK(s);
        ++mapped;
        CHECK(equal(dirs->begin[i].path, s->pack->slots[0].palette_dir));
    }
    CHECK(mapped == added);
    CHECK(reg->fallback_palette == (kept ? 0 : -1));
}

static pack_cache *equip(actor *a, class_fixture *c, int index, const char *pack_name)
{
    memset(a, 0, sizeof(*a));
    PTR(a, 0) = vtbl;
    a->object = c;
    PTR(a, DD_ABI_ACTOR_SKILL) = skill;
    set_palette(a, index);
    init_spine_sprites(a);
    CHECK(FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t) == index);
    sprite *anim = PTR(a, DD_ABI_ACTOR_ANIM), *fx = PTR(a, DD_ABI_ACTOR_FX);
    pack_cache *s = lookup(registered_class(c), index);
    CHECK(anim && fx && !anim->retired && !fx->retired);
    CHECK(owner(anim) == (s && s->pack->anim_count ? s : NULL));
    CHECK(owner(fx) == (s && s->pack->fx_count ? s : NULL));
    CHECK(anim->source == (owner(anim) ? &s->anim_handles : (handles *)AT(c, DD_ABI_CLASS_ANIM)));
    CHECK(fx->source == (owner(fx) ? &s->merged_fx_handles : (handles *)AT(c, DD_ABI_CLASS_FX)));
    if (!pack_name) {
        CHECK(!s && anim->source == (handles *)AT(c, DD_ABI_CLASS_ANIM));
        CHECK(fx->source == (handles *)AT(c, DD_ABI_CLASS_FX));
        return NULL;
    }
    CHECK(s && s->loaded && equal(s->pack->pack_name, pack_name));
    CHECK(anim->has_textures && equal(anim->textures, s->pack->slots[0].anim_tex_dir));
    CHECK(handle_count(&s->anim_handles) == s->pack->anim_count);
    CHECK(s->pack->fx_count || !s->merged_fx_handles.begin);
    CHECK(handle_count(fx->source) == s->pack->fx_count + 1);
    CHECK(same_handle(fx->source->end - 1, &c->fx));
    return s;
}

// --- Area 1: All 18 real workspace ZIMIK-SKIN-* packs simultaneously ---
static void check_all_18_zimik(void)
{
    FIELD(&ui_nil, DD_ABI_UI_NODE_IS_NIL, uint8_t) = 1;
    PTR(&ui_head, DD_ABI_UI_NODE_PARENT) = build_ui_tree(0, (int)ARRAYSIZE(ROSTER) - 1);

    for (size_t i = 0; i < ARRAYSIZE(ROSTER); ++i) {
        const class_spec *spec = &ROSTER[i];
        // Exercise DD_ABI_CLASS_BASE_ID on Flagellant (uppercase vs lowercase matching).
        const char *base_id = i == IDX_FLAGELLANT ? "flagellant" : NULL;
        setup_class(&roster[i], spec->id, base_id, spec->mount, spec->stock_fx,
                    0x1000u + (uint32_t)i, spec->orig_palettes, spec->added_slots);
        int idx = find_pack_slot(&roster[i], spec->pack);
        pack_cache *s = equip(&roster_heroes[i], &roster[i], idx, spec->pack);
        CHECK(s->pack->slot_count == 1 && !s->pack->dead_skel);
        CHECK(s->pack->has_art == spec->expect_art);
        CHECK((s->pack->fx_count > 0) == spec->expect_fx);
        for (size_t f = 0; f < s->pack->fx_count; ++f) {
            resource *r = s->merged_fx_handles.begin[f].resource;
            CHECK(r && r->owned && strstr(r->path, "/fx/"));
        }
        char expected_slot[DD_ABI_DIRECTORY_CAP];
        snprintf(expected_slot, sizeof(expected_slot), "mods/%s/heroes/%s/ZIMIK_%s_A/",
                 spec->pack, spec->id, spec->id);
        CHECK(equal(s->pack->slots[0].palette_dir, expected_slot));
        strcat(expected_slot, "anim/");
        CHECK(equal(s->pack->slots[0].anim_tex_dir, expected_slot));

        // Verify custom idle preview creation, caching, and vanilla restoration.
        void *node = ui_node(0x1000u + (uint32_t)i);
        CHECK(node && PTR(node, DD_ABI_UI_NODE_IDLE) == &stock_idles[i]);
        unsigned before_creates = preview_creates;
        update_preview(&panel, &roster_heroes[i]);
        sprite *preview = PTR(node, DD_ABI_UI_NODE_IDLE);
        CHECK(preview == s->preview && preview != &stock_idles[i]);
        CHECK(preview_creates == before_creates + 1 && preview->is_preview);
        CHECK(equal(preview->anim_name, "idle") && equal(preview->textures, expected_slot));

        int stock = 0;
        equip(&roster_vanilla[i], &roster[i], stock, NULL);
        unsigned before_stock = stock_preview_calls;
        update_preview(&panel, &roster_vanilla[i]);
        CHECK(PTR(node, DD_ABI_UI_NODE_IDLE) == &stock_idles[i]);
        CHECK(stock_preview_calls == before_stock + 1);
        char stock_tex[STOCK_DIR_CAP];
        snprintf(stock_tex, sizeof(stock_tex), "%sanim/", roster[i].palettes[stock].path);
        CHECK(equal(stock_idles[i].textures, stock_tex));

        // Re-selecting custom hero reuses cached s->preview without recreating it.
        update_preview(&panel, &roster_heroes[i]);
        CHECK(PTR(node, DD_ABI_UI_NODE_IDLE) == preview && preview_creates == before_creates + 1);
    }
    puts("All 18 ZIMIK packs simultaneous load and preview PASS");
}

// --- Area 2: Same-class 3-skeleton coexistence (Vanilla + ZIMIK + 2nd pack) ---
static const char *animation_name;
static resource *animation_asset;
static unsigned caster_calls, target_calls, stock_targets, timelines;
static const char *caster_name, *target_names[3], *target_bones[3];
static const handles *target_locals[3];
static sprite *caster_sprite;

static void set_skill(const char *id, const char *anim, const char *fx,
                      const char *targ, const char *chest, const char *head)
{
    memset(skill, 0, sizeof(skill));
    strcpy((char *)skill + DD_ABI_SKILL_ID, id);
    strcpy((char *)skill + DD_ABI_SKILL_ANIM, anim);
    strcpy((char *)skill + DD_ABI_SKILL_FX, fx);
    strcpy((char *)skill + DD_ABI_SKILL_TARGET, targ);
    strcpy((char *)skill + DD_ABI_SKILL_TARGET_CHEST, chest);
    strcpy((char *)skill + DD_ABI_SKILL_TARGET_HEAD, head);
}

static void native_animation(void *a, const char *name, const void *source, uint8_t loop, uint8_t random)
{
    CHECK(a == source && loop == 1 && !random && !animation_name);
    animation_name = name;
    sprite *anim = PTR(a, DD_ABI_ACTOR_ANIM);
    CHECK(anim && !anim->retired);
    animation_asset = resolve(anim->source, name);
}

static uint32_t native_caster(void *mgr, void *tl, uint32_t flags, void *p, const char *name,
                              void *mode, void *a, const char *bone, uint8_t destroy)
{
    CHECK(mgr == manager && tl == &timeline && flags == FX_FLAGS && !mode);
    CHECK(p == PTR(a, DD_ABI_ACTOR_FX) && equal(bone, "fxskill") && !destroy);
    ++caster_calls;
    caster_sprite = p;
    caster_name = name;
    return FX_ID;
}

static void *new_timeline(void)
{
    ++timelines;
    return &timeline;
}

static void native_target(void *context, void *a, void *target, const void *p, uint8_t hit)
{
    CHECK(context == &queue && a && target == &victim && p == skill && hit);
    ++stock_targets;
}

static uint32_t native_skill_fx(void *mgr, void *tl, uint32_t flags, const handles *local,
                                handles *shared, const char *name, void *mode, void *target,
                                const char *bone)
{
    CHECK(mgr == manager && tl == &timeline && !flags && !mode && target == &victim);
    CHECK(shared == (handles *)AT(&roster[IDX_CRUSADER], DD_ABI_CLASS_SHARED));
    CHECK(target_calls < ARRAYSIZE(target_names));
    target_locals[target_calls] = local;
    target_names[target_calls] = name;
    target_bones[target_calls] = bone;
    ++target_calls;
    return TARGET_ID;
}

static void check_anim(actor *a, const char *in, const char *expected, const char *skel_sub)
{
    animation_name = NULL;
    animation_asset = NULL;
    play_animation(a, in, a, 1, 0);
    CHECK(equal(animation_name, expected));
    if (skel_sub)
        CHECK(animation_asset && strstr(animation_asset->path, skel_sub));
}

static void check_caster_fx(actor *a, const char *in, const char *expected)
{
    unsigned before = caster_calls;
    uint32_t res = play_fx_on_sprite(manager, &timeline, FX_FLAGS, PTR(a, DD_ABI_ACTOR_FX),
                                     in, NULL, a, "fxskill", 0);
    if (!expected) {
        CHECK(res == UINT32_MAX && caster_calls == before);
        return;
    }
    CHECK(res == FX_ID && caster_calls == before + 1 && equal(caster_name, expected));
    CHECK(caster_sprite == PTR(a, DD_ABI_ACTOR_FX) && !caster_sprite->retired);
}

static void check_crusader_coexistence(void)
{
    class_fixture *c = &roster[IDX_CRUSADER];
    int zimik_idx = find_pack_slot(c, ZIMIK "Crusader");
    int second_idx = find_pack_slot(c, "Test-Crusader-Second");
    CHECK(zimik_idx != second_idx);

    static actor h0, h1, h2;
    equip(&h0, c, 0, NULL);
    pack_cache *s1 = equip(&h1, c, zimik_idx, ZIMIK "Crusader");
    pack_cache *s2 = equip(&h2, c, second_idx, "Test-Crusader-Second");
    CHECK(s1 != s2);

    sprite *a0 = PTR(&h0, DD_ABI_ACTOR_ANIM), *f0 = PTR(&h0, DD_ABI_ACTOR_FX);
    sprite *a1 = PTR(&h1, DD_ABI_ACTOR_ANIM), *f1 = PTR(&h1, DD_ABI_ACTOR_FX);
    sprite *a2 = PTR(&h2, DD_ABI_ACTOR_ANIM), *f2 = PTR(&h2, DD_ABI_ACTOR_FX);
    CHECK(a0 != a1 && a1 != a2 && a0 != a2);
    CHECK(f0 != f1 && f1 != f2 && f0 != f2);
    CHECK(equal(a0->textures, "heroes/crusader/crusader_A/anim/"));
    CHECK(equal(a1->textures, s1->pack->slots[0].anim_tex_dir));
    CHECK(equal(a2->textures, s2->pack->slots[0].anim_tex_dir));
    CHECK(!equal(a1->textures, a2->textures));

    // Skill 1: smite — all three Crusaders route differently.
    set_skill("smite", "attack_sword", "smite", "", "blood_splatter", "");
    check_anim(&h0, "attack_sword", "attack_sword", NULL);
    check_caster_fx(&h0, "smite", "smite");
    stock_targets = 0;
    target_calls = 0;
    play_target_fx(&queue, &h0, &victim, skill, 1);
    CHECK(stock_targets == 1 && target_calls == 0);

    check_anim(&h1, "attack_sword", "attack_sword", "ZIMIK-SKIN-Crusader/heroes/crusader/anim/crusader.sprite.attack_sword.skel");
    check_caster_fx(&h1, "smite", NULL);
    stock_targets = 0;
    target_calls = 0;
    play_target_fx(&queue, &h1, &victim, skill, 1);
    CHECK(stock_targets == 0 && target_calls == 1);
    CHECK(target_locals[0] == &s1->merged_fx_handles && equal(target_names[0], "blood_splatter") &&
          equal(target_bones[0], "fxchest"));

    check_anim(&h2, "attack_sword", "attack_charge", "Test-Crusader-Second/heroes/crusader/anim/crusader.sprite.attack_charge.skel");
    check_caster_fx(&h2, "smite", "SK2FX");
    stock_targets = 0;
    target_calls = 0;
    play_target_fx(&queue, &h2, &victim, skill, 1);
    CHECK(stock_targets == 0 && target_calls == 2);
    CHECK(target_locals[0] == &s2->merged_fx_handles && equal(target_names[0], "inspiring_cry") &&
          equal(target_bones[0], "fxskill"));
    CHECK(target_locals[1] == &s2->merged_fx_handles && equal(target_names[1], "stunning_blow_target") &&
          equal(target_bones[1], "fxhead"));

    // Skill 2: bulwark_of_faith — three distinct animations and FX behaviors.
    set_skill("bulwark_of_faith", "defend", "bulwark_of_faith", "", "", "");
    check_anim(&h0, "defend", "defend", NULL);
    check_caster_fx(&h0, "bulwark_of_faith", "bulwark_of_faith");

    check_anim(&h1, "defend", "attack_heal", "ZIMIK-SKIN-Crusader/heroes/crusader/anim/crusader.sprite.attack_heal.skel");
    check_caster_fx(&h1, "bulwark_of_faith", NULL);
    target_calls = 0;
    play_target_fx(&queue, &h1, &victim, skill, 1);
    CHECK(target_calls == 0);

    check_anim(&h2, "defend", "attack_banner", "Test-Crusader-Second/heroes/crusader/anim/crusader.sprite.attack_banner.skel");
    check_caster_fx(&h2, "bulwark_of_faith", "inspiring_cry");
    target_calls = 0;
    play_target_fx(&queue, &h2, &victim, skill, 1);
    CHECK(target_calls == 1 && target_locals[0] == &s2->merged_fx_handles &&
          equal(target_names[0], "SK2FX") && equal(target_bones[0], "fxchest"));

    // Synchronized panel previews for all three heroes.
    void *node = ui_node(0x1000u + IDX_CRUSADER);
    update_preview(&panel, &h0);
    CHECK(PTR(node, DD_ABI_UI_NODE_IDLE) == &stock_idles[IDX_CRUSADER]);
    update_preview(&panel, &h1);
    CHECK(PTR(node, DD_ABI_UI_NODE_IDLE) == s1->preview &&
          equal(((sprite *)s1->preview)->textures, s1->pack->slots[0].anim_tex_dir));
    update_preview(&panel, &h2);
    CHECK(PTR(node, DD_ABI_UI_NODE_IDLE) == s2->preview &&
          equal(((sprite *)s2->preview)->textures, s2->pack->slots[0].anim_tex_dir));
    CHECK(s1->preview != s2->preview && s2->preview != &stock_idles[IDX_CRUSADER]);

    // Live swap h0: vanilla -> ZIMIK -> Second -> vanilla, verifying h1 & h2 untouched.
    const int sequence[] = {zimik_idx, second_idx, 0};
    pack_cache *const expected_owners[] = {s1, s2, NULL};
    const char *const expected_tex[] = {
        s1->pack->slots[0].anim_tex_dir,
        s2->pack->slots[0].anim_tex_dir,
        "heroes/crusader/crusader_A/anim/",
    };
    void *const expected_idle[] = {s1->preview, s2->preview, &stock_idles[IDX_CRUSADER]};
    for (size_t step = 0; step < ARRAYSIZE(sequence); ++step) {
        sprite *prev_a = PTR(&h0, DD_ABI_ACTOR_ANIM);
        sprite *prev_f = PTR(&h0, DD_ABI_ACTOR_FX);
        unsigned before_refresh = refresh_calls;
        set_palette(&h0, sequence[step]);
        CHECK(refresh_calls == before_refresh + 1);
        CHECK(prev_a->retired && prev_f->retired);
        sprite *cur_a = PTR(&h0, DD_ABI_ACTOR_ANIM);
        sprite *cur_f = PTR(&h0, DD_ABI_ACTOR_FX);
        CHECK(cur_a != prev_a && cur_f != prev_f && !cur_a->retired && !cur_f->retired);
        CHECK(owner(cur_a) == expected_owners[step] && owner(cur_f) == expected_owners[step]);
        CHECK(equal(cur_a->textures, expected_tex[step]));
        update_preview(&panel, &h0);
        CHECK(PTR(node, DD_ABI_UI_NODE_IDLE) == expected_idle[step]);
        // Siblings h1 and h2 remain untouched.
        CHECK(PTR(&h1, DD_ABI_ACTOR_ANIM) == a1 && PTR(&h1, DD_ABI_ACTOR_FX) == f1 &&
              !a1->retired && !f1->retired && owner(a1) == s1 && equal(a1->textures, s1->pack->slots[0].anim_tex_dir));
        CHECK(PTR(&h2, DD_ABI_ACTOR_ANIM) == a2 && PTR(&h2, DD_ABI_ACTOR_FX) == f2 &&
              !a2->retired && !f2->retired && owner(a2) == s2 && equal(a2->textures, s2->pack->slots[0].anim_tex_dir));
    }
    puts("Crusader 3-skeleton coexistence and live swaps PASS");
}

// --- Area 3: RaidResults::SetupDeadHero end-to-end ---
typedef struct {
    const char *class_id;
    uint32_t guid;
    bool nest_stock;
    bool nest_nonscoped;
    sprite *dead_sprite;
    handle loaded;
} dead_request;

static void native_setup_dead_hero(void *hero_data, uint32_t roster_guid, uint8_t palette_char)
{
    dead_request *req = hero_data;
    CHECK(req && roster_guid == req->guid);
    char skel_path[DD_ABI_RESOURCE_CAP];
    snprintf(skel_path, sizeof(skel_path), "heroes/%s/anim/%s.sprite.dead.skel",
             req->class_id, req->class_id);
    uint64_t empty_fn[DD_ABI_FUNCTION_SIZE / sizeof(uint64_t)] = {0};
    handle h = {0, -1, NULL};
    get_spine_data(&h, skel_path, 1, empty_fn);
    CHECK(skeleton(&h) != NULL);
    sprite *sp = create_single(&h, 0);

    if (req->nest_stock) {
        dead_request inner = {.class_id = "vestal", .guid = 0x5151u};
        setup_dead_hero(&inner, 0x5151u, 'A');
        CHECK(inner.dead_sprite && equal(inner.dead_sprite->textures, "heroes/vestal/vestal_A/anim/"));
        resource *ir = inner.loaded.resource;
        CHECK(equal(ir->path, "heroes/vestal/anim/vestal.sprite.dead.skel"));
    }
    if (req->nest_nonscoped) {
        dead_request inner = {.class_id = "vestal", .guid = 0x5152u};
        setup_dead_hero(&inner, 0x5152u, 0);
        CHECK(inner.dead_sprite && !inner.dead_sprite->has_textures);
        resource *ir = inner.loaded.resource;
        CHECK(equal(ir->path, "heroes/vestal/anim/vestal.sprite.dead.skel"));
    }

    char dir[STOCK_DIR_CAP];
    if (palette_char >= 'A') {
        snprintf(dir, sizeof(dir), "heroes/%s/%s_%c/anim/", req->class_id, req->class_id, palette_char);
        set_override_dir(sp, dir);
    } else {
        set_override_dir(sp, NULL);
    }
    req->dead_sprite = sp;
    req->loaded = h;
}

static void check_setup_dead_hero(void)
{
    // 1. Real ZIMIK pack WITHOUT dead.skel: base classes (arbalest 'B', crusader)
    //    and DLC/uppercase class ID (FLAGELLANT 'B').
    {
        reset_spine_log();
        dead_request req = {.class_id = "arbalest", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, 'B');
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(spine_log[0].path, "heroes/arbalest/anim/arbalest.sprite.dead.skel"));
        CHECK(equal(req.dead_sprite->textures, "heroes/arbalest/arbalest_A/anim/"));
        release_if_owned(&req.loaded);
    }
    {
        int crusader_zimik = find_pack_slot(&roster[IDX_CRUSADER], ZIMIK "Crusader");
        reset_spine_log();
        dead_request req = {.class_id = "crusader", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, (uint8_t)('A' + crusader_zimik));
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(spine_log[0].path, "heroes/crusader/anim/crusader.sprite.dead.skel"));
        CHECK(equal(req.dead_sprite->textures, "heroes/crusader/crusader_A/anim/"));
        release_if_owned(&req.loaded);
    }
    {
        reset_spine_log();
        dead_request req = {.class_id = "FLAGELLANT", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, 'B');
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(spine_log[0].path, "heroes/FLAGELLANT/anim/FLAGELLANT.sprite.dead.skel"));
        CHECK(equal(req.dead_sprite->textures, DLC_FLAG "heroes/flagellant/flagellant_A/anim/"));
        release_if_owned(&req.loaded);
    }

    // 2. Synthetic pack WITH valid dead.skel (Test-Dead-Valid on vestal).
    int valid_dead_idx = find_pack_slot(&roster[IDX_VESTAL], "Test-Dead-Valid");
    pack_cache *valid_dead = lookup(registered_class(&roster[IDX_VESTAL]), valid_dead_idx);
    CHECK(valid_dead && valid_dead->pack->dead_skel);
    {
        reset_spine_log();
        dead_request req = {.class_id = "vestal", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, (uint8_t)('A' + valid_dead_idx));
        CHECK(spine_log_count == 1 && spine_log[0].textures == 0 && !spine_log[0].invalid);
        CHECK(equal(spine_log[0].path, valid_dead->pack->dead_skel));
        CHECK(equal(req.dead_sprite->textures, valid_dead->pack->slots[0].anim_tex_dir));
        release_if_owned(&req.loaded);
    }

    // 3. Synthetic pack WITH broken dead.skel (Test-Dead-Broken on highwayman).
    int broken_dead_idx = find_pack_slot(&roster[IDX_HIGHWAYMAN], "Test-Dead-Broken");
    pack_cache *broken_dead = lookup(registered_class(&roster[IDX_HIGHWAYMAN]), broken_dead_idx);
    CHECK(broken_dead_idx == KEPT_VANILLA + 1 && broken_dead && broken_dead->pack->dead_skel && !broken_dead->failed);
    {
        reset_spine_log();
        unsigned before_invalid = invalid_releases;
        dead_request req = {.class_id = "highwayman", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, (uint8_t)('A' + broken_dead_idx));
        CHECK(spine_log_count == 2);
        CHECK(equal(spine_log[0].path, broken_dead->pack->dead_skel) &&
              spine_log[0].textures == 0 && spine_log[0].invalid);
        CHECK(invalid_releases == before_invalid + 1);
        CHECK(equal(spine_log[1].path, "heroes/highwayman/anim/highwayman.sprite.dead.skel") &&
              spine_log[1].textures == 1 && !spine_log[1].invalid);
        CHECK(equal(req.dead_sprite->textures, "heroes/highwayman/highwayman_A/anim/"));
        release_if_owned(&req.loaded);
    }
    // After load_assets marks Test-Dead-Broken failed, SetupDeadHero skips dead.skel directly.
    {
        static actor hwm_broken;
        memset(&hwm_broken, 0, sizeof(hwm_broken));
        PTR(&hwm_broken, 0) = vtbl;
        hwm_broken.object = &roster[IDX_HIGHWAYMAN];
        FIELD(&hwm_broken, DD_ABI_ACTOR_PALETTE, int32_t) = broken_dead_idx;
        init_spine_sprites(&hwm_broken);
        CHECK(broken_dead->failed && FIELD(&hwm_broken, DD_ABI_ACTOR_PALETTE, int32_t) == 0);
        reset_spine_log();
        dead_request req = {.class_id = "highwayman", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, (uint8_t)('A' + broken_dead_idx));
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(spine_log[0].path, "heroes/highwayman/anim/highwayman.sprite.dead.skel"));
        CHECK(equal(req.dead_sprite->textures, "heroes/highwayman/highwayman_A/anim/"));
    }

    // 4. Retained vanilla palette ('A') and class with 5 stock palettes ('A', 'E' kept at 0/1; ZIMIK at 2).
    {
        reset_spine_log();
        dead_request req = {.class_id = "vestal", .guid = 0x5150u};
        setup_dead_hero(&req, 0x5150u, 'A');
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(spine_log[0].path, "heroes/vestal/anim/vestal.sprite.dead.skel"));
        CHECK(equal(req.dead_sprite->textures, "heroes/vestal/vestal_A/anim/"));
    }
    {
        // plague_doctor keeps A (index 0 -> 'A') and E (index 1 -> 'B'), with ZIMIK at index 2 ('C').
        reset_spine_log();
        dead_request stock_e = {.class_id = "plague_doctor", .guid = 0x5150u};
        setup_dead_hero(&stock_e, 0x5150u, 'B');
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(stock_e.dead_sprite->textures, "heroes/plague_doctor/plague_doctor_E/anim/"));

        reset_spine_log();
        dead_request custom_c = {.class_id = "plague_doctor", .guid = 0x5150u};
        setup_dead_hero(&custom_c, 0x5150u, 'C');
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(custom_c.dead_sprite->textures, "heroes/plague_doctor/plague_doctor_A/anim/"));

        reset_spine_log();
        dead_request oob_d = {.class_id = "plague_doctor", .guid = 0x5150u};
        setup_dead_hero(&oob_d, 0x5150u, 'D');
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(oob_d.dead_sprite->textures, "heroes/plague_doctor/plague_doctor_A/anim/"));
    }

    // 5. Nested stock SetupDeadHero (both 'A' and non-scoped 0) inside active custom SetupDeadHero.
    {
        reset_spine_log();
        dead_request outer = {
            .class_id = "vestal", .guid = 0x5150u,
            .nest_stock = true, .nest_nonscoped = true
        };
        setup_dead_hero(&outer, 0x5150u, (uint8_t)('A' + valid_dead_idx));
        CHECK(spine_log_count == 3);
        CHECK(equal(spine_log[0].path, valid_dead->pack->dead_skel) && spine_log[0].textures == 0);
        CHECK(equal(spine_log[1].path, "heroes/vestal/anim/vestal.sprite.dead.skel") && spine_log[1].textures == 1);
        CHECK(equal(spine_log[2].path, "heroes/vestal/anim/vestal.sprite.dead.skel") && spine_log[2].textures == 1);
        CHECK(equal(outer.dead_sprite->textures, valid_dead->pack->slots[0].anim_tex_dir));
        release_if_owned(&outer.loaded);
    }
    CHECK(!TlsGetValue(sprite_setup));
    puts("RaidResults::SetupDeadHero end-to-end PASS");
}

// --- Area 4: PrisonerCurio::SetupHero end-to-end ---
static int32_t last_prisoner_seen_palette;
static sprite *last_prisoner_sprite;
static handle last_prisoner_handle;

static void native_setup_prisoner(void *prop, void *hero)
{
    CHECK(prop == &prisoner_prop && hero != NULL);
    int32_t idx = FIELD(hero, DD_ABI_ACTOR_PALETTE, int32_t);
    last_prisoner_seen_palette = idx;
    class_fixture *c = get_class(hero);
    directories *dirs = (directories *)AT(c, DD_ABI_CLASS_PALETTES);
    // Native SetupHero indexes m_Palettes[idx] without bounds checking when idx >= 0.
    if (idx >= 0)
        CHECK((size_t)idx < palette_count(dirs));
    const char *id = TEXT_AT(c, DD_ABI_CLASS_ID);
    char skel_path[DD_ABI_RESOURCE_CAP];
    snprintf(skel_path, sizeof(skel_path), "heroes/%s/anim/%s.sprite.idle.skel", id, id);
    uint64_t empty_fn[DD_ABI_FUNCTION_SIZE / sizeof(uint64_t)] = {0};
    handle h = {0, -1, NULL};
    get_spine_data(&h, skel_path, 1, empty_fn);
    CHECK(skeleton(&h) != NULL);
    sprite *sp = create_single(&h, 0);
    char dir[STOCK_DIR_CAP];
    if (idx >= 0) {
        snprintf(dir, sizeof(dir), "%sanim/", dirs->begin[idx].path);
        set_override_dir(sp, dir);
    } else {
        set_override_dir(sp, NULL);
    }
    last_prisoner_sprite = sp;
    last_prisoner_handle = h;
}

static void check_setup_prisoner(void)
{
    // 1. Custom ZIMIK slot (index = 1) on both base (arbalest) and DLC (flagellant).
    {
        pack_cache *s = lookup(registered_class(&roster[IDX_ARBALEST]), KEPT_VANILLA);
        CHECK(s && equal(s->pack->pack_name, ZIMIK "Arbalest"));
        reset_spine_log();
        setup_prisoner(&prisoner_prop, &roster_heroes[IDX_ARBALEST]);
        CHECK(last_prisoner_seen_palette == KEPT_VANILLA);
        CHECK(FIELD(&roster_heroes[IDX_ARBALEST], DD_ABI_ACTOR_PALETTE, int32_t) == KEPT_VANILLA);
        CHECK(spine_log_count == 1 && spine_log[0].textures == 0 && !spine_log[0].invalid);
        CHECK(equal(spine_log[0].path, s->pack->idle_skel));
        CHECK(equal(last_prisoner_sprite->textures, s->pack->slots[0].anim_tex_dir));
        release_if_owned(&last_prisoner_handle);
    }
    {
        pack_cache *s = lookup(registered_class(&roster[IDX_FLAGELLANT]), KEPT_VANILLA);
        CHECK(s && equal(s->pack->pack_name, ZIMIK "Flagellant"));
        reset_spine_log();
        setup_prisoner(&prisoner_prop, &roster_heroes[IDX_FLAGELLANT]);
        CHECK(last_prisoner_seen_palette == KEPT_VANILLA);
        CHECK(spine_log_count == 1 && spine_log[0].textures == 0);
        CHECK(equal(spine_log[0].path, s->pack->idle_skel));
        CHECK(equal(last_prisoner_sprite->textures, s->pack->slots[0].anim_tex_dir));
        release_if_owned(&last_prisoner_handle);
    }

    // 2. Synthetic pack WITH broken idle.skel (Test-Idle-Broken on occultist):
    //    First before pack failure (get_spine_data releases invalid handle & falls back),
    //    then after load_assets marks s->failed (setup_prisoner swaps palette to 0 & restores).
    int broken_idle_idx = find_pack_slot(&roster[IDX_OCCULTIST], "Test-Idle-Broken");
    pack_cache *broken_idle = lookup(registered_class(&roster[IDX_OCCULTIST]), broken_idle_idx);
    CHECK(broken_idle_idx == KEPT_VANILLA + 1 && broken_idle && !broken_idle->failed);
    static actor occ_broken;
    memset(&occ_broken, 0, sizeof(occ_broken));
    PTR(&occ_broken, 0) = vtbl;
    occ_broken.object = &roster[IDX_OCCULTIST];
    FIELD(&occ_broken, DD_ABI_ACTOR_PALETTE, int32_t) = broken_idle_idx;
    {
        reset_spine_log();
        unsigned before_invalid = invalid_releases;
        setup_prisoner(&prisoner_prop, &occ_broken);
        CHECK(spine_log_count == 2);
        CHECK(equal(spine_log[0].path, broken_idle->pack->idle_skel) &&
              spine_log[0].textures == 0 && spine_log[0].invalid);
        CHECK(invalid_releases == before_invalid + 1);
        CHECK(equal(spine_log[1].path, "heroes/occultist/anim/occultist.sprite.idle.skel") &&
              spine_log[1].textures == 1 && !spine_log[1].invalid);
        CHECK(equal(last_prisoner_sprite->textures, "heroes/occultist/occultist_A/anim/"));
        CHECK(FIELD(&occ_broken, DD_ABI_ACTOR_PALETTE, int32_t) == broken_idle_idx);
        release_if_owned(&last_prisoner_handle);
    }
    // Now trigger load_assets failure via init_spine_sprites so broken_idle->failed == true.
    init_spine_sprites(&occ_broken);
    CHECK(broken_idle->failed);
    CHECK(FIELD(&occ_broken, DD_ABI_ACTOR_PALETTE, int32_t) == 0);
    FIELD(&occ_broken, DD_ABI_ACTOR_PALETTE, int32_t) = broken_idle_idx;
    {
        reset_spine_log();
        setup_prisoner(&prisoner_prop, &occ_broken);
        CHECK(last_prisoner_seen_palette == 0);
        CHECK(FIELD(&occ_broken, DD_ABI_ACTOR_PALETTE, int32_t) == broken_idle_idx);
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(spine_log[0].path, "heroes/occultist/anim/occultist.sprite.idle.skel"));
        CHECK(equal(last_prisoner_sprite->textures, "heroes/occultist/occultist_A/anim/"));
    }

    // 3. Out-of-bounds nonnegative index >= palette_count:
    //    3a. first slot is stock -> temporary swap to 0, restored afterward.
    {
        static actor oob_hero;
        memset(&oob_hero, 0, sizeof(oob_hero));
        PTR(&oob_hero, 0) = vtbl;
        oob_hero.object = &roster[IDX_ARBALEST];
        FIELD(&oob_hero, DD_ABI_ACTOR_PALETTE, int32_t) = 99;
        reset_spine_log();
        setup_prisoner(&prisoner_prop, &oob_hero);
        CHECK(last_prisoner_seen_palette == 0);
        CHECK(FIELD(&oob_hero, DD_ABI_ACTOR_PALETTE, int32_t) == 99);
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(equal(last_prisoner_sprite->textures, "heroes/arbalest/arbalest_A/anim/"));
    }
    //    3b. all slots are skins -> temporary swap to -1, restored afterward.
    {
        setup_class(&zero_stock_class, "arbalest", NULL, "", "sniper_shot", 0x2000u, 0, 1);
        static actor zero_oob;
        memset(&zero_oob, 0, sizeof(zero_oob));
        PTR(&zero_oob, 0) = vtbl;
        zero_oob.object = &zero_stock_class;
        FIELD(&zero_oob, DD_ABI_ACTOR_PALETTE, int32_t) = 77;
        reset_spine_log();
        setup_prisoner(&prisoner_prop, &zero_oob);
        CHECK(last_prisoner_seen_palette == -1);
        CHECK(FIELD(&zero_oob, DD_ABI_ACTOR_PALETTE, int32_t) == 77);
        CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
        CHECK(!last_prisoner_sprite->has_textures);
    }

    // 4. Retained vanilla palette (0) and negative palette (-1) untouched; old index 2 clamps to 0.
    static actor vanilla_p;
    memset(&vanilla_p, 0, sizeof(vanilla_p));
    PTR(&vanilla_p, 0) = vtbl;
    vanilla_p.object = &roster[IDX_FLAGELLANT];
    FIELD(&vanilla_p, DD_ABI_ACTOR_PALETTE, int32_t) = 0;
    reset_spine_log();
    setup_prisoner(&prisoner_prop, &vanilla_p);
    CHECK(last_prisoner_seen_palette == 0);
    CHECK(FIELD(&vanilla_p, DD_ABI_ACTOR_PALETTE, int32_t) == 0);
    CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
    CHECK(equal(spine_log[0].path, "heroes/flagellant/anim/flagellant.sprite.idle.skel"));
    CHECK(equal(last_prisoner_sprite->textures, DLC_FLAG "heroes/flagellant/flagellant_A/anim/"));
    FIELD(&vanilla_p, DD_ABI_ACTOR_PALETTE, int32_t) = 2;
    reset_spine_log();
    setup_prisoner(&prisoner_prop, &vanilla_p);
    CHECK(last_prisoner_seen_palette == 0 && FIELD(&vanilla_p, DD_ABI_ACTOR_PALETTE, int32_t) == 2);
    CHECK(equal(last_prisoner_sprite->textures, DLC_FLAG "heroes/flagellant/flagellant_A/anim/"));
    FIELD(&vanilla_p, DD_ABI_ACTOR_PALETTE, int32_t) = -1;
    reset_spine_log();
    setup_prisoner(&prisoner_prop, &vanilla_p);
    CHECK(last_prisoner_seen_palette == -1);
    CHECK(FIELD(&vanilla_p, DD_ABI_ACTOR_PALETTE, int32_t) == -1);
    CHECK(spine_log_count == 1 && spine_log[0].textures == 1 && !last_prisoner_sprite->has_textures);

    CHECK(!TlsGetValue(sprite_setup));
    puts("PrisonerCurio::SetupHero end-to-end PASS");
}

static void check_base_scenes(actor *a, int32_t prisoner_index, const char *dir)
{
    int32_t index = FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t);
    unsigned before = preview_creates;
    update_preview(&panel, a);
    sprite *idle = PTR(&ui_nodes[IDX_CRUSADER], DD_ABI_UI_NODE_IDLE);
    CHECK(idle == &stock_idles[IDX_CRUSADER] && preview_creates == before);
    CHECK(equal(idle->textures, dir) && FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t) == index);
    reset_spine_log();
    dead_request req = {.class_id = "crusader", .guid = 0x5150u};
    setup_dead_hero(&req, req.guid, (uint8_t)('A' + index));
    CHECK(spine_log_count == 1 && spine_log[0].textures == 1);
    CHECK(equal(spine_log[0].path, "heroes/crusader/anim/crusader.sprite.dead.skel"));
    CHECK(equal(req.dead_sprite->textures, dir));
    setup_prisoner(&prisoner_prop, a);
    CHECK(spine_log_count == 2 && spine_log[1].textures == 1);
    CHECK(equal(spine_log[1].path, "heroes/crusader/anim/crusader.sprite.idle.skel"));
    CHECK(last_prisoner_seen_palette == prisoner_index && equal(last_prisoner_sprite->textures, dir));
    CHECK(FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t) == index && !TlsGetValue(sprite_setup));
}

static void check_crusader_scenes(void)
{
    class_fixture *c = &roster[IDX_CRUSADER];
    ClassSkinTable *reg = registered_class(c);
    actor a;
    equip(&a, c, 0, NULL);
    check_base_scenes(&a, 0, "heroes/crusader/crusader_A/anim/");
    const char *names[] = {"Test-Recolour", "Test-FX", "Test-Art", "Test-ArtFX"};
    for (size_t i = 0; i < ARRAYSIZE(names); ++i) {
        int index = find_pack_slot(c, names[i]);
        unsigned before = sprite_count;
        reset_spine_log();
        pack_cache *s = equip(&a, c, index, names[i]);
        CHECK(!s->pack->anim_count && (s->pack->fx_count != 0) == (i % 2 != 0));
        CHECK(s->pack->has_art == (i >= 2) && spine_log_count == s->pack->fx_count);
        CHECK(sprite_count == before + 2 + (i % 2) && PTR(&a, DD_ABI_ACTOR_ANIM) == &sprites[before]);
        char path[STOCK_DIR_CAP];
        snprintf(path, sizeof(path), "mods/%s/heroes/crusader/crusader_A/%s/", names[i], i >= 2 ? "Anim" : "anim");
        update_preview(&panel, &roster_heroes[IDX_CRUSADER]);
        CHECK(PTR(&ui_nodes[IDX_CRUSADER], DD_ABI_UI_NODE_IDLE) != &stock_idles[IDX_CRUSADER]);
        check_base_scenes(&a, index, path);
        CHECK(!s->preview);
    }
    actor *modified = &roster_heroes[IDX_CRUSADER];
    pack_cache *s = owner(PTR(modified, DD_ABI_ACTOR_ANIM));
    update_preview(&panel, modified);
    CHECK(s && PTR(&ui_nodes[IDX_CRUSADER], DD_ABI_UI_NODE_IDLE) == s->preview);
    reset_spine_log();
    setup_prisoner(&prisoner_prop, modified);
    CHECK(spine_log_count == 1 && equal(spine_log[0].path, s->pack->idle_skel));
    CHECK(equal(last_prisoner_sprite->textures, s->pack->slots[0].anim_tex_dir));
    release_if_owned(&last_prisoner_handle);
    puts("Recolour, FX and Art share base idle and dead skeletons with slot textures PASS");

    int broken = find_pack_slot(c, "Test-BrokenFX");
    unsigned released = invalid_releases;
    const int indices[] = {broken, (int)reg->slot_count, 'Z' - 'A', UINT8_MAX - 'A'};
    for (size_t i = 0; i < ARRAYSIZE(indices); ++i) {
        FIELD(&a, DD_ABI_ACTOR_PALETTE, int32_t) = indices[i];
        check_base_scenes(&a, 0, "heroes/crusader/crusader_A/anim/");
    }
    CHECK(lookup(reg, broken)->failed && invalid_releases == released + 1);
    dead_request zero = {.class_id = "arbalest", .guid = 0x5150u};
    setup_dead_hero(&zero, zero.guid, 'Z');
    CHECK(!zero.dead_sprite->has_textures);
    CHECK(equal(((resource *)zero.loaded.resource)->path, "heroes/arbalest/anim/arbalest.sprite.dead.skel"));
    puts("Preview, dead hero and prisoner restore defaults for disabled or missing slots PASS");
}

static void native_unload(void *app)
{
    CHECK(app == &queue && !mounted && !classes && !bindings);
    for (size_t i = 0; i < ARRAYSIZE(ROSTER); ++i)
        CHECK(PTR(&ui_nodes[i], DD_ABI_UI_NODE_IDLE) == &stock_idles[i]);
    for (unsigned i = 0; i < resource_count; ++i) {
        CHECK(!resources[i].bytes);
        if (resources[i].owned)
            CHECK(resources[i].releases == 1);
    }
}

static void setup(void)
{
    InitializeCriticalSection(&lock);
    init_actor = TlsAlloc();
    act_out_performer = TlsAlloc();
    sprite_setup = TlsAlloc();
    CHECK(init_actor != TLS_OUT_OF_INDEXES && act_out_performer != TLS_OUT_OF_INDEXES &&
          sprite_setup != TLS_OUT_OF_INDEXES);
    mount_scope = TlsAlloc();
    CHECK(mount_scope != TLS_OUT_OF_INDEXES);
    saved_game_root = ".";
    runtime_ready = true;
    entry[DD_STORAGE_ADD_ALT_DIR] = native_add;
    entry[DD_MOUNT_CAMPAIGN_MODS] = native_mount;
    mount_campaign_mods(&queue);
    campaign *state = mounted;
    CHECK(state && state->packs.count == 27);
    vtbl[DD_ABI_VT_GET_ACTOR_CLASS / sizeof(void *)] = get_class;
    vtbl[DD_ABI_VT_REFRESH_ANIMATION / sizeof(void *)] = refresh_anim;
    storage[DD_HERO_UI_ASSETS_MAP] = &ui_tree;
    storage[DD_FX_MANAGER] = &manager;
    storage[DD_RESOURCE_MANAGER] = &resource_manager;
    storage[DD_SPINE_SPRITE_DESTROY_QUEUE] = &queue;
    storage[DD_HERO_STEP_HASH] = &step_hash;
    storage[DD_HERO_STEP_VTABLE] = step_vtable;
    entry[DD_LOAD_RESOURCES] = native_load;
    entry[DD_VECTOR512_PUSH_BACK] = push_palette;
    entry[DD_SET_PALETTE] = native_palette;
    entry[DD_INIT_SPINE_SPRITES] = native_init;
    entry[DD_UPDATE_PREVIEW] = native_update_preview;
    entry[DD_GET_SPINE_DATA] = native_get_spine;
    entry[DD_RESOURCE_HANDLE_GET] = get_resource;
    entry[DD_RESOURCE_HANDLE_RELEASE] = release_resource;
    entry[DD_FIND_ANIMATION] = find_animation;
    entry[DD_ENSURE_FX_LOADED] = ensure_shared;
    entry[DD_CREATE_VECTOR] = create_vector;
    entry[DD_CREATE_SINGLE] = create_single;
    entry[DD_SET_ANIMATION] = native_set_animation;
    entry[DD_DESTROY] = retire;
    entry[DD_SET_OVERRIDE_DIR] = native_set_override_dir;
    entry[DD_PLAY_ANIMATION] = native_animation;
    entry[DD_PLAY_FX_ON_SPRITE] = native_caster;
    entry[DD_PLAY_TARGET_FX] = native_target;
    entry[DD_PLAY_SKILL_FX] = native_skill_fx;
    entry[DD_GET_BATTLE_TIMELINE] = new_timeline;
    entry[DD_SETUP_DEAD_HERO] = native_setup_dead_hero;
    entry[DD_SETUP_PRISONER] = native_setup_prisoner;
    entry[DD_UNLOAD_CAMPAIGN] = native_unload;
}

int main(void)
{
    WCHAR actual[MAX_PATH], local[MAX_PATH];
    HMODULE proxy = GetModuleHandleW(L"winmm.dll");
    DWORD n = GetModuleFileNameW(proxy, actual, ARRAYSIZE(actual));
    DWORD m = GetFullPathNameW(L"winmm.dll", ARRAYSIZE(local), local, NULL);
    CHECK(proxy && n && n < ARRAYSIZE(actual) && m && m < ARRAYSIZE(local));
    CHECK(CompareStringOrdinal(actual, -1, local, -1, TRUE) == CSTR_EQUAL);
    CHECK(timeBeginPeriod(1) == TIMERR_NOERROR && timeEndPeriod(1) == TIMERR_NOERROR);
    puts("WINMM local proxy attached PASS");

    setup();
    check_all_18_zimik();
    check_crusader_coexistence();
    check_setup_dead_hero();
    check_setup_prisoner();
    check_crusader_scenes();
    unload_campaign(&queue);
    TlsFree(mount_scope);
    TlsFree(sprite_setup);
    TlsFree(act_out_performer);
    TlsFree(init_actor);
    DeleteCriticalSection(&lock);
    puts("roster and scenes PASS");
    return 0;
}
