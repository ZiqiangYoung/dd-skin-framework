#include "skin_internal.h"

void *ui_node(uint32_t hash)
{
    void *head = GLOBAL(DD_HERO_UI_ASSETS_MAP);
    void *node = head ? PTR(head, DD_ABI_UI_NODE_PARENT) : NULL;
    while (node && !FIELD(node, DD_ABI_UI_NODE_IS_NIL, uint8_t)) {
        uint32_t key = FIELD(node, DD_ABI_UI_NODE_KEY, uint32_t);
        if (key == hash)
            return node;
        node = PTR(node, hash < key ? DD_ABI_UI_NODE_LEFT : DD_ABI_UI_NODE_RIGHT);
    }
    return NULL;
}

void restore_previews(ClassSkinTable *retired)
{
    // HeroUIAssets::Unload will enqueue the idle it finds. Undo only live
    // writes still owned by this campaign, before destroying any previews.
    for (ClassSkinTable *c = retired; c; c = c->next) {
        if (c->node && c->original_idle && ui_node(c->hash) == c->node &&
            PTR(c->node, DD_ABI_UI_NODE_IDLE) == c->installed_idle)
            PTR(c->node, DD_ABI_UI_NODE_IDLE) = c->original_idle;
    }
    for (ClassSkinTable *c = retired; c; c = c->next) {
        for (pack_cache *s = c->skins; s; s = s->next) {
            if (s->preview && s->preview != c->original_idle)
                GAME(DD_DESTROY)(storage[DD_SPINE_SPRITE_DESTROY_QUEUE], &s->preview);
        }
    }
}

static void base_palette_dir(char path[STOCK_DIR_CAP], const ClassSkinTable *c, size_t index)
{
    if (index < c->base_count)
        copy_path(path, STOCK_DIR_CAP, c->slots[index].palette.path, "anim/");
    else
        path[0] = '\0';
}

void update_preview(void *panel, void *hero)
{
    if (!mounted) {
        GAME(DD_UPDATE_PREVIEW)(panel, hero);
        return;
    }
    void *object = actor_class(hero);
    EnterCriticalSection(&lock);
    ClassSkinTable *c = registered_class(object);
    if (!c) {
        LeaveCriticalSection(&lock);
        GAME(DD_UPDATE_PREVIEW)(panel, hero);
        return;
    }
    void *node = ui_node(c->hash);
    if (!node || !PTR(node, DD_ABI_UI_NODE_IDLE)) {
        report("missing UI assets", TEXT_AT(object, DD_ABI_CLASS_ID), "", SIZE_MAX);
        LeaveCriticalSection(&lock);
        return;
    }
    void **idle = &PTR(node, DD_ABI_UI_NODE_IDLE);
    if (c->node != node || *idle != c->installed_idle) {
        // HeroUIAssets::Load may have published a new stock sprite.
        for (pack_cache *it = c->skins; it; it = it->next) {
            if (it->preview == c->installed_idle)
                it->preview = NULL;
        }
        c->node = node;
        c->original_idle = *idle;
    }
    int32_t index = FIELD(hero, DD_ABI_ACTOR_PALETTE, int32_t);
    bool valid = checked_palette(c, index) == index;
    pack_cache *s = valid ? lookup(c, index) : NULL;
    if (s && !ensure_pack_loaded(object, s))
        s = NULL;
    if (s && s->idle_handle && !s->preview) {
        // Match the panel idle orientation used by HeroUIAssets::Load.
        s->preview = GAME(DD_CREATE_SINGLE)(s->idle_handle, /* flip_y */ false);
        if (s->preview && !GAME(DD_SET_ANIMATION)(s->preview, "idle", /* loop */ true,
                                                /* restart */ false))
            destroy_sprite(&s->preview);
        if (!s->preview)
            report("idle creation failed", s->pack->pack_name, "", SIZE_MAX);
    }
    if (s && (s->preview || !anim_owner(s))) {
        *idle = s->preview ? s->preview : c->original_idle;
        GAME(DD_SET_OVERRIDE_DIR)(*idle, c->slots[index].anim_tex_dir);
    } else {
        *idle = c->original_idle;
        if (valid && (index < 0 || (size_t)index < c->base_count))
            GAME(DD_UPDATE_PREVIEW)(panel, hero);
        else {
            char path[STOCK_DIR_CAP];
            base_palette_dir(path, c, 0);
            GAME(DD_SET_OVERRIDE_DIR)(*idle, path[0] ? path : NULL);
        }
    }
    c->installed_idle = *idle;
    if (verbose)
        report("preview", s ? s->pack->pack_name : "vanilla", "index=", (uint32_t)index);
    LeaveCriticalSection(&lock);
}

// Both native setup calls load one skeleton and then set its texture directory.
// Only pack-owned strings and the stack-local stock path survive the lock.
typedef struct {
    enum { SETUP_DEAD, SETUP_PRISONER } kind;
    int32_t dead_index;
    const char *skel_path, *override_dir;
    bool skel_done, use_override;
    char stock_dir[STOCK_DIR_CAP];
} setup_scope;

void setup_dead_hero(void *hero_data, uint32_t roster_guid, uint8_t palette_char)
{
    setup_scope *previous = mounted ? TlsGetValue(sprite_setup) : NULL;
    bool scoped = mounted && palette_char >= 'A';
    if (!scoped && !previous) {
        GAME(DD_SETUP_DEAD_HERO)(hero_data, roster_guid, palette_char);
        return;
    }
    setup_scope scope = {.kind = SETUP_DEAD, .dead_index = (int32_t)(palette_char - 'A')};
    // A nested stock setup must not consume its caller's pending override.
    TlsSetValue(sprite_setup, scoped ? &scope : NULL);
    GAME(DD_SETUP_DEAD_HERO)(hero_data, roster_guid, palette_char);
    TlsSetValue(sprite_setup, previous);
}

static void call_prisoner_setup(void *prisoner_prop, void *hero, setup_scope *scope)
{
    setup_scope *previous = mounted ? TlsGetValue(sprite_setup) : NULL;
    if (!scope && !previous) {
        GAME(DD_SETUP_PRISONER)(prisoner_prop, hero);
        return;
    }
    TlsSetValue(sprite_setup, scope);
    GAME(DD_SETUP_PRISONER)(prisoner_prop, hero);
    TlsSetValue(sprite_setup, previous);
}

void setup_prisoner(void *prisoner_prop, void *hero)
{
    if (!mounted || !hero) {
        call_prisoner_setup(prisoner_prop, hero, NULL);
        return;
    }
    void *object = actor_class(hero);
    int32_t index = FIELD(hero, DD_ABI_ACTOR_PALETTE, int32_t);
    EnterCriticalSection(&lock);
    ClassSkinTable *c = registered_class(object);
    if (!c) {
        LeaveCriticalSection(&lock);
        call_prisoner_setup(prisoner_prop, hero, NULL);
        return;
    }
    pack_cache *s = lookup(c, index);
    int32_t safe = checked_palette(c, s && s->failed ? c->fallback_palette : index);
    if (safe != index) {
        // SetupHero indexes every nonnegative palette without a bounds check.
        LeaveCriticalSection(&lock);
        FIELD(hero, DD_ABI_ACTOR_PALETTE, int32_t) = safe;
        call_prisoner_setup(prisoner_prop, hero, NULL);
        FIELD(hero, DD_ABI_ACTOR_PALETTE, int32_t) = index;
        return;
    }
    if (!s) {
        LeaveCriticalSection(&lock);
        call_prisoner_setup(prisoner_prop, hero, NULL);
        return;
    }
    setup_scope scope = {
        .kind = SETUP_PRISONER,
        .skel_path = anim_owner(s) ? s->pack->idle_skel : NULL,
        .override_dir = c->slots[index].anim_tex_dir
    };
    if (scope.skel_path)
        base_palette_dir(scope.stock_dir, c, 0);
    LeaveCriticalSection(&lock);
    call_prisoner_setup(prisoner_prop, hero, &scope);
}

static const char *after_prefix(const char *path, const char *prefix)
{
    if (!path)
        return NULL;
    while (*prefix) {
        if (*path++ != *prefix++)
            return NULL;
    }
    return path;
}

// Both copies of the ID must match byte for byte, including case.
static bool setup_skel_id(const char *path, const char *suffix, char id[DD_ABI_RESOURCE_CAP])
{
    const char *start = after_prefix(path, "heroes/");
    if (!start)
        return false;
    size_t n = 0;
    while (start[n] && start[n] != '/') {
        if (start[n] == '\\' || n == DD_ABI_RESOURCE_CAP - 1)
            return false;
        id[n] = start[n];
        ++n;
    }
    id[n] = '\0';
    const char *file = after_prefix(start + n, "/anim/");
    return n && equal(after_prefix(file, id), suffix);
}

handle *get_spine_data(handle *out, const char *path, uint8_t textures, void *callback)
{
    setup_scope *scope = mounted ? TlsGetValue(sprite_setup) : NULL;
    if (!scope || scope->skel_done)
        return GAME(DD_GET_SPINE_DATA)(out, path, textures, callback);

    bool dead = scope->kind == SETUP_DEAD;
    char id[DD_ABI_RESOURCE_CAP];
    if (!setup_skel_id(path, dead ? ".sprite.dead.skel" : ".sprite.idle.skel", id))
        return GAME(DD_GET_SPINE_DATA)(out, path, textures, callback);
    scope->skel_done = true;
    if (dead) {
        EnterCriticalSection(&lock);
        ClassSkinTable *c = registered_base_class(id);
        if (!c) {
            LeaveCriticalSection(&lock);
            return GAME(DD_GET_SPINE_DATA)(out, path, textures, callback);
        }
        if ((size_t)scope->dead_index < c->base_count) {
            // Filtering vanilla B-D can leave non-contiguous base letters.
            base_palette_dir(scope->stock_dir, c, (size_t)scope->dead_index);
        } else {
            pack_cache *s = lookup(c, scope->dead_index);
            if (s && !s->failed) {
                scope->skel_path = s->pack->dead_skel;
                if (!anim_owner(s) || scope->skel_path)
                    scope->override_dir = c->slots[scope->dead_index].anim_tex_dir;
            }
            // Missing, disabled and out-of-range slots must not use a directory
            // reconstructed from the saved palette letter.
            if (scope->skel_path || !scope->override_dir)
                base_palette_dir(scope->stock_dir, c, 0);
        }
        LeaveCriticalSection(&lock);
    }

    if (scope->skel_path) {
        // Pack textures live in the selected slot. GAME calls the trampoline.
        handle *ret = GAME(DD_GET_SPINE_DATA)(out, scope->skel_path, /* textures */ false, callback);
        if (skeleton(ret)) {
            scope->use_override = true;
            return ret;
        }
        release_handle(ret);
        report("invalid Spine resource", scope->skel_path, "falling back to stock", SIZE_MAX);
        scope->override_dir = NULL;
    }
    // Inherited skeletons keep the exact slot directory, including its case.
    if (!scope->override_dir && scope->stock_dir[0])
        scope->override_dir = scope->stock_dir;
    scope->use_override = true;
    return GAME(DD_GET_SPINE_DATA)(out, path, textures, callback);
}

void set_override_dir(void *sprite, const char *dir)
{
    setup_scope *scope = mounted ? TlsGetValue(sprite_setup) : NULL;
    if (scope && scope->use_override) {
        scope->use_override = false;
        dir = scope->override_dir;
    }
    GAME(DD_SET_OVERRIDE_DIR)(sprite, dir);
}
