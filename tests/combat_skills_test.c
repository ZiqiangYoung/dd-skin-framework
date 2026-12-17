// This Win64 host imports the local WINMM proxy and supplies game callbacks
// to exercise the production combat skill detours.
#include "skin_internal.h"

#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "combat skills line %d: %s\n", __LINE__, #x); \
    exit(1); \
} } while (0)

#define ZIMIK "ZIMIK-SKIN-"
#define DLC "dlc/580100_crimson_court/features/flagellant/"
enum { RAW_VANILLA = 4, VANILLA = 1, FX_ID = 37, CHEST_ID = 83, FX_FLAGS = 17 };

// Pin skill and act out fields independently of the runtime's address calculations.
_Static_assert(DD_ABI_SKILL_AREA_POS_OFFSET == 0x370 && DD_ABI_SKILL_TARGET_AREA_POS_OFFSET == 0x378 &&
               DD_ABI_BATTLE_SKILL == 0x238 && DD_ABI_SKILL_IS_RIPOSTE == 0x3ad, "skill ABI");
_Static_assert(DD_ABI_ACTOR_ANIM_STATE == 0xac8 && DD_ABI_ANIM_STATE_ATTACK_FRIENDLY == 0x14 &&
               DD_ABI_ACT_OUT_PERFORMER == 0x10 && DD_ABI_ACT_OUT_TARGET == 0x18 &&
               DD_ABI_CLASS_ACT_OUT_ANIM == 0x3c8 && DD_ABI_CLASS_ACT_OUT_FX == 0x408 &&
               DD_ABI_CLASS_ACT_OUT_TARGCHESTFX == 0x448, "act out ABI");

typedef struct {
    _Alignas(8) uint8_t data[0x20];
    const char *name;
    uint8_t *bytes;
    size_t size;
} resource;

typedef struct {
    _Alignas(8) uint8_t data[0xa0];
    const handles *source;
    const char *textures;
    bool retired;
} sprite;

typedef struct {
    _Alignas(8) uint8_t data[0xb60];
    directory path, palettes[12];
    handle anim, fx, shared[8];
} class_fixture;

typedef struct {
    _Alignas(8) uint8_t data[0x1300];
    class_fixture *object;
} actor;

static resource resources[256];
static sprite sprites[64];
static unsigned resource_count, sprite_count, texture_calls, chest_loads;
static class_fixture abomination, flagellant, houndmaster, antiquarian, leper, man_at_arms;
static actor abom, flag, vanilla, custom, offsets, removed, hunter, anti, leper_hero, guard, victim;
static _Alignas(8) uint8_t skill[1024], modes[2 * DD_ABI_MODE_SIZE];
static void *vtbl[9], *manager = &sprites, *resource_manager = &resources;
static int timeline, queue;

static resource *prepare(handle *h, const char *name)
{
    CHECK(resource_count < ARRAYSIZE(resources));
    resource *r = &resources[resource_count];
    *h = (handle){(int)resource_count++, 1, r};
    PTR(r, DD_ABI_SPINE_SKELETON_DATA) = r;
    PTR(r, DD_ABI_SPINE_ANIMATION_STATE_DATA) = r;
    r->name = name;
    return r;
}

static handle *get_spine(handle *h, const char *path, uint8_t textures, void *fn)
{
    CHECK(!PTR(fn, DD_ABI_FUNCTION_IMPL) && strstr(path, textures ? "/fx/" : "/anim/"));
    resource *r = prepare(h, path);
    FILE *file = fopen(path, "rb");
    CHECK(file && !fseek(file, 0, SEEK_END));
    long length = ftell(file);
    CHECK(length > 0 && !fseek(file, 0, SEEK_SET));
    r->size = (size_t)length;
    r->bytes = malloc(r->size);
    CHECK(r->bytes && fread(r->bytes, 1, r->size, file) == r->size);
    fclose(file);
    return h;
}

static void *get_resource(handle *h)
{
    return h->resource;
}

static void release_resource(void *mgr, handle *h)
{
    resource *r = h->resource;
    CHECK(mgr == resource_manager && r->bytes);
    free(r->bytes);
    r->bytes = NULL;
}

// The fixture names are short Spine strings (one-byte length including NUL).
// Inspect the file rather than inferring the animation from its filename.
static void *find_animation(void *data, const char *name)
{
    resource *r = data;
    if (!r->bytes)
        return equal(r->name, name) ? r : NULL; // Stock or shared handle.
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
    if (equal(name, "custom_global_chest")) {
        CHECK(object == &flagellant);
        ++chest_loads;
    }
    prepare(v->end++, name);
}

static void *create_sprite(const handles *v, uint8_t flip)
{
    CHECK(!flip && handle_count(v) && sprite_count < ARRAYSIZE(sprites));
    sprite *s = &sprites[sprite_count++];
    PTR(s, DD_ABI_SPRITE_PARTS) = v->begin;
    s->source = v;
    return s;
}

static void retire(void *q, void **p)
{
    sprite *s = *p;
    CHECK(q == &queue && s && !s->retired);
    s->retired = true;
}

static void set_textures(void *p, const char *path)
{
    sprite *s = p;
    CHECK(!s->retired && path);
    s->textures = path;
    ++texture_calls;
}

static void *get_class(void *a)
{
    return ((actor *)a)->object;
}

static void native_add(void *manager, uint8_t unused, const char *root, void *tree)
{
    CHECK(manager == &queue && unused == 1 && root && !tree);
}

static void native_mount(void *app)
{
    const char *names[] = {
        ZIMIK "Abomination", ZIMIK "Leper", ZIMIK "Antiquarian",
        ZIMIK "Flagellant", ZIMIK "Flagellant-Friendly", ZIMIK "Flagellant-Offsets", ZIMIK "Flagellant-Removed",
        ZIMIK "Houndmaster", ZIMIK "Man-at-Arms", "Test-Leper", "ArtFX", "Art", "FX"
    };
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
    CHECK(index >= 0 && index < VANILLA);
    FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t) = index;
}

static void native_init(void *a)
{
    void *object = get_class(a);
    PTR(a, DD_ABI_ACTOR_ANIM) = create_sprite((handles *)AT(object, DD_ABI_CLASS_ANIM), 0);
    set_palette(a, FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t));
    PTR(a, DD_ABI_ACTOR_FX) = create_sprite((handles *)AT(object, DD_ABI_CLASS_FX), 0);
}

static void setup_class(class_fixture *c, const char *id, const char *stock_fx, size_t added)
{
    const char *mount = c == &flagellant ? DLC : "";
    strcpy((char *)c + DD_ABI_CLASS_ID, id);
    strcpy((char *)c + DD_ABI_CLASS_ROOT, "heroes");
    FIELD(c, DD_ABI_CLASS_HASH, uint32_t) = resource_count + 1;
    snprintf(c->path.path, sizeof(directory), "%sheroes/%s/anim/%s.sprite.idle.skel", mount, id, id);
    FIELD(c, DD_ABI_CLASS_ANIM_PATHS, directories) = (directories){&c->path, &c->path+1, &c->path+1};
    for (int i = 0; i < RAW_VANILLA; ++i)
        snprintf(c->palettes[i].path, sizeof(directory), "%sheroes/%s/%s_%c/", mount, id, id, 'A'+i);
    directories *dirs = (directories *)AT(c, DD_ABI_CLASS_PALETTES);
    *dirs = (directories){c->palettes, c->palettes + RAW_VANILLA, c->palettes + ARRAYSIZE(c->palettes)};
    prepare(&c->anim, "idle");
    prepare(&c->fx, stock_fx);
    FIELD(c, DD_ABI_CLASS_ANIM, handles) = (handles){&c->anim, &c->anim+1, &c->anim+1};
    FIELD(c, DD_ABI_CLASS_FX, handles) = (handles){&c->fx, &c->fx+1, &c->fx+1};
    FIELD(c, DD_ABI_CLASS_SHARED, handles) =
        (handles){c->shared, c->shared, c->shared + ARRAYSIZE(c->shared)};
    load_resources(c, 1);
    ClassSkinTable *registered = registered_class(c);
    CHECK(registered && registered->fallback_palette == 0 && registered->base_count == VANILLA &&
          palette_count(dirs) == VANILLA + added);
    char expected_a[DD_ABI_DIRECTORY_CAP];
    snprintf(expected_a, sizeof(expected_a), "%sheroes/%s/%s_A/", mount, id, id);
    CHECK(!lookup(registered, 0) && equal(dirs->begin[0].path, expected_a));
    for (size_t i = VANILLA; i < palette_count(dirs); ++i) {
        pack_cache *s = lookup(registered, (int32_t)i);
        CHECK(s && !strncmp(dirs->begin[i].path, s->pack->mod_root, strlen(s->pack->mod_root)));
    }
}

static pack_cache *equip(actor *a, class_fixture *c, int index, const char *pack)
{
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
    if (!pack) {
        CHECK(!s && fx->source == (handles *)AT(c, DD_ABI_CLASS_FX));
        return NULL;
    }
    CHECK(s && s->loaded && equal(s->pack->pack_name, pack));
    CHECK(equal(anim->textures, s->pack->slots[0].anim_tex_dir));
    CHECK(handle_count(&s->anim_handles) == s->pack->anim_count);
    CHECK(s->pack->fx_count || !s->merged_fx_handles.begin);
    CHECK(handle_count(fx->source) == s->pack->fx_count + 1);
    CHECK(same_handle(fx->source->end - 1, &c->fx));
    return s;
}

static void set_skill(const char *id, const char *anim, const char *fx, const char *target)
{
    memset(skill, 0, sizeof(skill));
    strcpy((char *)skill + DD_ABI_SKILL_ID, id);
    strcpy((char *)skill + DD_ABI_SKILL_ANIM, anim);
    strcpy((char *)skill + DD_ABI_SKILL_FX, fx);
    strcpy((char *)skill + DD_ABI_SKILL_TARGET, target);
}

static const char *animation_name;
static resource *animation_asset;

static void native_animation(void *a, const char *name, const void *source, uint8_t loop, uint8_t random)
{
    CHECK(a == source && loop == 1 && !random && !animation_name);
    animation_name = name;
    sprite *anim = PTR(a, DD_ABI_ACTOR_ANIM);
    CHECK(anim && !anim->retired);
    // Native PlayAnimation looks up the mode suffix on the existing sprite.
    void *mode = performer_mode(get_class(a), a);
    char qualified[128];
    if (mode) {
        snprintf(qualified, sizeof(qualified), "%s_%s", name, TEXT_AT(mode, DD_ABI_MODE_NAME));
        name = qualified;
    }
    animation_asset = resolve(anim->source, name);
}

static void check_animation(actor *a, const char *name, const char *expected, const char *asset)
{
    animation_name = NULL;
    play_animation(a, name, a, 1, 0);
    CHECK(equal(animation_name, expected));
    if (asset)
        CHECK(animation_asset && strstr(animation_asset->name, asset));
}

static unsigned caster_calls, target_calls, stock_targets, timelines;
static uint32_t target_flags;
static const char *caster_name, *target_name, *target_bone;
static sprite *caster_sprite;
static const handles *target_local;
static handles *target_shared;
static void *target_mode;

static uint32_t native_caster(void *mgr, void *tl, uint32_t flags, void *p, const char *name,
                              void *mode, void *a, const char *bone, uint8_t destroy)
{
    CHECK(mgr == manager && tl == &timeline && flags == FX_FLAGS && mode == modes);
    CHECK(p == PTR(a, DD_ABI_ACTOR_FX) && equal(bone, "fxskill") && !destroy);
    ++caster_calls;
    caster_sprite = p;
    caster_name = name;
    return FX_ID;
}

static void check_caster(actor *a, const char *name, const char *expected)
{
    unsigned calls = caster_calls;
    uint32_t result = play_fx_on_sprite(manager, &timeline, FX_FLAGS, PTR(a, DD_ABI_ACTOR_FX),
                                        name, modes, a, "fxskill", 0);
    if (!expected) {
        CHECK(result == UINT32_MAX && caster_calls == calls);
        return;
    }
    CHECK(result == FX_ID && caster_calls == calls + 1 && equal(caster_name, expected));
    CHECK(caster_sprite == PTR(a, DD_ABI_ACTOR_FX) && !caster_sprite->retired);
    if (name == expected)
        CHECK(caster_name == name);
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
    CHECK(mgr == manager && tl == &timeline && target == &victim);
    ++target_calls;
    target_flags = flags;
    target_local = local;
    target_shared = shared;
    target_name = name;
    target_bone = bone;
    target_mode = mode;
    return CHEST_ID;
}

static void check_target(actor *a, const char *expected, const char *bone, const char *file)
{
    sprite *fx = PTR(a, DD_ABI_ACTOR_FX);
    unsigned calls = target_calls, before = timelines;
    play_target_fx(&queue, a, &victim, skill, 1);
    CHECK(!stock_targets);
    if (!expected) {
        CHECK(target_calls == calls && timelines == before);
        return;
    }
    CHECK(target_calls == calls + 1 && timelines == before + 1);
    CHECK(target_local == fx->source && equal(target_bone, bone));
    CHECK(target_shared == (handles *)AT(a->object, DD_ABI_CLASS_SHARED) && equal(target_name, expected));
    CHECK(!target_mode && !target_flags);
    resource *r = resolve(target_local, target_name);
    CHECK(r && strstr(r->name, file));
}

static sprite *replace_with_stock(actor *a)
{
    destroy_sprite(&PTR(a, DD_ABI_ACTOR_FX));
    sprite *stock = create_sprite((handles *)AT(a->object, DD_ABI_CLASS_FX), 0);
    PTR(a, DD_ABI_ACTOR_FX) = stock;
    CHECK(!owner(stock));
    return stock;
}

static void check_recovery(actor *a, sprite *stock, pack_cache *s)
{
    CHECK(stock->retired && owner(caster_sprite) == s && caster_sprite == PTR(a, DD_ABI_ACTOR_FX));
    CHECK(caster_sprite->source == &s->merged_fx_handles);
    resource *r = resolve(caster_sprite->source, caster_name);
    CHECK(r && strstr(r->name, "/fx/houndmaster.sprite.blackjack.skel"));
}

static pack_cache *equip_zimik(actor *a, class_fixture *c, int index, const char *pack)
{
    pack_cache *s = equip(a, c, index, pack);
    char expected[DD_ABI_DIRECTORY_CAP];
    const char *id = TEXT_AT(c, DD_ABI_CLASS_ID);
    snprintf(expected, sizeof(expected), "mods/%s/heroes/%s/ZIMIK_%s_A/", pack, id, id);
    CHECK(s->pack->slot_count == 1 && equal(c->palettes[index].path, s->pack->slots[0].palette_dir));
    strcat(expected, "anim/");
    CHECK(equal(s->pack->slots[0].anim_tex_dir, expected));
    return s;
}

static void check_abomination(void)
{
    setup_class(&abomination, "abomination", "transform", 1);
    pack_cache *s = equip_zimik(&abom, &abomination, VANILLA, ZIMIK "Abomination");
    CHECK(handle_count(&s->anim_handles) == 17 && !s->pack->fx_count);
    PTR(&abomination, DD_ABI_CLASS_MODES) = modes;
    PTR(&abomination, DD_ABI_CLASS_MODES + DD_ABI_VECTOR_END) = modes + sizeof(modes);
    const char *names[] = {"human", "beast"};
    void *original = PTR(&abom, DD_ABI_ACTOR_ANIM);
    set_skill("transform", "attack_transform", "transform", "");
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *mode = modes + i * DD_ABI_MODE_SIZE;
        strcpy((char *)mode + DD_ABI_MODE_NAME, names[i]);
        FIELD(mode, DD_ABI_MODE_ID, uint32_t) = 100 + i;
        FIELD(&abom, DD_ABI_ACTOR_MODE, uint32_t) = 100 + i;
        CHECK(performer_mode(&abomination, &abom) == mode);
        check_animation(&abom, "combat", "combat", i ? ".combat2.skel" : ".combat.skel");
        check_animation(&abom, "attack_transform", "attack_transform",
                        i ? ".attack_transform2.skel" : ".attack_transform.skel");
        CHECK(PTR(&abom, DD_ABI_ACTOR_ANIM) == original && owner(original) == s);
        check_caster(&abom, TEXT_AT(skill, DD_ABI_SKILL_FX), "transform");
    }
    // Supply a nonempty caster sentinel even for stock versions with only manacles_target.
    set_skill("manacles", "attack_chain", "manacles", "manacles_target");
    check_caster(&abom, TEXT_AT(skill, DD_ABI_SKILL_FX), NULL);
    check_target(&abom, NULL, NULL, NULL);
    set_skill("vomit", "attack_barf", "vomit", "vomit_target");
    check_caster(&abom, TEXT_AT(skill, DD_ABI_SKILL_FX), NULL);
    check_target(&abom, NULL, NULL, NULL);
    puts("Abomination palettes, human/beast animation and FX PASS");
}

static void check_flagellant(void)
{
    setup_class(&flagellant, "flagellant", "punish", 7);
    CHECK(equal(flagellant.path.path, DLC "heroes/flagellant/anim/flagellant.sprite.idle.skel"));
    CHECK(equal(flagellant.palettes[0].path, DLC "heroes/flagellant/flagellant_A/"));
    equip(&vanilla, &flagellant, 0, NULL);
    pack_cache *s = equip_zimik(&flag, &flagellant, VANILLA, ZIMIK "Flagellant");
    set_skill("redeem", "attack_redeem", "redeem", "redeem_target");
    check_animation(&flag, "attack_redeem", "attack_kuxsk5", ".attack_kuxsk5.skel");
    set_skill("rain_of_sorrows", "attack_rain", "rain_of_sorrows", "");
    check_caster(&flag, TEXT_AT(skill, DD_ABI_SKILL_FX), "punish");
    CHECK(caster_sprite->source == &s->merged_fx_handles);
    set_skill("endure", "attack_suffer", "endure", "");
    check_target(&flag, "redeem_target", "fxskill", "/fx/flagellant.sprite.redeem_target.skel");
    puts("Flagellant DLC mounting and skill overrides PASS");
}

static void check_houndmaster(void)
{
    setup_class(&houndmaster, "houndmaster", "blackjack", 1);
    pack_cache *s = equip_zimik(&hunter, &houndmaster, VANILLA, ZIMIK "Houndmaster");
    CHECK(!s->pack->has_art && !s->pack->art);
    CHECK(handle_count(&s->anim_handles) == 15 && s->pack->fx_count == 7);
    set_skill("blackjack", "attack_club", "blackjack", "guard_dog");
    sprite *stock = replace_with_stock(&hunter);
    const char *name = TEXT_AT(skill, DD_ABI_SKILL_FX);
    check_caster(&hunter, name, name);
    check_recovery(&hunter, stock, s);
    check_target(&hunter, "guard_dog", "fxskill", "/fx/houndmaster.sprite.guard_dog.skel");
    puts("Houndmaster non-Art caster recovery and target FX PASS");
}

static void check_antiquarian(void)
{
    setup_class(&antiquarian, "antiquarian", "flashpowder", 1);
    equip_zimik(&anti, &antiquarian, VANILLA, ZIMIK "Antiquarian");
    set_skill("cower", "defend", "cower", "");
    check_animation(&anti, "defend", "defend1", ".defend1.skel");
    set_skill("flashpowder", "attack_ranged", "flashpowder", "flashpowder_target");
    check_target(&anti, "flashpowder_target", "fxchest", "/fx/antiquarian.sprite.flashpowder_target.skel");
    set_skill("fortifying_vapours", "attack_heal", "fortifying_vapours", "fortifying_vapours_target");
    check_target(&anti, "fortifying_vapours_target", "fxskill", "/fx/antiquarian.sprite.fortifying_vapours.skel");
    puts("Antiquarian cower, chest-only flashpowder and fortifying vapours PASS");
}

static void check_leper(void)
{
    // Campaign order puts the two-slot pack after ZIMIK.
    setup_class(&leper, "leper", "withstand", 3);
    equip_zimik(&leper_hero, &leper, VANILLA, ZIMIK "Leper");
    actor two_slot = {0};
    pack_cache *s = equip(&two_slot, &leper, VANILLA + 1, "Test-Leper");
    const dd_skin_slot *slots = s->pack->slots;
    CHECK(s->pack->slot_count == 2 && !equal(slots[0].anim_tex_dir, slots[1].anim_tex_dir));
    CHECK(strstr(slots[0].palette_dir, "/Test_leper_A/") && strstr(slots[1].palette_dir, "/Test_leper_B/"));
    CHECK(strstr(slots[0].anim_tex_dir, "/Test_leper_A/anim/") && strstr(slots[1].anim_tex_dir, "/Test_leper_B/anim/"));
    sprite *anim = PTR(&two_slot, DD_ABI_ACTOR_ANIM), *fx = PTR(&two_slot, DD_ABI_ACTOR_FX);
    unsigned created = sprite_count, calls = texture_calls;
    for (int i = 1; i >= 0; --i) {
        set_palette(&two_slot, VANILLA + 1 + i);
        CHECK(FIELD(&two_slot, DD_ABI_ACTOR_PALETTE, int32_t) == VANILLA + 1 + i);
        CHECK(PTR(&two_slot, DD_ABI_ACTOR_ANIM) == anim && PTR(&two_slot, DD_ABI_ACTOR_FX) == fx);
        CHECK(sprite_count == created && !anim->retired && !fx->retired);
        ++calls;
        CHECK(texture_calls == calls && equal(anim->textures, slots[i].anim_tex_dir));
    }
    set_skill("withstand", "defend", "withstand", "");
    check_animation(&leper_hero, "defend", "defendD", ".defendD.skel");
    set_skill("intimidate", "attack_intimidate", "intimidate", "");
    check_animation(&leper_hero, "attack_intimidate", "attack_intimidate2", ".attack_intimidate2.skel");
    puts("Leper A/B texture-only live swap and animations PASS");
}

static void check_riposte(void)
{
    setup_class(&man_at_arms, "man_at_arms", "riposte", 1);
    equip_zimik(&guard, &man_at_arms, VANILLA, ZIMIK "Man-at-Arms");
    set_skill("riposte1", "attack_shield", "riposte", "");
    const char *name = TEXT_AT(skill, DD_ABI_SKILL_FX);
    check_caster(&guard, name, name); // Same ID, ordinary combat skill.
    skill[DD_ABI_SKILL_IS_RIPOSTE] = 1;
    check_caster(&guard, name, NULL);
    puts("Man-at-Arms typed riposte removal PASS");
}

// The same ActorCombatSkill* is held by Battle and all three Flagellants.
// Compare bytes, including signed zero, before, during and after each call.
static _Alignas(8) uint8_t battle[0x240], callback[DD_ABI_FUNCTION_SIZE];
static actor *targets[] = {&victim};
static const float stock_xy[] = {50, 0, -50, 0}, zero_xy[4] = {0};
static const float custom_xy[] = {-12.5f, 7.25f, 31.75f, -4.5f};

typedef struct {
    dd_target_id id;
    actor *performer;
    const float *xy;
    bool called, nest;
} presentation;

static presentation *current;

static void check_xy(const void *p, const float *xy)
{
    CHECK(p == skill && PTR(battle, DD_ABI_BATTLE_SKILL) == p);
    CHECK(!memcmp(AT(p, DD_ABI_SKILL_AREA_POS_OFFSET), xy, 2 * sizeof(float)));
    CHECK(!memcmp(AT(p, DD_ABI_SKILL_TARGET_AREA_POS_OFFSET), xy + 2, 2 * sizeof(float)));
}

static void present(dd_target_id id, actor *a, const float *xy, bool nest)
{
    presentation frame = {id, a, xy, false, nest}, *outer = current;
    current = &frame;
    uint8_t original[sizeof(skill)];
    memcpy(original, skill, sizeof(skill));
    CHECK(PTR(a, DD_ABI_ACTOR_SKILL) == skill);
    switch (id) {
    case DD_START_SKILL_ZOOM:
        start_skill_zoom(battle, a, skill, targets);
        break;
    case DD_START_TELEPORT_ZOOM:
        start_teleport_zoom(battle, a, skill, targets);
        break;
    case DD_PERFORM_FRIENDLY_SKILL_PRESENTATION: {
        // Keep a real Win64 call boundary on both sides of the detour at -O2.
        DD_PERFORM_FRIENDLY_SKILL_PRESENTATION_fn volatile invoke = perform_friendly_skill_presentation;
        invoke(battle, &timeline, a, skill, targets, callback, 0xa5, 0x5a);
        break;
    }
    default:
        CHECK(false);
    }
    CHECK(frame.called && !memcmp(original, skill, sizeof(skill)));
    CHECK(PTR(battle, DD_ABI_BATTLE_SKILL) == skill && PTR(a, DD_ABI_ACTOR_SKILL) == skill);
    current = outer;
}

static void observe(dd_target_id id, void *b, void *a, const void *p, const void *t)
{
    CHECK(current && !current->called && current->id == id);
    CHECK(b == battle && a == current->performer && t == targets);
    check_xy(p, current->xy);
    current->called = true;
    if (current->nest) {
        if (id == DD_PERFORM_FRIENDLY_SKILL_PRESENTATION)
            present(DD_START_SKILL_ZOOM, &offsets, custom_xy, true);
        else
            present(DD_START_TELEPORT_ZOOM, &flag, zero_xy, false);
        check_xy(p, current->xy);
    }
}

static void native_zoom(void *b, void *a, const void *p, const void *t)
{
    observe(DD_START_SKILL_ZOOM, b, a, p, t);
}

static void native_teleport(void *b, void *a, const void *p, const void *t)
{
    observe(DD_START_TELEPORT_ZOOM, b, a, p, t);
}

static void native_friendly(void *b, void *tl, void *a, const void *p, void *t,
                            const void *cb, uint8_t zoom, uint8_t in_battle)
{
    // Distinct pointer and byte sentinels at Win64 stack offsets +28/+30/+38/+40.
    CHECK(tl == &timeline && cb == callback && zoom == 0xa5 && in_battle == 0x5a);
    observe(DD_PERFORM_FRIENDLY_SKILL_PRESENTATION, b, a, p, t);
}

static void check_offsets(void)
{
    equip(&offsets, &flagellant, VANILLA + 2, ZIMIK "Flagellant-Offsets");
    set_skill("exsanguinate", "attack_exsanguinate", "exsanguinate", "");
    PTR(battle, DD_ABI_BATTLE_SKILL) = skill;
    memcpy(AT(skill, DD_ABI_SKILL_AREA_POS_OFFSET), stock_xy, sizeof(stock_xy));
    const dd_target_id ids[] = {DD_START_SKILL_ZOOM, DD_START_TELEPORT_ZOOM,
                                DD_PERFORM_FRIENDLY_SKILL_PRESENTATION};
    for (size_t i = 0; i < ARRAYSIZE(ids); ++i) {
        present(ids[i], &flag, zero_xy, false);
        check_xy(skill, stock_xy);
        present(ids[i], &vanilla, stock_xy, false);
        present(ids[i], &offsets, custom_xy, false);
        check_xy(skill, stock_xy);
        present(ids[i], &vanilla, stock_xy, false);
    }
    // Original -> zero -> custom -> zero, unwinding in reverse on one pointer.
    const float signed_xy[] = {50, -0.0f, -50, -0.0f};
    memcpy(AT(skill, DD_ABI_SKILL_AREA_POS_OFFSET), signed_xy, sizeof(signed_xy));
    present(DD_PERFORM_FRIENDLY_SKILL_PRESENTATION, &flag, zero_xy, true);
    present(DD_START_SKILL_ZOOM, &vanilla, signed_xy, false);
    puts("Offsets three presentations, Win64 arguments, shared pointer and nested restore PASS");
}

typedef struct {
    actor *performer;
    const char *caster, *chest;
    _Alignas(8) uint8_t capture[0x20];
    bool called;
} friendly_attack;

static friendly_attack *attack;

static void check_skill_fx(actor *a, void *target, const char *name, const char *bone,
                           const handles *expected_local, const char *expected)
{
    handles *local = (handles *)AT(a->object, DD_ABI_CLASS_FX);
    handles *shared = (handles *)AT(a->object, DD_ABI_CLASS_SHARED);
    unsigned before = target_calls;
    uint32_t result = play_skill_fx(manager, &timeline, FX_FLAGS, local, shared, name, modes, target, bone);
    if (!expected) {
        CHECK(result == UINT32_MAX && target_calls == before);
        return;
    }
    CHECK(result == CHEST_ID && target_calls == before + 1 && equal(target_name, expected));
    CHECK(target_local == expected_local && target_shared == shared && target_mode == modes);
    CHECK(target_bone == bone && target_flags == FX_FLAGS);
    if (name == expected)
        CHECK(target_name == name);
}

// Simulate the native capture reading its two Actor* fields and calling the
// two lower-level hooks while the production PlayFriendlyAttackFx owns TLS.
static void native_attack(const void *capture)
{
    CHECK(capture == attack->capture && !attack->called);
    attack->called = true;
    actor *a = PTR(capture, DD_ABI_ACT_OUT_PERFORMER);
    void *target = PTR(capture, DD_ABI_ACT_OUT_TARGET);
    CHECK(a == attack->performer && target == &victim && TlsGetValue(act_out_performer) == a);
    pack_cache *s = lookup(registered_class(a->object), FIELD(a, DD_ABI_ACTOR_PALETTE, int32_t));
    handles *local = (handles *)AT(a->object, DD_ABI_CLASS_FX);
    const char *caster = TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_FX);
    const char *chest = TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_TARGCHESTFX);
    check_caster(a, caster, attack->caster);
    // Wrong bone or name stays on the unmodified class vector even inside the capture.
    check_skill_fx(a, target, chest, "fxhead", local, chest);
    const char *other = "other_chest";
    check_skill_fx(a, target, other, "fxchest", local, other);
    check_skill_fx(a, target, chest, "fxchest", s && s->pack->fx_count ? &s->merged_fx_handles : local,
                   attack->chest);
}

static void friendly_case(actor *a, const char *animation, const char *caster, const char *chest)
{
    const char *stock_anim = TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_ANIM);
    const char *stock_chest = TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_TARGCHESTFX);
    handles *local = (handles *)AT(a->object, DD_ABI_CLASS_FX);
    FIELD(a, DD_ABI_ACTOR_ANIM_STATE, uint32_t) = 0;
    check_animation(a, stock_anim, stock_anim, NULL);
    FIELD(a, DD_ABI_ACTOR_ANIM_STATE, uint32_t) = DD_ABI_ANIM_STATE_ATTACK_FRIENDLY;
    check_animation(a, "idle", "idle", NULL);
    check_animation(a, stock_anim, animation, a == &custom ? ".attack_kuxsk5.skel" : NULL);

    check_skill_fx(a, &victim, stock_chest, "fxchest", local, stock_chest);
    friendly_attack test = {.performer = a, .caster = caster, .chest = chest};
    PTR(test.capture, DD_ABI_ACT_OUT_PERFORMER) = a;
    PTR(test.capture, DD_ABI_ACT_OUT_TARGET) = &victim;
    attack = &test;
    play_friendly_attack_fx(test.capture);
    CHECK(test.called && !TlsGetValue(act_out_performer));
    attack = NULL;
    check_skill_fx(a, &victim, stock_chest, "fxchest", local, stock_chest);
}

static void unchanged_friendly(actor *a)
{
    friendly_case(a, TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_ANIM),
                  TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_FX),
                  TEXT_AT(a->object, DD_ABI_CLASS_ACT_OUT_TARGCHESTFX));
}

static void check_act_out(void)
{
    strcpy((char *)&flagellant + DD_ABI_CLASS_ACT_OUT_ANIM, "attack_punish");
    strcpy((char *)&flagellant + DD_ABI_CLASS_ACT_OUT_FX, "punish");
    strcpy((char *)&flagellant + DD_ABI_CLASS_ACT_OUT_TARGCHESTFX, "punish_target");
    strcpy((char *)&houndmaster + DD_ABI_CLASS_ACT_OUT_ANIM, "attack_club");
    strcpy((char *)&houndmaster + DD_ABI_CLASS_ACT_OUT_FX, "blackjack");
    strcpy((char *)&houndmaster + DD_ABI_CLASS_ACT_OUT_TARGCHESTFX, "blood_splatter");
    // A matching current skill must not suppress an unrelated friendly attack.
    set_skill("exsanguinate", "attack_punish", "punish", "");
    handles *shared = (handles *)AT(&flagellant, DD_ABI_CLASS_SHARED);
    CHECK(!chest_loads && !resolve(shared, "custom_global_chest"));
    pack_cache *s = equip(&custom, &flagellant, VANILLA + 1, ZIMIK "Flagellant-Friendly");
    CHECK(s->pack->art && s->pack->art->has_act_out_display && s->shared_ready);
    CHECK(chest_loads == 1 && resolve(shared, "custom_global_chest"));
    CHECK(!resolve(&s->merged_fx_handles, "custom_global_chest"));
    friendly_case(&custom, "attack_kuxsk5", "redeem_target", "custom_global_chest");
    CHECK(caster_sprite->source == &s->merged_fx_handles && chest_loads == 1);

    s = equip(&removed, &flagellant, VANILLA + 3, ZIMIK "Flagellant-Removed");
    CHECK(s->pack->art && s->pack->art->has_act_out_display);
    friendly_case(&removed, "attack_punish", NULL, NULL);
    s = owner(PTR(&offsets, DD_ABI_ACTOR_ANIM));
    CHECK(s->pack->art && !s->pack->art->has_act_out_display);
    unchanged_friendly(&offsets);

    s = owner(PTR(&hunter, DD_ABI_ACTOR_ANIM));
    sprite *stock = replace_with_stock(&hunter);
    unchanged_friendly(&hunter);
    check_recovery(&hunter, stock, s);
    void *vanilla_fx = PTR(&vanilla, DD_ABI_ACTOR_FX);
    unsigned created = sprite_count;
    unchanged_friendly(&vanilla);
    CHECK(caster_sprite == vanilla_fx && sprite_count == created && !owner(caster_sprite));
    puts("ActOut friendly animation, caster, shared chest, removal and passthrough PASS");
}

static void check_inherited_combat(void)
{
    enum { ART_FX = VANILLA + 4, ART_ONLY, FX_ONLY };
    actor a = {0};
    ClassSkinTable *c = registered_class(&flagellant);
    handles *shared = (handles *)AT(&flagellant, DD_ABI_CLASS_SHARED);
    handle *original_end = shared->end;
    unsigned created = sprite_count;
    pack_cache *combined = equip(&a, &flagellant, ART_FX, "ArtFX");
    sprite *anim = PTR(&a, DD_ABI_ACTOR_ANIM);
    CHECK(!owner(anim) && !combined->pack->anim_count && combined->pack->fx_count == 2);
    CHECK(sprite_count == created + 3 && anim == &sprites[created]);
    set_skill("exsanguinate", "attack_exsanguinate", "exsanguinate", "native_target");
    memcpy(AT(skill, DD_ABI_SKILL_AREA_POS_OFFSET), stock_xy, sizeof(stock_xy));
    strcpy((char *)&flagellant + DD_ABI_CLASS_ACT_OUT_FX, "native_friendly");
    for (int index = ART_FX; index <= ART_ONLY; ++index) {
        bool own = index == ART_FX;
        pack_cache *s = lookup(c, index);
        const char *effect = own ? "redeem_target" : "punish";
        const char *file = own ? "/fx/flagellant.sprite.redeem_target.skel" : "punish";
        if (!own) {
            // Force the Art-only slot to resolve both globals itself.
            shared->end = original_end;
            set_palette(&a, index);
        }
        sprite *fx = PTR(&a, DD_ABI_ACTOR_FX);
        CHECK(s && s->loaded && s->shared_ready && !s->anim_handles.begin && s->pack->has_art);
        CHECK(!own == !s->merged_fx_handles.begin && owner(fx) == (own ? s : NULL));
        CHECK(fx->source == (own ? &s->merged_fx_handles : (handles *)AT(&flagellant, DD_ABI_CLASS_FX)));
        CHECK(shared->end == original_end + 2 && resolve(shared, "shared_miss") && resolve(shared, "shared_friendly"));
        CHECK(!resolve(shared, effect) && equal(anim->textures, s->pack->slots[0].anim_tex_dir));
        unsigned before = sprite_count;
        check_animation(&a, "attack_exsanguinate", "idle", "idle");
        check_caster(&a, "exsanguinate", effect);
        CHECK(caster_sprite == fx && resolve(fx->source, effect));
        check_target(&a, effect, "fxchest", file);
        unsigned calls = target_calls;
        play_target_fx(&queue, &a, &victim, skill, 0);
        CHECK(target_calls == calls + 1 && target_local == fx->source && target_shared == shared);
        CHECK(equal(target_name, "shared_miss") && equal(target_bone, "fxhead"));
        present(DD_START_SKILL_ZOOM, &a, custom_xy, false);
        present(DD_START_TELEPORT_ZOOM, &a, custom_xy, false);
        present(DD_PERFORM_FRIENDLY_SKILL_PRESENTATION, &a, custom_xy, false);
        friendly_case(&a, "idle", effect, "shared_friendly");
        CHECK(caster_sprite == fx && sprite_count == before && PTR(&a, DD_ABI_ACTOR_ANIM) == anim);
        FIELD(&a, DD_ABI_ACTOR_ANIM_STATE, uint32_t) = 0;
        if (own) {
            sprite *stock = replace_with_stock(&a);
            check_caster(&a, "exsanguinate", effect);
            CHECK(stock->retired && owner(caster_sprite) == s && sprite_count == before + 2);
        }
    }
    puts("Base skeleton with Art or Art and FX routes skills, offsets and friendly attacks PASS");

    sprite *stock = PTR(&a, DD_ABI_ACTOR_FX);
    created = sprite_count;
    set_palette(&a, 0);
    CHECK(sprite_count == created && PTR(&a, DD_ABI_ACTOR_FX) == stock);
    check_animation(&a, "attack_exsanguinate", "attack_exsanguinate", NULL);
    set_palette(&a, FX_ONLY);
    pack_cache *fx = lookup(c, FX_ONLY);
    CHECK(fx && !fx->pack->has_art && !fx->pack->anim_count && fx->pack->fx_count);
    CHECK(stock->retired && sprite_count == created + 1 && owner(PTR(&a, DD_ABI_ACTOR_FX)) == fx);
    set_skill("exsanguinate", "attack_exsanguinate", "punish", "redeem_target");
    check_animation(&a, "attack_exsanguinate", "attack_exsanguinate", NULL);
    stock = replace_with_stock(&a);
    const char *name = TEXT_AT(skill, DD_ABI_SKILL_FX);
    check_caster(&a, name, name);
    CHECK(stock->retired && owner(caster_sprite) == fx);
    resource *r = resolve(caster_sprite->source, name);
    CHECK(r && strstr(r->name, "mods/FX/heroes/flagellant/fx/"));
    check_target(&a, "redeem_target", "fxskill", "mods/FX/heroes/flagellant/fx/");
    unchanged_friendly(&a);
    CHECK(PTR(&a, DD_ABI_ACTOR_ANIM) == anim && !anim->retired && sprite_count == created + 3);
    puts("Independent FX without Art keeps stock names and recovers only FX PASS");

    set_palette(&a, ART_ONLY);
    pack_cache *art = lookup(c, ART_ONLY);
    class_fixture corpse = {0};
    unsigned passed = stock_targets;
    for (int i = 0; i < 3; ++i) {
        art->failed = i == 0;
        PTR(&a, DD_ABI_ACTOR_ANIM) = i == 1 ? PTR(&flag, DD_ABI_ACTOR_ANIM) : anim;
        a.object = i == 2 ? &corpse : &flagellant;
        check_animation(&a, "attack_exsanguinate", "attack_exsanguinate", NULL);
        play_target_fx(&queue, &a, &victim, skill, 1);
    }
    CHECK(stock_targets == passed + 3);
    puts("Failed slots, wrong skeletons and corpse classes bypass overrides PASS");
}

static void native_unload(void *app)
{
    CHECK(app == &queue && !mounted && !classes && !bindings);
    for (unsigned i = 0; i < resource_count; ++i)
        CHECK(!resources[i].bytes);
}

static void setup(void)
{
    InitializeCriticalSection(&lock);
    init_actor = TlsAlloc();
    act_out_performer = TlsAlloc();
    CHECK(init_actor != TLS_OUT_OF_INDEXES && act_out_performer != TLS_OUT_OF_INDEXES);
    mount_scope = TlsAlloc();
    CHECK(mount_scope != TLS_OUT_OF_INDEXES);
    saved_game_root = ".";
    runtime_ready = true;
    entry[DD_STORAGE_ADD_ALT_DIR] = native_add;
    entry[DD_MOUNT_CAMPAIGN_MODS] = native_mount;
    mount_campaign_mods(&queue);
    campaign *state = mounted;
    CHECK(state && state->packs.count == 13);
    vtbl[DD_ABI_VT_GET_ACTOR_CLASS / sizeof(void *)] = get_class;
    storage[DD_FX_MANAGER] = &manager;
    storage[DD_RESOURCE_MANAGER] = &resource_manager;
    storage[DD_SPINE_SPRITE_DESTROY_QUEUE] = &queue;
    entry[DD_LOAD_RESOURCES] = native_load;
    entry[DD_VECTOR512_PUSH_BACK] = push_palette;
    entry[DD_SET_PALETTE] = native_palette;
    entry[DD_INIT_SPINE_SPRITES] = native_init;
    entry[DD_GET_SPINE_DATA] = get_spine;
    entry[DD_RESOURCE_HANDLE_GET] = get_resource;
    entry[DD_RESOURCE_HANDLE_RELEASE] = release_resource;
    entry[DD_FIND_ANIMATION] = find_animation;
    entry[DD_ENSURE_FX_LOADED] = ensure_shared;
    entry[DD_CREATE_VECTOR] = create_sprite;
    entry[DD_DESTROY] = retire;
    entry[DD_SET_OVERRIDE_DIR] = set_textures;
    entry[DD_PLAY_ANIMATION] = native_animation;
    entry[DD_PLAY_FX_ON_SPRITE] = native_caster;
    entry[DD_PLAY_TARGET_FX] = native_target;
    entry[DD_PLAY_SKILL_FX] = native_skill_fx;
    entry[DD_GET_BATTLE_TIMELINE] = new_timeline;
    entry[DD_START_SKILL_ZOOM] = native_zoom;
    entry[DD_START_TELEPORT_ZOOM] = native_teleport;
    entry[DD_PERFORM_FRIENDLY_SKILL_PRESENTATION] = native_friendly;
    entry[DD_PLAY_FRIENDLY_ATTACK_FX] = native_attack;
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
    check_abomination();
    check_flagellant();
    check_offsets();
    check_houndmaster();
    check_antiquarian();
    check_leper();
    check_riposte();
    check_act_out();
    check_inherited_combat();
    unload_campaign(&queue);
    TlsFree(mount_scope);
    TlsFree(act_out_performer);
    TlsFree(init_actor);
    DeleteCriticalSection(&lock);
    puts("combat skills PASS");
    return 0;
}
