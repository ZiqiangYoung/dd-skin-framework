#include "skin_internal.h"

static void refresh_animation(void *actor)
{
    // Hero's +0x40 reads state +0xac8, selects the current action (including
    // skill +0x9c) and calls PlayAnimation. InitSpineSprites does this itself.
    typedef void (*refresh)(void *);
    ((refresh)PTR(*(void **)actor, DD_ABI_VT_REFRESH_ANIMATION))(actor);
}

// Keep the native animation alive until the matching FX have been committed.
// A nested Hero init has its own stack frame and restores the previous one.
typedef struct {
    void *actor, *native_anim;
} sprite_init;

static sprite_init *initializing_actor(void *actor)
{
    sprite_init *init = TlsGetValue(init_actor);
    return init && init->actor == actor ? init : NULL;
}

size_t handle_count(const handles *v)
{
    return ((uintptr_t)v->end - (uintptr_t)v->begin) / sizeof(handle);
}

bool same_handle(const handle *a, const handle *b)
{
    return a->index == b->index && a->generation == b->generation;
}

static handle *allocate_handles(size_t count)
{
    handle *items = allocate(count, sizeof(*items));
    if (items) {
        for (size_t i = 0; i < count; ++i)
            items[i] = (handle){0, -1, NULL};
    }
    return items;
}

void *skeleton(handle *h)
{
    void *data = GAME(DD_RESOURCE_HANDLE_GET)(h);
    // The sprite constructor needs both spSkeletonData and spAnimationStateData.
    return data && PTR(data, DD_ABI_SPINE_ANIMATION_STATE_DATA)
               ? PTR(data, DD_ABI_SPINE_SKELETON_DATA) : NULL;
}

static bool load_handle(handle *h, const char *path, uint8_t textures)
{
    uint64_t empty_function[DD_ABI_FUNCTION_SIZE / sizeof(uint64_t)] = {0};
    GAME(DD_GET_SPINE_DATA)(h, path, textures, empty_function);
    if (skeleton(h))
        return true;
    report("invalid Spine resource", path, "", SIZE_MAX);
    return false;
}

void release_handle(handle *h)
{
    if (h->index >= 0 && h->generation >= 0 && GLOBAL(DD_RESOURCE_MANAGER))
        GAME(DD_RESOURCE_HANDLE_RELEASE)(GLOBAL(DD_RESOURCE_MANAGER), h);
}

static bool load_assets(pack_cache *s)
{
    const dd_skin_pack *p = s->pack;
    handle *anim = p->anim_count ? allocate_handles(p->anim_count) : NULL;
    handle *fx = p->fx_count ? allocate_handles(p->fx_count) : NULL;
    size_t a = 0, f = 0;
    if ((p->anim_count && !anim) || (p->fx_count && !fx))
        goto fail;
    while (a < p->anim_count) {
        const char *path = p->anim[a].skel_path;
        handle *h = &anim[a++];
        if (!load_handle(h, path, /* textures */ false))
            goto fail;
        if (equal(path, p->idle_skel))
            s->idle_handle = h;
    }
    while (f < p->fx_count) {
        const char *path = p->fx[f].skel_path;
        if (!load_handle(&fx[f++], path, /* textures */ true))
            goto fail;
    }
    if (a)
        s->anim_handles = (handles){anim, anim + a, anim + a};
    if (f)
        s->merged_fx_handles = (handles){fx, fx + f, fx + f};
    s->loaded = true;
    return true;

fail:
    while (a)
        release_handle(&anim[--a]);
    while (f)
        release_handle(&fx[--f]);
    release(anim);
    release(fx);
    s->idle_handle = NULL;
    s->failed = true;
    report("pack disabled", p->pack_name, p->class_id, SIZE_MAX);
    return false;
}

// The native sprite constructor dereferences the result of Handle::Get.
// Check the full vector before borrowing class animations or FX.
static bool valid_class_handles(handles *base, const char *id)
{
    for (size_t i = 0; i < handle_count(base); ++i) {
        if (!skeleton(&base->begin[i])) {
            report("invalid class resource", id, "handle=", i);
            return false;
        }
    }
    return true;
}

// A preview can precede AcquireSpineAssets. The game also clears its class
// vectors at the end of a raid. Never retain a stale borrowed resource pointer
// across that boundary, even if the vector reused its allocation.
static bool merge_class_fx(pack_cache *s, handles *base)
{
    handles *merged = &s->merged_fx_handles;
    size_t own = s->pack->fx_count, count = handle_count(base);
    size_t total = own + count;
    if (total != handle_count(merged)) {
        handle *items = allocate_handles(total);
        if (!items) {
            report("FX allocation failed", s->pack->pack_name, "", SIZE_MAX);
            return false;
        }
        for (size_t i = 0; i < own; ++i)
            items[i] = merged->begin[i];
        release(merged->begin); // Transfer owned handles, discard only borrowed copies.
        handle *end = items + total;
        *merged = (handles){items, end, end};
        s->shared_ready = false;
    }
    for (size_t i = 0; i < count; ++i) {
        handle *h = &merged->begin[own + i];
        if (!same_handle(h, &base->begin[i]) || h->resource != base->begin[i].resource)
            s->shared_ready = false;
        *h = base->begin[i];
    }
    return true;
}

bool has_fx(const handles *v, const char *name)
{
    for (handle *h = v->begin; h != v->end; ++h) {
        void *data = skeleton(h);
        if (data && GAME(DD_FIND_ANIMATION)(data, name))
            return true;
    }
    return false;
}

static bool ensure_fx(void *object, pack_cache *s, handles *shared, const char *name)
{
    if (!*name || has_fx(local_fx_handles(object, s), name) || has_fx(shared, name))
        return true;
    GAME(DD_ENSURE_FX_LOADED)(object, name);
    if (!has_fx(shared, name)) {
        report("shared FX unavailable", s->pack->pack_name, name, SIZE_MAX);
        return false;
    }
    if (verbose)
        report("shared FX", s->pack->pack_name, name, SIZE_MAX);
    return true;
}

static void ensure_shared_fx(void *object, pack_cache *s)
{
    // Before the first raid, class targets cannot yet be distinguished from globals.
    directories *paths = (directories *)AT(object, DD_ABI_CLASS_FX_PATHS);
    if (paths->begin != paths->end && !handle_count((handles *)AT(object, DD_ABI_CLASS_FX))) {
        s->shared_ready = false;
        return;
    }
    const dd_skin_art_table *art = s->pack->art;
    handles *shared = (handles *)AT(object, DD_ABI_CLASS_SHARED);
    size_t count = handle_count(shared);
    if (s->shared_ready && count >= s->shared_count &&
        (!s->shared_count || same_handle(&s->shared_last, &shared->begin[s->shared_count - 1])))
        return;
    s->shared_ready = false;

    // Match the six target fields in the native skill loader (Steam RVA 487ce0).
    bool ready = true;
    for (size_t i = 0; i < art->skill_count; ++i) {
        const dd_art_skill *skill = &art->skills[i];
        const char *names[] = {
            skill->targfx, skill->targchestfx, skill->targheadfx,
            skill->misstargfx, skill->misstargchestfx, skill->misstargheadfx
        };
        for (unsigned j = 0; j < ARRAYSIZE(names); ++j) {
            if (!ensure_fx(object, s, shared, names[j]))
                ready = false;
        }
    }
    if (art->has_act_out_display && *art->attack_friendly_targchestfx &&
        !ensure_fx(object, s, shared, art->attack_friendly_targchestfx))
        ready = false;
    if (!ready)
        return;
    s->shared_count = handle_count(shared);
    if (s->shared_count)
        s->shared_last = shared->end[-1];
    s->shared_ready = true;
}

bool ensure_pack_loaded(void *object, pack_cache *s)
{
    if (s->failed || (!s->loaded && !load_assets(s)))
        return false;
    if (!fx_owner(s) && !s->pack->has_art)
        return true;
    handles *base = (handles *)AT(object, DD_ABI_CLASS_FX);
    if (!valid_class_handles(base, s->pack->class_id) || (fx_owner(s) && !merge_class_fx(s, base)))
        return false;
    if (s->pack->has_art)
        ensure_shared_fx(object, s);
    return true;
}

void release_skins(ClassSkinTable *c)
{
    while (c->skins) {
        pack_cache *s = c->skins;
        c->skins = s->next;
        for (handle *h = s->anim_handles.begin; h != s->anim_handles.end; ++h)
            release_handle(h);
        // Only the prefix is ours. The suffix belongs to ActorClass.
        if (s->merged_fx_handles.begin) {
            for (size_t i = 0; i < s->pack->fx_count; ++i)
                release_handle(&s->merged_fx_handles.begin[i]);
        }
        release(s->anim_handles.begin);
        release(s->merged_fx_handles.begin);
        release(s);
    }
}

// Actor copies may share sprite pointers, and the game also destroys sprites
// outside these hooks. Key by live sprite, checking the handle in its first
// 0x30-byte part to reject a recycled address. Never inspect a retired pointer.
typedef struct binding {
    struct binding *next;
    void *sprite;
    pack_cache *skin;
    handle first;
} binding;

binding *bindings;

void clear_bindings(void)
{
    while (bindings) {
        binding *b = bindings;
        bindings = b->next;
        release(b);
    }
}

static void forget(void *sprite)
{
    if (!sprite)
        return;
    binding **link = &bindings;
    while (*link) {
        binding *b = *link;
        if (b->sprite == sprite) {
            *link = b->next;
            release(b);
            return;
        }
        link = &b->next;
    }
}

pack_cache *owner(void *sprite)
{
    if (!sprite)
        return NULL;
    for (binding *b = bindings; b; b = b->next) {
        if (b->sprite != sprite)
            continue;
        const handle *first = PTR(sprite, DD_ABI_SPRITE_PARTS);
        if (first && same_handle(first, &b->first))
            return b->skin;
        forget(sprite);
        break;
    }
    return NULL;
}

void destroy_sprite(void **slot)
{
    if (*slot) {
        forget(*slot);
        // This global is the queue itself (LEA RCX), unlike the managers.
        GAME(DD_DESTROY)(storage[DD_SPINE_SPRITE_DESTROY_QUEUE], slot);
        *slot = NULL;
    }
}

static void *build_sprite(handles *v, pack_cache *skin)
{
    if (v->begin == v->end)
        return NULL;
    // Match the second argument used by Actor::InitSpineSprites.
    void *sprite = GAME(DD_CREATE_VECTOR)(v, false);
    if (!sprite)
        return NULL;
    forget(sprite);
    if (skin) {
        const handle *first = PTR(sprite, DD_ABI_SPRITE_PARTS);
        if (!first || !same_handle(first, v->begin)) {
            destroy_sprite(&sprite);
            return NULL;
        }
        binding *b = allocate(1, sizeof(*b));
        if (!b) {
            destroy_sprite(&sprite);
            return NULL;
        }
        b->sprite = sprite;
        b->skin = skin;
        b->first = *v->begin;
        b->next = bindings;
        bindings = b;
    }
    return sprite;
}

// TryEmplace (Steam 259c00, NoSteam 257960) uses a circular list at
// map+8. Walk it read-only so a missing event never mutates the old sprite.
const void *step_slot(void *sprite, void *actor, uint32_t key)
{
    void *head = PTR(sprite, DD_ABI_SPRITE_EVENTS + DD_ABI_EVENT_MAP_HEAD);
    if (!head)
        return NULL;
    for (void *node = PTR(head, DD_ABI_EVENT_NODE_NEXT); node && node != head;
         node = PTR(node, DD_ABI_EVENT_NODE_NEXT)) {
        if (FIELD(node, DD_ABI_EVENT_NODE_KEY, uint32_t) != key)
            continue;
        uint8_t *slot = PTR(node, DD_ABI_EVENT_NODE_CALLBACKS);
        uint8_t *end = PTR(node, DD_ABI_EVENT_NODE_CALLBACKS + DD_ABI_VECTOR_END);
        for (; slot != end; slot += DD_ABI_FUNCTION_SIZE) {
            if (PTR(slot, DD_ABI_STEP_VPTR) == storage[DD_HERO_STEP_VTABLE] &&
                PTR(slot, DD_ABI_STEP_ACTOR) == actor && PTR(slot, DD_ABI_FUNCTION_IMPL) == slot)
                return slot;
        }
        break;
    }
    return NULL;
}

static bool clone_step(void *actor, void *sprite)
{
    void *old = PTR(actor, DD_ABI_ACTOR_ANIM);
    if (!old)
        return true;
    uint32_t key = *(const uint32_t *)storage[DD_HERO_STEP_HASH];
    const void *slot = step_slot(old, actor, key);
    if (!slot)
        return true;
    if (FIELD(sprite, DD_ABI_SPRITE_CLEAR_CALLBACKS, uint8_t))
        return false;
    dd_spine_event_result result = {0};
    GAME(DD_SPINE_EVENT_TRY_EMPLACE)(AT(sprite, DD_ABI_SPRITE_EVENTS), &result, &key);
    void *node = result.node;
    if (!result.inserted || !node)
        return false;
    void *callbacks = AT(node, DD_ABI_EVENT_NODE_CALLBACKS);
    if (PTR(callbacks, DD_ABI_VECTOR_BEGIN) || PTR(callbacks, DD_ABI_VECTOR_END) ||
        PTR(callbacks, DD_ABI_VECTOR_CAP))
        return false;
    // Clone the inline function while it is live. Its Hero* capture reuses
    // the event at Hero+1430 created once by native init.
    return GAME(DD_SPINE_CALLBACK_REALLOCATE)(callbacks, NULL, slot) != NULL;
}

// Prepare both sprites before retiring either old pointer. An allocation failure
// leaves the live actor, its palette and the engine's pending FX untouched.
static bool rebuild(void *actor, void *object, pack_cache *s, bool anim, bool fx)
{
    pack_cache *anim_skin = anim_owner(s), *fx_skin = fx_owner(s);
    handles *a = anim_skin ? &anim_skin->anim_handles : (handles *)AT(object, DD_ABI_CLASS_ANIM);
    handles *f = local_fx_handles(object, s);
    void *new_anim = NULL, *new_fx = NULL;
    if (fx && !fx_skin && !valid_class_handles(f, TEXT_AT(object, DD_ABI_CLASS_ID)))
        goto fail;
    if (anim && !anim_skin && !valid_class_handles(a, TEXT_AT(object, DD_ABI_CLASS_ID)))
        goto fail;
    if (anim && !(new_anim = build_sprite(a, anim_skin)))
        goto fail;
    if (fx && f->begin != f->end && !(new_fx = build_sprite(f, fx_skin)))
        goto fail;
    if (anim) {
        sprite_init *init = initializing_actor(actor);
        if (!init && !clone_step(actor, new_anim))
            goto fail;
        if (init && !init->native_anim)
            init->native_anim = PTR(actor, DD_ABI_ACTOR_ANIM);
        else
            destroy_sprite(&PTR(actor, DD_ABI_ACTOR_ANIM));
        PTR(actor, DD_ABI_ACTOR_ANIM) = new_anim;
    }
    if (fx) {
        destroy_sprite(&PTR(actor, DD_ABI_ACTOR_FX));
        PTR(actor, DD_ABI_ACTOR_FX) = new_fx;
    }
    if (verbose)
        report(anim ? "rebuilt skeleton" : "rebuilt FX", TEXT_AT(object, DD_ABI_CLASS_ID),
               s ? s->pack->pack_name : "vanilla", SIZE_MAX);
    return true;
fail:
    destroy_sprite(&new_anim);
    destroy_sprite(&new_fx);
    report("sprite creation failed", TEXT_AT(object, DD_ABI_CLASS_ID),
           s ? s->pack->pack_name : "vanilla", SIZE_MAX);
    return false;
}

// Native init and later FX-only resets both install class FX independently
// of the selected palette. Keep the current sprite on a failed replacement.
void *ensure_fx_sprite(void *actor, void *object, pack_cache *s)
{
    void *sprite = PTR(actor, DD_ABI_ACTOR_FX);
    if (owner(sprite) == fx_owner(s))
        return sprite;
    if (!ensure_pack_loaded(object, s) || !handle_count(local_fx_handles(object, s)) ||
        !rebuild(actor, object, s, false, true))
        return NULL;
    return PTR(actor, DD_ABI_ACTOR_FX);
}

void set_palette(void *actor, int32_t index)
{
    if (!mounted) {
        GAME(DD_SET_PALETTE)(actor, index);
        return;
    }
    if (!PTR(actor, DD_ABI_ACTOR_ANIM)) {
        FIELD(actor, DD_ABI_ACTOR_PALETTE, int32_t) = index;
        return;
    }

    void *object = actor_class(actor);
    EnterCriticalSection(&lock);
    ClassSkinTable *c = registered_class(object);
    if (!c) {
        LeaveCriticalSection(&lock);
        GAME(DD_SET_PALETTE)(actor, index);
        return;
    }
    bool initializing = initializing_actor(actor) != NULL;
    if (initializing)
        forget(PTR(actor, DD_ABI_ACTOR_ANIM)); // Just written by the native constructor.
    index = checked_palette(c, index);
    pack_cache *s = lookup(c, index);
    if (s && !ensure_pack_loaded(object, s)) {
        s = NULL;
        index = c->fallback_palette;
    }
    bool swap = owner(PTR(actor, DD_ABI_ACTOR_ANIM)) != anim_owner(s);
    bool fx = !initializing && owner(PTR(actor, DD_ABI_ACTOR_FX)) != fx_owner(s);
    if ((swap || fx) && !rebuild(actor, object, s, swap, fx)) {
        if (initializing)
            GAME(DD_SET_PALETTE)(actor, c->fallback_palette);
        LeaveCriticalSection(&lock);
        return;
    }
    if (s) {
        GAME(DD_SET_OVERRIDE_DIR)(PTR(actor, DD_ABI_ACTOR_ANIM), c->slots[index].anim_tex_dir);
        FIELD(actor, DD_ABI_ACTOR_PALETTE, int32_t) = index;
    } else {
        // Native formatting of "%sanim/" also handles negative palettes (NULL).
        GAME(DD_SET_PALETTE)(actor, index);
    }
    if (verbose)
        report("palette", s ? s->pack->pack_name : "vanilla", "index=", (uint32_t)index);
    LeaveCriticalSection(&lock);
    if (swap && !initializing)
        refresh_animation(actor);
}

static void restore_init_animation(sprite_init *init, void *object, pack_cache *s)
{
    // Native init installed the step on the replacement after SetPaletteIndex.
    // A failed insertion can leave a partial event map. Retry on a fresh sprite
    // while the source callback is still live.
    void *actor = init->actor;
    if (!clone_step(actor, init->native_anim)) {
        if (rebuild(actor, object, NULL, true, false))
            return;
        report("step restore failed", s->pack->pack_name, "", SIZE_MAX);
    }
    destroy_sprite(&PTR(actor, DD_ABI_ACTOR_ANIM));
    PTR(actor, DD_ABI_ACTOR_ANIM) = init->native_anim;
    init->native_anim = NULL;
}

void init_spine_sprites(void *actor)
{
    if (!mounted) {
        GAME(DD_INIT_SPINE_SPRITES)(actor);
        return;
    }
    sprite_init init = {actor, NULL};
    void *previous = TlsGetValue(init_actor);
    TlsSetValue(init_actor, &init);
    GAME(DD_INIT_SPINE_SPRITES)(actor);
    TlsSetValue(init_actor, previous);

    // Native init assigns +0x10c8 AFTER calling SetPaletteIndex. Check the
    // actual sprite again in case another path has already replaced it.
    void *object = actor_class(actor);
    bool refresh = false;
    EnterCriticalSection(&lock);
    ClassSkinTable *c = registered_class(object);
    pack_cache *s = lookup(c, FIELD(actor, DD_ABI_ACTOR_PALETTE, int32_t));
    void *anim = PTR(actor, DD_ABI_ACTOR_ANIM);
    if (fx_owner(s) && anim && owner(anim) == anim_owner(s) && !ensure_fx_sprite(actor, object, s)) {
        report("init FX failed, restoring vanilla", s->pack->pack_name, "", SIZE_MAX);
        if (init.native_anim) {
            restore_init_animation(&init, object, s);
            refresh = true;
        }
        GAME(DD_SET_PALETTE)(actor, c->fallback_palette);
    }
    destroy_sprite(&init.native_anim);
    LeaveCriticalSection(&lock);
    if (refresh)
        refresh_animation(actor);
}
