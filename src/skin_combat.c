#include "skin_internal.h"

// A corpse conversion changes the class and FX sprite while retaining the
// old animation sprite. Only route resources for the currently registered class.
static pack_cache *actor_skin(void *actor, void **class_out)
{
    void *anim = PTR(actor, DD_ABI_ACTOR_ANIM);
    if (!anim)
        return NULL;
    void *object = actor_class(actor);
    ClassSkinTable *c = registered_class(object);
    pack_cache *s = lookup(c, FIELD(actor, DD_ABI_ACTOR_PALETTE, int32_t));
    if (!s || s->failed || owner(anim) != anim_owner(s))
        return NULL;
    if (class_out)
        *class_out = object;
    return s;
}

static const dd_art_skill *skill_override(pack_cache *s, const void *skill)
{
    if (!s || !s->pack->has_art || !skill)
        return NULL;
    // The skill parser marks type "move" at +3ac. The riposte_skill: branch
    // sets +3ad on creation. Both flags survive the game's skill copies.
    dd_art_skill_kind kind = FIELD(skill, DD_ABI_SKILL_IS_RIPOSTE, uint8_t) ? DD_ART_RIPOSTE :
                             FIELD(skill, DD_ABI_SKILL_IS_MOVE, uint8_t) ? DD_ART_MOVE :
                             DD_ART_COMBAT;
    return dd_art_find_skill_of_kind(s->pack->art, TEXT_AT(skill, DD_ABI_SKILL_ID), kind);
}

// The battle and its queued callbacks retain the original skill pointer.
// Only the synchronous presentation reads see the two replacement pairs.
typedef struct {
    void *address;
    float original[4];
} skill_offsets;

static skill_offsets override_skill_offsets(void *performer, const void *skill)
{
    skill_offsets saved = {0};
    if (!mounted || !performer || !skill)
        return saved;

    EnterCriticalSection(&lock);
    pack_cache *s = actor_skin(performer, NULL);
    const dd_art_skill *art = skill_override(s, skill);
    if (!art) {
        LeaveCriticalSection(&lock);
        return saved;
    }
    // Omitted pairs on an existing record intentionally reset to zero.
    const float replacement[] = {
        art->area_pos_offset[0], art->area_pos_offset[1],
        art->target_area_pos_offset[0], art->target_area_pos_offset[1]
    };
    LeaveCriticalSection(&lock);

    saved.address = AT(skill, DD_ABI_SKILL_AREA_POS_OFFSET);
    __builtin_memcpy(saved.original, saved.address, sizeof(saved.original));
    __builtin_memcpy(saved.address, replacement, sizeof(replacement));
    return saved;
}

static void restore_skill_offsets(const skill_offsets *saved)
{
    if (saved->address)
        __builtin_memcpy(saved->address, saved->original, sizeof(saved->original));
}

void start_teleport_zoom(void *battle, void *performer, const void *skill, const void *targets)
{
    skill_offsets saved = override_skill_offsets(performer, skill);
    GAME(DD_START_TELEPORT_ZOOM)(battle, performer, skill, targets);
    restore_skill_offsets(&saved);
}

void start_skill_zoom(void *battle, void *performer, const void *skill, const void *targets)
{
    skill_offsets saved = override_skill_offsets(performer, skill);
    GAME(DD_START_SKILL_ZOOM)(battle, performer, skill, targets);
    restore_skill_offsets(&saved);
}

void perform_friendly_skill_presentation(void *battle, void *timeline, void *performer,
                                         const void *skill, void *targets, const void *callback,
                                         uint8_t zoom, uint8_t battle_active)
{
    skill_offsets saved = override_skill_offsets(performer, skill);
    GAME(DD_PERFORM_FRIENDLY_SKILL_PRESENTATION)(battle, timeline, performer, skill, targets,
                                                  callback, zoom, battle_active);
    restore_skill_offsets(&saved);
}

static const dd_skin_art_table *act_out_override(const pack_cache *s)
{
    return s->pack->has_art && s->pack->art->has_act_out_display ? s->pack->art : NULL;
}

void play_friendly_attack_fx(const void *capture)
{
    if (!mounted || !capture) {
        GAME(DD_PLAY_FRIENDLY_ATTACK_FX)(capture);
        return;
    }
    void *performer = PTR(capture, DD_ABI_ACT_OUT_PERFORMER);
    void *previous = TlsGetValue(act_out_performer);
    TlsSetValue(act_out_performer, performer);
    GAME(DD_PLAY_FRIENDLY_ATTACK_FX)(capture);
    TlsSetValue(act_out_performer, previous);
}

void play_animation(void *actor, const char *name, const void *source,
                    uint8_t loop, uint8_t random_start)
{
    if (mounted) {
        EnterCriticalSection(&lock);
        void *object = NULL;
        pack_cache *s = actor_skin(actor, &object);
        const void *skill = PTR(actor, DD_ABI_ACTOR_SKILL);
        if (s && FIELD(actor, DD_ABI_ACTOR_ANIM_STATE, uint32_t) == DD_ABI_ANIM_STATE_ATTACK_FRIENDLY &&
            equal(name, TEXT_AT(object, DD_ABI_CLASS_ACT_OUT_ANIM))) {
            const dd_skin_art_table *art = act_out_override(s);
            if (art && *art->attack_friendly_anim)
                name = art->attack_friendly_anim;
        } else if (s && skill && equal(name, TEXT_AT(skill, DD_ABI_SKILL_ANIM))) {
            const dd_art_skill *art = skill_override(s, skill);
            if (art && *art->anim) {
                name = art->anim;
                if (verbose)
                    report("animation", art->id, name, SIZE_MAX);
            }
        }
        LeaveCriticalSection(&lock);
    }
    GAME(DD_PLAY_ANIMATION)(actor, name, source, loop, random_start);
}

// Stack at entry: name +28, mode +30, actor +38, bone +40, destroy +48.
// PlaySkillPresentation uses -1 for no popup. Zero is a valid popup ID.
uint32_t play_fx_on_sprite(void *manager, void *timeline, uint32_t flags, void *sprite,
                           const char *name, void *mode, void *actor, const char *bone,
                           uint8_t destroy)
{
    if (mounted && !destroy && actor && sprite == PTR(actor, DD_ABI_ACTOR_FX) &&
        equal(bone, "fxskill")) {
        EnterCriticalSection(&lock);
        void *object = NULL;
        pack_cache *s = actor_skin(actor, &object);
        bool is_act_out = TlsGetValue(act_out_performer) == actor;
        const void *skill = PTR(actor, DD_ABI_ACTOR_SKILL);
        const char *subject = NULL, *replacement = NULL;
        if (s && is_act_out && equal(name, TEXT_AT(object, DD_ABI_CLASS_ACT_OUT_FX))) {
            const dd_skin_art_table *art = act_out_override(s);
            subject = "act_out_display";
            if (art)
                replacement = art->attack_friendly_fx;
        } else if (s && !is_act_out && skill && equal(name, TEXT_AT(skill, DD_ABI_SKILL_FX))) {
            const dd_art_skill *art = skill_override(s, skill);
            subject = TEXT_AT(skill, DD_ABI_SKILL_ID);
            if (art)
                replacement = art->fx;
        }
        // NULL keeps the native name. An empty field explicitly removes the FX.
        if (replacement && !*replacement) {
            if (verbose)
                report("caster FX", subject, "removed", SIZE_MAX);
            LeaveCriticalSection(&lock);
            return UINT32_MAX;
        }
        if (subject && (replacement || fx_owner(s))) {
            void *candidate = ensure_fx_sprite(actor, object, s);
            if (candidate) {
                sprite = candidate;
                if (replacement)
                    name = replacement;
                if (verbose)
                    report("caster FX", subject, name, SIZE_MAX);
            }
        }
        LeaveCriticalSection(&lock);
    }
    return GAME(DD_PLAY_FX_ON_SPRITE)(manager, timeline, flags, sprite, name, mode, actor, bone, destroy);
}

uint32_t play_skill_fx(void *manager, void *timeline, uint32_t flags,
                       const handles *local_fx, handles *shared_fx, const char *name,
                       void *mode, void *target, const char *bone)
{
    void *performer = mounted ? TlsGetValue(act_out_performer) : NULL;
    if (performer && equal(bone, "fxchest")) {
        EnterCriticalSection(&lock);
        void *object = NULL;
        pack_cache *s = actor_skin(performer, &object);
        if (s && local_fx == (const handles *)AT(object, DD_ABI_CLASS_FX) &&
            equal(name, TEXT_AT(object, DD_ABI_CLASS_ACT_OUT_TARGCHESTFX))) {
            const dd_skin_art_table *art = act_out_override(s);
            if (art && !*art->attack_friendly_targchestfx) {
                LeaveCriticalSection(&lock);
                return UINT32_MAX;
            }
            if ((art || fx_owner(s)) && ensure_pack_loaded(object, s)) {
                uint32_t id = GAME(DD_PLAY_SKILL_FX)(manager, timeline, flags, local_fx_handles(object, s),
                                                     shared_fx, art ? art->attack_friendly_targchestfx : name,
                                                     mode, target, bone);
                LeaveCriticalSection(&lock);
                return id;
            }
        }
        LeaveCriticalSection(&lock);
    }
    return GAME(DD_PLAY_SKILL_FX)(manager, timeline, flags, local_fx, shared_fx, name, mode, target, bone);
}

void *performer_mode(void *object, void *performer)
{
    uint32_t id = FIELD(performer, DD_ABI_ACTOR_MODE, uint32_t);
    uint8_t *p = PTR(object, DD_ABI_CLASS_MODES),
            *end = PTR(object, DD_ABI_CLASS_MODES + DD_ABI_VECTOR_END);
    for (; p != end; p += DD_ABI_MODE_SIZE) {
        if (FIELD(p, DD_ABI_MODE_ID, uint32_t) == id)
            return p;
    }
    return NULL;
}

// RCX is spilled but otherwise unused. RDX/R8/R9 are performer/target/skill,
// and [entry RSP+0x28] is the hit byte. Preserve all five on the stock path.
void play_target_fx(void *context, void *performer, void *target,
                    const void *skill, uint8_t hit)
{
    if (mounted && performer && skill) {
        EnterCriticalSection(&lock);
        void *object = NULL;
        pack_cache *s = actor_skin(performer, &object);
        const dd_art_skill *art = skill_override(s, skill);
        if ((art || fx_owner(s)) && ensure_pack_loaded(object, s)) {
            void *mode = performer_mode(object, performer);
            // Without an art record, use the stock names but still search pack FX first.
            // Empty fields on an existing record are intentional removals.
            const char *names[] = {
                art ? (hit ? art->targfx : art->misstargfx)
                    : TEXT_AT(skill, hit ? DD_ABI_SKILL_TARGET : DD_ABI_SKILL_MISS),
                art ? (hit ? art->targchestfx : art->misstargchestfx)
                    : TEXT_AT(skill, hit ? DD_ABI_SKILL_TARGET_CHEST : DD_ABI_SKILL_MISS_CHEST),
                art ? (hit ? art->targheadfx : art->misstargheadfx)
                    : TEXT_AT(skill, hit ? DD_ABI_SKILL_TARGET_HEAD : DD_ABI_SKILL_MISS_HEAD)
            };
            static const char *const bones[] = {"fxskill", "fxchest", "fxhead"};
            for (unsigned i = 0; i < ARRAYSIZE(names); ++i) {
                if (!*names[i])
                    continue;
                if (verbose)
                    report(bones[i], TEXT_AT(skill, DD_ABI_SKILL_ID), names[i], SIZE_MAX);
                // The helper allocates and registers a new timeline per effect.
                void *timeline = GAME(DD_GET_BATTLE_TIMELINE)();
                // Match PlayTargetFx's zero flags for each target bone.
                GAME(DD_PLAY_SKILL_FX)(GLOBAL(DD_FX_MANAGER), timeline, /* flags */ 0,
                                       local_fx_handles(object, s),
                                       (handles *)AT(object, DD_ABI_CLASS_SHARED), names[i],
                                       mode, target, bones[i]);
            }
            LeaveCriticalSection(&lock);
            return; // An empty override intentionally suppresses all stock FX.
        }
        LeaveCriticalSection(&lock);
    }
    GAME(DD_PLAY_TARGET_FX)(context, performer, target, skill, hit);
}
