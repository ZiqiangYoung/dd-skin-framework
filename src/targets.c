#include "targets.h"
#include "game_abi.h"

// Byte widths in the x64 signatures below. E8/E9 carry a signed rel32.
// REX-prefixed MOV/LEA forms have three bytes before disp32 (REX, opcode, ModRM).
enum {
    REL32_BRANCH_SIZE = 1 + sizeof(int32_t),
    DISP32_OFFSET = 3,
    REX_DISP32_SIZE = DISP32_OFFSET + sizeof(int32_t),
    MOV32_RIP_SIZE = 2 + sizeof(int32_t) // 8B 05 disp32 has no REX prefix.
};

static const char *const names[DD_TARGET_COUNT] = {
    [DD_LOAD_HERO_CLASS] = "HeroClassManager::LoadHeroClass",
    [DD_LOAD_RESOURCES] = "ActorClass::LoadResources",
    [DD_PARSE_ART_DARKEST] = "ActorClass::ParseArtDarkest",
    [DD_ACQUIRE_SPINE_ASSETS] = "ActorClass::AcquireSpineAssets",
    [DD_ENSURE_FX_LOADED] = "ActorClass::EnsureFxLoaded",
    [DD_BUILD_SPINE_DATA] = "SpineDataFactory::LOADINGTHREAD_Build",
    [DD_GET_SPINE_DATA] = "GetSpineData",
    [DD_GET_TEXTURE] = "GetTexture",
    [DD_CREATE_SINGLE] = "CreateSpineSprite_Single",
    [DD_CREATE_VECTOR] = "CreateSpineSprite_Vector",
    [DD_SET_OVERRIDE_DIR] = "SpineSprite::SetTextureOverrideDir",
    [DD_DESTROY] = "SpineSprite::Destroy",
    [DD_FIND_ANIMATION] = "spSkeletonData_findAnimation",
    [DD_PLAY_ANIMATION] = "Actor::PlayAnimation",
    [DD_SET_PALETTE] = "Actor::SetPaletteIndex",
    [DD_INIT_SPINE_SPRITES] = "Actor::InitSpineSprites",
    [DD_PLAY_SKILL_PRESENTATION] = "Combat::PlaySkillPresentation",
    [DD_PLAY_TARGET_FX] = "Combat::PlayTargetFx",
    [DD_PLAY_SKILL_FX] = "Combat::PlaySkillFx",
    [DD_PLAY_FRIENDLY_ATTACK_FX] = "ActOut::PlayFriendlyAttackFx",
    [DD_LOAD_HERO_UI] = "HeroUIAssets::Load",
    [DD_CYCLE_PALETTE] = "Panel_Hero::CyclePalette",
    [DD_UPDATE_PREVIEW] = "Panel_Hero::UpdateHeroPreview",
    [DD_SETUP_PRISONER] = "PrisonerCurio::SetupHero",
    [DD_SETUP_DEAD_HERO] = "RaidResults::SetupDeadHero",
    [DD_SERIALIZE_HERO] = "Hero::SerializeToJson",
    [DD_DESERIALIZE_HERO] = "Hero::DeserializeFromJson",
    [DD_VECTOR512_PUSH_BACK] = "Vector512::PushBack",
    [DD_RESOURCE_HANDLE_GET] = "ResourceHandle::Get",
    [DD_RESOURCE_HANDLE_RELEASE] = "ResourceHandle::Release",
    [DD_SET_ANIMATION] = "SpineSprite::SetAnimation",
    [DD_PLAY_FX_ON_SPRITE] = "Combat::PlayFxOnSprite",
    [DD_GET_BATTLE_TIMELINE] = "GetBattleTimeline",
    [DD_UNLOAD_CAMPAIGN] = "Darkest::UnloadCampaign",
    [DD_SPINE_EVENT_TRY_EMPLACE] = "SpineEventMap::TryEmplace",
    [DD_SPINE_CALLBACK_REALLOCATE] = "SpineCallbackVector::EmplaceReallocate",
    [DD_START_TELEPORT_ZOOM] = "Combat::StartTeleportZoom",
    [DD_START_SKILL_ZOOM] = "Combat::StartSkillZoom",
    [DD_PERFORM_FRIENDLY_SKILL_PRESENTATION] = "Combat::PerformFriendlySkillPresentationAndEffects",
    [DD_MOUNT_CAMPAIGN_MODS] = "Darkest::MountCampaignMods",
    [DD_UNMOUNT_CAMPAIGN_MODS] = "Darkest::UnmountCampaignMods",
    [DD_STORAGE_ADD_ALT_DIR] = "StorageManager::AddAlternateDirectory",
    [DD_STORAGE_FIND_FILES_ALT_DIR] = "StorageManager::FindFilesInAltDir",
    [DD_STORAGE_RESOLVE_FILE] = "StorageManager::ResolveFile",
    [DD_VFS_TREE_LOOKUP] = "VfsTree::Lookup"
};

_Static_assert(sizeof(dd_spine_event_result) == 16 && offsetof(dd_spine_event_result, inserted) == 8,
               "Win64 event map result ABI");

const char *dd_target_status_name(dd_target_status status)
{
    switch (status) {
    case DD_TARGET_OK: return "OK";
    case DD_TARGET_AMBIGUOUS: return "AMBIGUOUS";
    default: return "MISS";
    }
}

// Repeated sites in the same function count once. Never select a first or best
// match from multiple functions, or feed an ambiguous result into another rule.
static void candidate(dd_target *dst, dd_pe_function fn)
{
    if (dst->status == DD_TARGET_MISS) {
        dst->function = fn;
        dst->status = DD_TARGET_OK;
    } else if (dst->function.begin_rva != fn.begin_rva) {
        dst->function = (dd_pe_function){0};
        dst->status = DD_TARGET_AMBIGUOUS;
    }
}

// A single owner of both signatures cannot identify two distinct entries.
static void reject_alias(dd_target *a, dd_target *b)
{
    if (a->status == DD_TARGET_OK && b->status == DD_TARGET_OK &&
        a->function.begin_rva == b->function.begin_rva) {
        a->status = b->status = DD_TARGET_AMBIGUOUS;
        a->function = b->function = (dd_pe_function){0};
    }
}

static bool has(const dd_pe_image *pe, dd_pe_function fn, const char *literal)
{
    return dd_pe_string_refs(pe, fn, &literal, 1) != 0;
}

static bool calls(const dd_pe_image *pe, dd_pe_function caller, dd_pe_function callee)
{
    return callee.begin_rva && dd_pe_calls(pe, caller, callee.begin_rva);
}

// Default rule for non-leaf callees. Release has its own leaf validation.
static bool next_callee(const dd_pe_image *pe, dd_pe_function source,
                        dd_pe_branch *edge, dd_pe_function *fn)
{
    while (dd_pe_next_branch(pe, source, edge)) {
        if (dd_pe_find_function(pe, edge->target_rva, fn) && fn->begin_rva == edge->target_rva)
            return true;
    }
    return false;
}

// The friendly zoom helper also has a caller without a skill. Only
// PerformFriendlySkillPresentationAndEffects loads both pairs from R14
// (saved R9) into RBX and RDI, target first, then performer.
static void resolve_friendly_skill(const dd_pe_image *pe, dd_pe_function zoom, dd_target *dst)
{
    static const uint8_t pairs[] = {
        0x49,0x8b,0x9e, (uint8_t)DD_ABI_SKILL_TARGET_AREA_POS_OFFSET,
        DD_ABI_SKILL_TARGET_AREA_POS_OFFSET >> 8,0,0,
        0x49,0x8b,0xbe, (uint8_t)DD_ABI_SKILL_AREA_POS_OFFSET,
        DD_ABI_SKILL_AREA_POS_OFFSET >> 8,0,0
    };
    uint32_t index = 0;
    dd_pe_function caller;
    while (dd_pe_next_caller(pe, zoom.begin_rva, &index, &caller)) {
        if (dd_pe_find_aob(pe, &caller, pairs, "xxxxxxxxxxxxxx", 0))
            candidate(dst, caller);
    }
}

static void resolve_strings(const dd_pe_image *pe, dd_target *t, dd_target *state)
{
    // Batch the LEAs into one pass. Every conjunction must occur in one interval.
    enum {
        ART, INFO, ANIM_PATH, FX_PATH, CUSTOM_ANIM, HEAD_FX, BUILD, OVERRIDE,
        HERO_STEP, HERO_INDEX, POPUP, SKILL, CHEST, BLEED, GUILD, ROSTER,
        IDLE, ANIM_DIR, DEAD, DEAD_DIR, HERO_CLASS, WEAPON, INVALID_CLASS,
        UNLOAD_CORPSE, UNLOAD, UPDATE_STATE, TELEPORT_START, RIPOSTE, RANGED,
        SKILL_OFFSET_X, TARGET1_OFFSET_X, TARGET4_DRIFT, WORD_COUNT
    };
    static const char *const words[WORD_COUNT] = {
        [ART] = "heroes/%s/%s.art.darkest",
        [INFO] = "heroes/%s/%s.info.darkest",
        [ANIM_PATH] = "%s/%s/anim/",
        [FX_PATH] = "%s/%s/fx/",
        [CUSTOM_ANIM] = ".custom_target_anim",
        [HEAD_FX] = ".targheadfx",
        [BUILD] = "SpineDataFactory::LOADINGTHREAD_Build",
        [OVERRIDE] = " Actor: Unhandled Actor Anim Override Type\n",
        [HERO_STEP] = "/general/party/hero_step",
        [HERO_INDEX] = "hero_index",
        [POPUP] = "RaidDisplay::AddPopupProp: Could not add prop with animation name: '%s'\n",
        [SKILL] = "fxskill",
        [CHEST] = "fxchest",
        [BLEED] = "/general/status/bleed_dot",
        [GUILD] = "heroes/%s/%s_guild_header.png",
        [ROSTER] = "heroes/%s/%s_portrait_roster.png",
        [IDLE] = "heroes/%s/anim/%s.sprite.idle.skel",
        [ANIM_DIR] = "%sanim/",
        [DEAD] = "heroes/%s/anim/%s.sprite.dead.skel",
        [DEAD_DIR] = "heroes/%s/%s_%c/anim/",
        [HERO_CLASS] = "heroClass",
        [WEAPON] = "weapon_rank",
        [INVALID_CLASS] = "Hero: Invalid class:%s in save file\n",
        [UNLOAD_CORPSE] = "MonsterClass::UnloadCorpseAssets",
        [UNLOAD] = "Unload Campaign",
        [UPDATE_STATE] = "Darkest::UpdateStateInternal",
        [TELEPORT_START] = "teleport_start",
        [RIPOSTE] = "riposte",
        [RANGED] = "ranged",
        [SKILL_OFFSET_X] = "skill_area_pos_offset_x",
        [TARGET1_OFFSET_X] = "target1_area_pos_offset_x",
        [TARGET4_DRIFT] = "target4_drift_scalar"
    };
    _Static_assert(WORD_COUNT <= 32, "xref bitset capacity");
    dd_target friendly_zoom = {0};
    dd_pe_function fn;
    uint32_t index = 0, hits;
    while ((hits = dd_pe_next_xrefs(pe, words, WORD_COUNT, &index, &fn))) {
#define REF(word) (hits & (UINT32_C(1) << (word)))
        if (REF(ART) && REF(INFO))
            candidate(&t[DD_LOAD_HERO_CLASS], fn);
        if (REF(ANIM_PATH) && REF(FX_PATH))
            candidate(&t[DD_LOAD_RESOURCES], fn);
        if (REF(CUSTOM_ANIM) && REF(HEAD_FX))
            candidate(&t[DD_PARSE_ART_DARKEST], fn);
        if (REF(BUILD))
            candidate(&t[DD_BUILD_SPINE_DATA], fn);
        if (REF(OVERRIDE))
            candidate(&t[DD_PLAY_ANIMATION], fn);
        if (REF(HERO_STEP) && REF(HERO_INDEX))
            candidate(&t[DD_INIT_SPINE_SPRITES], fn);
        if (REF(POPUP) && REF(SKILL))
            candidate(&t[DD_PLAY_SKILL_PRESENTATION], fn);
        if (REF(BLEED) && REF(CHEST) && REF(SKILL))
            candidate(&t[DD_PLAY_FRIENDLY_ATTACK_FX], fn);
        // Both attack paths construct the same named timeline parameters.
        // Distinguish them by the event/type strings in the same function.
        if (REF(TELEPORT_START) && REF(SKILL_OFFSET_X))
            candidate(&t[DD_START_TELEPORT_ZOOM], fn);
        if (REF(RIPOSTE) && REF(RANGED) && REF(SKILL_OFFSET_X))
            candidate(&t[DD_START_SKILL_ZOOM], fn);
        if (REF(TARGET1_OFFSET_X) && REF(TARGET4_DRIFT))
            candidate(&friendly_zoom, fn);
        if (REF(GUILD) && REF(ROSTER))
            candidate(&t[DD_LOAD_HERO_UI], fn);
        if (REF(IDLE) && REF(ANIM_DIR))
            candidate(&t[DD_SETUP_PRISONER], fn);
        if (REF(DEAD) && REF(DEAD_DIR))
            candidate(&t[DD_SETUP_DEAD_HERO], fn);
        if (REF(HERO_CLASS) && REF(WEAPON))
            candidate(&t[DD_SERIALIZE_HERO], fn);
        if (REF(HERO_CLASS) && REF(INVALID_CLASS))
            candidate(&t[DD_DESERIALIZE_HERO], fn);
        if (REF(UNLOAD) && REF(UPDATE_STATE))
            candidate(state, fn);
        if (REF(UNLOAD_CORPSE)) {
            // Destroy enqueues a pointer. This vector append helper is shared
            // with unrelated containers, so constrain it to the unload path.
            static const uint8_t append[] = {
                0x48,0x3b,0xf9, 0x74,0, 0x48,0x8b,0x02, 0x48,0x89,0x07,
                0x48,0x83,0x43,0,0x08, 0xe9
            };
            dd_pe_branch edge = {0};
            dd_pe_function callee;
            while (next_callee(pe, fn, &edge, &callee)) {
                if (dd_pe_find_aob(pe, &callee, append, "xxxx?xxxxxxxxx?xx", 0))
                    candidate(&t[DD_DESTROY], callee);
            }
        }
#undef REF
    }

    reject_alias(&t[DD_START_TELEPORT_ZOOM], &t[DD_START_SKILL_ZOOM]);

    // Resolve callers only after all candidate helper intervals have been seen.
    dd_target *friendly = &t[DD_PERFORM_FRIENDLY_SKILL_PRESENTATION];
    if (friendly_zoom.status == DD_TARGET_OK)
        resolve_friendly_skill(pe, friendly_zoom.function, friendly);
    else
        friendly->status = friendly_zoom.status;
}

static void resolve_sprites(const dd_pe_image *pe, dd_target *t)
{
    // Name comparison loop inside a skeleton lookup. Several Spine lookups
    // share this code, but PlayAnimation calls the animation variant.
    static const uint8_t compare[] = {
        0x0f,0xb6,0x10, 0x42,0x0f,0xb6,0x0c,0x00, 0x2b,0xd1,
        0x75,0, 0x48,0xff,0xc0, 0x85,0xc9, 0x75,0, 0x85,0xd2
    };
    // Forward a single handle returned in RAX, or loop over handles in RBX.
    static const uint8_t single[] = {
        0x44,0x0f,0xb6,0xc6, 0x48,0x8b,0xd0, 0x48,0x8b,0xcf, 0xe8
    };
    static const uint8_t vector[] = {
        0x44,0x0f,0xb6,0xc6, 0x48,0x8b,0xd3, 0x48,0x8b,0xcf, 0xe8,0,0,0,0,
        0x48,0x83,0xc3,0, 0x48,0x3b,0xdd, 0x75
    };
    dd_pe_function fn;
    dd_pe_branch edge = {0};
    while (next_callee(pe, t[DD_PLAY_ANIMATION].function, &edge, &fn)) {
        if (dd_pe_find_aob(pe, &fn, compare, "xxxxxxxxxxx?xxxxxx?xx", 0))
            candidate(&t[DD_FIND_ANIMATION], fn);
    }

    edge.site_rva = 0;
    while (next_callee(pe, t[DD_SETUP_DEAD_HERO].function, &edge, &fn)) {
        if (calls(pe, t[DD_SETUP_PRISONER].function, fn) &&
            dd_pe_find_aob(pe, &fn, single, "xxxxxxxxxxx", 0))
            candidate(&t[DD_CREATE_SINGLE], fn);
    }

    edge.site_rva = 0;
    while (next_callee(pe, t[DD_INIT_SPINE_SPRITES].function, &edge, &fn)) {
        if (calls(pe, t[DD_PLAY_SKILL_PRESENTATION].function, fn) &&
            dd_pe_find_aob(pe, &fn, vector, "xxxxxxxxxxx????xxx?xxxx", 0))
            candidate(&t[DD_CREATE_VECTOR], fn);
        if (calls(pe, t[DD_DESERIALIZE_HERO].function, fn) && has(pe, fn, "%sanim/"))
            candidate(&t[DD_SET_PALETTE], fn);
    }
}

static void resolve_resources(const dd_pe_image *pe, dd_target *t)
{
    dd_pe_function fn;
    dd_pe_branch edge = {0};
    while (next_callee(pe, t[DD_SET_PALETTE].function, &edge, &fn)) {
        if (has(pe, fn, "%s%s") && calls(pe, t[DD_SETUP_PRISONER].function, fn) &&
            calls(pe, t[DD_SETUP_DEAD_HERO].function, fn))
            candidate(&t[DD_SET_OVERRIDE_DIR], fn);
    }

    uint32_t index = 0;
    uint32_t find = t[DD_FIND_ANIMATION].function.begin_rva;
    while (find && dd_pe_next_caller(pe, find, &index, &fn)) {
        if (has(pe, fn, "fx/%s/%s.sprite.skel"))
            candidate(&t[DD_ENSURE_FX_LOADED], fn);
    }

    // The shared resource paths also call generic handle and stack-cookie
    // helpers. Match argument forwarding and handle initialization respectively.
    static const uint8_t forward[] = {
        0x44,0x0f,0xb6,0xc5, 0x48,0x8b,0xd3, 0x48,0x8b,0xcf, 0xe8
    };
    static const uint8_t handle[] = {
        0x0f,0x57,0xc0, 0x0f,0x11,0x06, 0x89,0x2e, 0xc7,0x46,0,
        0xff,0xff,0xff,0xff, 0x48,0x89,0x6e,0
    };
    edge.site_rva = 0;
    while (next_callee(pe, t[DD_LOAD_HERO_UI].function, &edge, &fn)) {
        if (calls(pe, t[DD_ENSURE_FX_LOADED].function, fn) &&
            calls(pe, t[DD_SETUP_DEAD_HERO].function, fn) &&
            calls(pe, t[DD_SETUP_PRISONER].function, fn) &&
            dd_pe_find_aob(pe, &fn, forward, "xxxxxxxxxxx", 0))
            candidate(&t[DD_GET_SPINE_DATA], fn);
        if (calls(pe, t[DD_SET_OVERRIDE_DIR].function, fn) &&
            dd_pe_find_aob(pe, &fn, handle, "xxxxxxxxxx?xxxxxxx?", 0))
            candidate(&t[DD_GET_TEXTURE], fn);
    }

    edge.site_rva = 0;
    while (next_callee(pe, t[DD_INIT_SPINE_SPRITES].function, &edge, &fn)) {
        if (calls(pe, fn, t[DD_GET_SPINE_DATA].function) &&
            calls(pe, fn, t[DD_GET_TEXTURE].function))
            candidate(&t[DD_ACQUIRE_SPINE_ASSETS], fn);
    }
}

static void resolve_combat(const dd_pe_image *pe, dd_target *t)
{
    dd_pe_function fn;
    dd_pe_branch edge = {0};
    while (next_callee(pe, t[DD_PLAY_FRIENDLY_ATTACK_FX].function, &edge, &fn)) {
        if (calls(pe, fn, t[DD_FIND_ANIMATION].function) &&
            calls(pe, fn, t[DD_CREATE_VECTOR].function))
            candidate(&t[DD_PLAY_SKILL_FX], fn);
    }

    // The fxchest/fxhead regions have chained unwind records. Follow the
    // chain to the actual entry called by the presentation, preserving its
    // own .pdata end rather than merging neighboring code by adjacency.
    uint32_t index = 0;
    uint32_t skill = t[DD_PLAY_SKILL_FX].function.begin_rva;
    while (skill && dd_pe_next_caller(pe, skill, &index, &fn)) {
        dd_pe_function parent;
        if (dd_pe_chain_parent(pe, fn, &parent) &&
            (has(pe, fn, "fxchest") || has(pe, fn, "fxhead")) &&
            calls(pe, t[DD_PLAY_SKILL_PRESENTATION].function, parent))
            candidate(&t[DD_PLAY_TARGET_FX], parent);
    }

    // Each of the three target bones has its own no-argument timeline call.
    // The result is saved in R14 across performer->GetActorClass(). Inspect
    // only verified chained regions, including the one starting at the call.
    static const uint8_t timeline[] = {
        0xe8,0,0,0,0, 0x48,0x8b,0x17, 0x48,0x8b,0xcf, 0x4c,0x8b,0xf0, 0xff,0x52,0x30
    };
    dd_pe_function entry = t[DD_PLAY_TARGET_FX].function, part, parent;
    uint32_t next = entry.end_rva;
    while (next && dd_pe_find_function(pe, next, &part) && part.begin_rva == next &&
           dd_pe_chain_parent(pe, part, &parent) && parent.begin_rva == entry.begin_rva) {
        next = part.end_rva;
        uint32_t site = 0;
        while ((site = dd_pe_find_aob(pe, &part, timeline, "x????xxxxxxxxxxxx", site))) {
            uint32_t rva = dd_pe_rel32(site + REL32_BRANCH_SIZE,
                                       dd_pe_rva(pe, site + 1, sizeof(int32_t)));
            if (dd_pe_find_function(pe, rva, &fn) && fn.begin_rva == rva &&
                calls(pe, t[DD_PLAY_SKILL_PRESENTATION].function, fn))
                candidate(&t[DD_GET_BATTLE_TIMELINE], fn);
            ++site;
        }
    }
}

static void resolve_panel(const dd_pe_image *pe, dd_target *t)
{
    uint32_t index = 0;
    uint32_t palette = t[DD_SET_PALETTE].function.begin_rva;
    dd_pe_function caller, fn;
    while (palette && dd_pe_next_caller(pe, palette, &index, &caller)) {
        dd_pe_branch edge = {0};
        while (next_callee(pe, caller, &edge, &fn)) {
            if (edge.opcode == 0xe9 && edge.site_rva + REL32_BRANCH_SIZE == caller.end_rva &&
                fn.begin_rva != palette && has(pe, fn, "%sanim/") &&
                calls(pe, fn, t[DD_SET_OVERRIDE_DIR].function)) {
                candidate(&t[DD_CYCLE_PALETTE], caller);
                candidate(&t[DD_UPDATE_PREVIEW], fn);
            }
        }
    }
}

// Release is a leaf with no RUNTIME_FUNCTION. Follow the negative-index JS
// to the shared final RET, checking the refcount decrement on the way out.
static bool release_leaf(const dd_pe_image *pe, uint32_t start, dd_pe_function *fn)
{
    static const uint8_t head[] = {
        0x4c,0x8b,0xc9, 0x4c,0x8b,0xd2, 0x8b,0x0a, 0x85,0xc9, 0x0f,0x88
    };
    static const uint8_t tail[] = {
        0xf0,0xff,0x8a,0,0,0,0, 0x8b,0x82,0,0,0,0, 0xc3
    };
    enum { PREFIX_SIZE = sizeof(head) + sizeof(int32_t) }; // JS displacement follows head.
    const uint8_t *p = dd_pe_rva(pe, start, PREFIX_SIZE);
    if (!p || dd_pe_find_function(pe, start, fn))
        return false;
    dd_pe_function entry = {start, start + PREFIX_SIZE};
    if (dd_pe_find_aob(pe, &entry, head, "xxxxxxxxxxxx", start) != start)
        return false;
    uint32_t ret = dd_pe_rel32(entry.end_rva, p + sizeof(head));
    if (ret < entry.end_rva || ret - entry.end_rva < sizeof(tail) - 1 ||
        ret >= pe->text.rva + pe->text.size || dd_pe_find_function(pe, ret, fn))
        return false;
    *fn = (dd_pe_function){start, ret + 1};
    return dd_pe_find_aob(pe, fn, tail, "xxx????xx????x", fn->end_rva - sizeof(tail)) != 0;
}

static void resolve_helpers(const dd_pe_image *pe, dd_target *t)
{
    // The fast path advances vector::end by exactly one 512-byte path.
    static const uint8_t append512[] = {0x48,0x81,0x46,0x08,0x00,0x02,0x00,0x00,0xe9};
    dd_pe_function fn;
    dd_pe_branch edge = {0};
    while (next_callee(pe, t[DD_LOAD_RESOURCES].function, &edge, &fn)) {
        if (dd_pe_find_aob(pe, &fn, append512, "xxxxxxxxx", 0))
            candidate(&t[DD_VECTOR512_PUSH_BACK], fn);
    }

    static const uint8_t cached[] = {0x48,0x83,0x79,0x08,0x00, 0x48,0x8b,0xf9, 0x75};
    edge.site_rva = 0;
    while (next_callee(pe, t[DD_SET_OVERRIDE_DIR].function, &edge, &fn)) {
        if (calls(pe, t[DD_PLAY_ANIMATION].function, fn) &&
            calls(pe, t[DD_ENSURE_FX_LOADED].function, fn) &&
            dd_pe_find_aob(pe, &fn, cached, "xxxxxxxxx", 0))
            candidate(&t[DD_RESOURCE_HANDLE_GET], fn);
    }

    edge.site_rva = 0;
    while (dd_pe_next_branch(pe, t[DD_SET_OVERRIDE_DIR].function, &edge)) {
        if (edge.opcode == 0xe8 && dd_pe_calls(pe, t[DD_GET_TEXTURE].function, edge.target_rva) &&
            dd_pe_calls(pe, t[DD_ENSURE_FX_LOADED].function, edge.target_rva) &&
            release_leaf(pe, edge.target_rva, &fn))
            candidate(&t[DD_RESOURCE_HANDLE_RELEASE], fn);
    }

    edge.site_rva = 0;
    while (next_callee(pe, t[DD_SETUP_PRISONER].function, &edge, &fn)) {
        if (calls(pe, t[DD_PLAY_ANIMATION].function, fn) &&
            calls(pe, t[DD_LOAD_HERO_UI].function, fn) &&
            calls(pe, fn, t[DD_FIND_ANIMATION].function) &&
            calls(pe, fn, t[DD_RESOURCE_HANDLE_GET].function))
            candidate(&t[DD_SET_ANIMATION], fn);
    }

    edge.site_rva = 0;
    while (next_callee(pe, t[DD_PLAY_SKILL_FX].function, &edge, &fn)) {
        if (calls(pe, t[DD_PLAY_SKILL_PRESENTATION].function, fn) &&
            has(pe, fn, "RaidDisplay::AddPopupProp: Could not add prop to %s "
                        "with animation name: '%s' at joint name: '%s'\n"))
            candidate(&t[DD_PLAY_FX_ON_SPRITE], fn);
    }
}

// For matched instructions ending in a signed RIP displacement or rel32.
static uint32_t rel_at(const dd_pe_image *pe, uint32_t next)
{
    const uint8_t *disp = dd_pe_rva(pe, next - sizeof(int32_t), sizeof(int32_t));
    return disp ? dd_pe_rel32(next, disp) : 0;
}

static bool direct_entry(const dd_pe_image *pe, uint32_t branch, dd_pe_function *fn)
{
    uint32_t rva = rel_at(pe, branch + REL32_BRANCH_SIZE);
    return rva && dd_pe_find_function(pe, rva, fn) && fn->begin_rva == rva;
}

static void resolve_event_helpers(const dd_pe_image *pe, dd_target *t)
{
    // Hero init inlines named-event registration. Follow the call on
    // sprite+0x50, then the end == cap branch to the *same node's* vector.
    // The preceding conditional clear operates on unrelated +0x38 callbacks.
    static const uint8_t lookup[] = {
        0x48,0x8d,0x4f,0x50, 0x4c,0x8d,0x84,0x24,0,0,0,0, 0x48,0x8d,0x54,0x24,0,
        0xe8,0,0,0,0, 0x48,0x8b,0x30, 0x48,0x8b,0x7e,0x20, 0x48,0x3b,0x7e,0x28, 0x74,0
    };
    static const uint8_t grow[] = {
        0x48,0x8d,0x4e,0x18, 0x4c,0x8d,0x44,0x24,0x30, 0x48,0x8b,0xd7, 0xe8,0,0,0,0
    };
    // E8 follows three LEAs in lookup and ends the grow sequence.
    enum { LOOKUP_CALL_OFFSET = 17, GROW_CALL_OFFSET = sizeof(grow) - REL32_BRANCH_SIZE };
    // TryEmplace writes {node, inserted} through RDX. A new node has a
    // zeroed begin/end/cap triple, so only the reallocation path is needed.
    static const uint8_t found[] = {0x49,0x89,0x0e, 0x41,0xc6,0x46,0x08,0, 0x49,0x8b,0xc6};
    static const uint8_t inserted[] = {0x49,0x89,0x1e, 0x41,0xc6,0x46,0x08,1};
    static const uint8_t empty[] = {
        0x33,0xc0, 0x48,0x89,0x43,0x18, 0x48,0x89,0x43,0x20, 0x48,0x89,0x43,0x28
    };
    // The reallocator clones source_slot->impl (+0x38) via vtable[0],
    // then publishes begin and end = begin + (new_count << 6).
    static const uint8_t clone[] = {
        0x49,0x8b,0x4d,0x38, 0x48,0x85,0xc9, 0x74,0, 0x48,0x8b,0x01,
        0x49,0x8b,0xd7, 0xff,0x10, 0x49,0x89,0x47,0x38
    };
    static const uint8_t stride[] = {
        0x4c,0x89,0x37, 0x48,0xc1,0xe5,6, 0x49,0x03,0xee, 0x48,0x89,0x6f,8
    };
    dd_pe_function init = t[DD_INIT_SPINE_SPRITES].function, map, vector;
    uint32_t site = 0;
    while ((site = dd_pe_find_aob(pe, &init, lookup, "xxxxxxxx????xxxx?x????xxxxxxxxxxxx?", site))) {
        uint32_t next = site + sizeof(lookup);
        uint8_t skip = *dd_pe_rva(pe, next - 1, 1);
        if (skip && skip <= INT8_MAX && skip < init.end_rva - next &&
            dd_pe_find_aob(pe, &init, grow, "xxxxxxxxxxxxx????", next + skip) == next + skip &&
            direct_entry(pe, site + LOOKUP_CALL_OFFSET, &map) &&
            direct_entry(pe, next + skip + GROW_CALL_OFFSET, &vector) &&
            dd_pe_find_aob(pe, &map, found, "xxxxxxxxxxx", 0) &&
            dd_pe_find_aob(pe, &map, inserted, "xxxxxxxx", 0) &&
            dd_pe_find_aob(pe, &map, empty, "xxxxxxxxxxxxxx", 0) &&
            dd_pe_find_aob(pe, &vector, clone, "xxxxxxxx?xxxxxxxxxxxx", 0) &&
            dd_pe_find_aob(pe, &vector, stride, "xxxxxxxxxxxxxx", 0)) {
            candidate(&t[DD_SPINE_EVENT_TRY_EMPLACE], map);
            candidate(&t[DD_SPINE_CALLBACK_REALLOCATE], vector);
        }
        ++site;
    }
}

static void resolve_ui_map(const dd_pe_image *pe, const dd_target *t, dd_global *map);

static bool unloads_ui(const dd_pe_image *pe, dd_pe_function fn, uint32_t map, uint32_t destroy)
{
    // Enqueue the non-null idle at node+0x60, clear the slot, then erase
    // the very tree identified independently by Load and UpdateHeroPreview.
    static const uint8_t idle[] = {
        0x48,0x8d,0x53,0x60, 0x48,0x8d,0x0d,0,0,0,0, 0xe8,0,0,0,0, 0x4c,0x89,0x73,0x60
    };
    static const uint8_t erase[] = {
        0x48,0x8d,0x15,0,0,0,0, 0x48,0x8d,0x0d,0,0,0,0, 0xe8
    };
    // The Destroy call ends just before the final four-byte MOV in idle.
    enum { DESTROY_CALL_END = sizeof(idle) - 4 };
    uint32_t site = 0;
    while ((site = dd_pe_find_aob(pe, &fn, idle, "xxxxxxx????x????xxxx", site))) {
        if (rel_at(pe, site + DESTROY_CALL_END) == destroy) {
            uint32_t clear = site + sizeof(idle);
            while ((clear = dd_pe_find_aob(pe, &fn, erase, "xxx????xxx????x", clear))) {
                if (rel_at(pe, clear + REX_DISP32_SIZE) == map &&
                    rel_at(pe, clear + 2 * REX_DISP32_SIZE) == map)
                    return true;
                ++clear;
            }
        }
        ++site;
    }
    return false;
}

// Each allowed entry covers the five-byte E9 with complete instructions
// and has no relative operands. The campaign entries push RBP/RBX/RSI/RDI.
static const uint8_t campaign_pushes[] = {0x40,0x55,0x53,0x56,0x57};

static bool saves_rbx(const dd_pe_image *pe, dd_pe_function fn, uint8_t offset)
{
    const uint8_t save[] = {0x48,0x89,0x5c,0x24,offset}; // mov [rsp+offset],rbx
    return dd_pe_find_aob(pe, &fn, save, "xxxxx", 0) == fn.begin_rva;
}

static void resolve_unload(const dd_pe_image *pe, dd_pe_function state, dd_target *t)
{
    // The "Unload Campaign" state (menu/profile transitions) and shutdown
    // share a wrapper. After preliminary cleanup it passes this to
    // UnloadCampaign, then immediately calls HeroUIAssets::Unload. Hook the
    // former on entry while both HeroClass and the UI nodes are still live.
    // Restore original_idle before queuing our previews, leaving only stock
    // sprites for the UI pass. Four pushes (2+1+1+1) cover the entire E9
    // patch without a branch, RIP operand or split instruction on either PE.
    static const uint8_t pair[] = {0x48,0x8b,0xcd, 0xe8,0,0,0,0, 0xe8,0,0,0,0};
    enum { UI_CALL = sizeof(pair) - REL32_BRANCH_SIZE, CAMPAIGN_CALL = UI_CALL - REL32_BRANCH_SIZE };
    // Release class resources and invoke the virtual deleting destructor.
    static const uint8_t dispose[] = {
        0x48,0x8b,0x3b, 0x48,0x8b,0xcf, 0xe8,0,0,0,0, 0x48,0x85,0xff, 0x74,0,
        0x48,0x8b,0x07, 0xba,1,0,0,0, 0x48,0x8b,0xcf, 0xff,0x10
    };
    dd_global map = {0};
    resolve_ui_map(pe, t, &map);
    uint32_t destroy = t[DD_DESTROY].function.begin_rva;
    if (!map.rva || !destroy)
        return;
    dd_pe_branch edge = {0};
    dd_pe_function wrapper, campaign, ui;
    while (next_callee(pe, state, &edge, &wrapper)) {
        uint32_t site = 0;
        while ((site = dd_pe_find_aob(pe, &wrapper, pair, "xxxx????x????", site))) {
            if (direct_entry(pe, site + CAMPAIGN_CALL, &campaign) &&
                direct_entry(pe, site + UI_CALL, &ui) &&
                dd_pe_find_aob(pe, &campaign, campaign_pushes, "xxxxx", 0) == campaign.begin_rva &&
                dd_pe_find_aob(pe, &campaign, dispose, "xxxxxxx????xxxx?xxxxxxxxxxxxx", 0) &&
                unloads_ui(pe, ui, map.rva, destroy))
                candidate(&t[DD_UNLOAD_CAMPAIGN], campaign);
            ++site;
        }
    }
}

static uint32_t read_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_va(const uint8_t *p)
{
    return read_u32(p) | ((uint64_t)read_u32(p + 4) << 32);
}

// MSVC x64 vftable[-1] is an absolute CompleteObjectLocator pointer.
// Its type descriptor and self fields are RVAs even in a rebased image.
static bool command_type(const dd_pe_image *pe, uint32_t table, const char *name, size_t length)
{
    enum { COL_TYPE = 12, COL_SELF = 20, COL_SIZE = 24, TYPE_NAME = 2 * DD_ABI_WIN64_POINTER_SIZE };
    const dd_pe_section *s = &pe->rdata;
    if (table % DD_ABI_WIN64_POINTER_SIZE || table < s->rva ||
        table - s->rva < DD_ABI_WIN64_POINTER_SIZE || table - s->rva >= s->size)
        return false;
    const uint8_t *slot = s->bytes + (table - s->rva) - DD_ABI_WIN64_POINTER_SIZE;
    uint64_t va = read_va(slot);
    uint64_t rva = va - pe->image_base;
    if (pe->is_mapped && va - (uintptr_t)pe->base < pe->size_of_image)
        rva = va - (uintptr_t)pe->base;
    if (rva < s->rva || s->size < COL_SIZE || rva - s->rva > s->size - COL_SIZE)
        return false;
    const uint8_t *col = s->bytes + (rva - s->rva);
    if (read_u32(col) != 1 || read_u32(col + COL_SELF) != rva)
        return false;
    const uint8_t *type = dd_pe_rva(pe, read_u32(col + COL_TYPE), TYPE_NAME + length);
    if (!type)
        return false;
    for (size_t i = 0; i < length; ++i) {
        if (type[TYPE_NAME + i] != (uint8_t)name[i])
            return false;
    }
    return true;
}

#define DISP32(x) (uint8_t)(x), (uint8_t)((x) >> 8), (uint8_t)((x) >> 16), (uint8_t)((x) >> 24)

static void resolve_campaign_mods(const dd_pe_image *pe, dd_target *t)
{
    // Both functions subtract applied_ugcs.begin from end on entry.
    // Other callers mount modes and DLC. Distinguish the two campaign
    // loops by the command vptr installed in their direct callees.
    static const uint8_t ugcs[] = {
        0x48,0x8b,0x81, DISP32(DD_ABI_APPLIED_UGCS + DD_ABI_VECTOR_END),
        0x48,0x2b,0x81, DISP32(DD_ABI_APPLIED_UGCS + DD_ABI_VECTOR_BEGIN)
    };
    static const uint8_t vptr[] = {0x48,0x8d,0x05,0,0,0,0, 0x48,0x89,0x07};
    static const char add[] = ".?AVStorageAddAlternateDirectoryCommand@@";
    static const char remove[] = ".?AVStorageRemoveAlternateDirectoryCommand@@";
    dd_pe_function fn, callee;
    uint32_t site = 0;
    while ((site = dd_pe_find_aob(pe, NULL, ugcs, "xxxxxxxxxxxxxx", site))) {
        uint32_t start = site++;
        if (!dd_pe_find_function(pe, start, &fn) || fn.end_rva - start < sizeof(ugcs) ||
            dd_pe_find_aob(pe, &fn, campaign_pushes, "xxxxx", 0) != fn.begin_rva)
            continue;
        dd_pe_branch edge = {0};
        while (next_callee(pe, fn, &edge, &callee)) {
            if (edge.opcode != 0xe8)
                continue;
            uint32_t store = 0;
            while ((store = dd_pe_find_aob(pe, &callee, vptr, "xxx????xxx", store))) {
                uint32_t table = rel_at(pe, store + REX_DISP32_SIZE);
                if (command_type(pe, table, add, sizeof(add)) && saves_rbx(pe, callee, 0x18)) {
                    candidate(&t[DD_STORAGE_ADD_ALT_DIR], callee);
                    candidate(&t[DD_MOUNT_CAMPAIGN_MODS], fn);
                }
                if (command_type(pe, table, remove, sizeof(remove)))
                    candidate(&t[DD_UNMOUNT_CAMPAIGN_MODS], fn);
                ++store;
            }
        }
    }
    reject_alias(&t[DD_MOUNT_CAMPAIGN_MODS], &t[DD_UNMOUNT_CAMPAIGN_MODS]);
}

static void resolve_storage(const dd_pe_image *pe, dd_target *t)
{
    // FindFiles walks the vector backwards. TransferFileInternal calls
    // ResolveFile before reading the source. Both index the same AltDir
    // layout and dispatch to different StorageDevice virtual methods.
    static const char *const words[] = {
        "Storage device %s doesn't exist", ">%s", "StorageManager::TransferFileInternal"
    };
    static const uint8_t find_index[] = {0x48,0x69,0xfa, DISP32(DD_ABI_ALT_DIR_SIZE)};
    static const uint8_t find_files[] = {0x41,0xff,0x52,DD_ABI_STORAGE_VT_FIND_FILES};
    static const uint8_t resolve_index[] = {0x48,0x69,0xda, DISP32(DD_ABI_ALT_DIR_SIZE)};
    static const uint8_t file_size[] = {0x48,0x8b,0xce, 0xff,0x50,DD_ABI_STORAGE_VT_GET_FILE_SIZE};
    static const uint8_t pushes[] = {0x40,0x53,0x55,0x56,0x57}; // RBX/RBP/RSI/RDI
    uint32_t index = 0, hits;
    dd_pe_function caller, fn;
    while ((hits = dd_pe_next_xrefs(pe, words, 3, &index, &caller))) {
        dd_pe_branch edge = {0};
        while (next_callee(pe, caller, &edge, &fn)) {
            if ((hits & 3) == 3 && dd_pe_find_aob(pe, &fn, find_index, "xxxxxxx", 0) &&
                dd_pe_find_aob(pe, &fn, find_files, "xxxx", 0) && saves_rbx(pe, fn, 0x08))
                candidate(&t[DD_STORAGE_FIND_FILES_ALT_DIR], fn);
            if ((hits & 4) && has(pe, fn, "%s%s") &&
                dd_pe_find_aob(pe, &fn, resolve_index, "xxxxxxx", 0) &&
                dd_pe_find_aob(pe, &fn, file_size, "xxxxxx", 0) &&
                dd_pe_find_aob(pe, &fn, pushes, "xxxxx", 0) == fn.begin_rva)
                candidate(&t[DD_STORAGE_RESOLVE_FILE], fn);
        }
    }

    // Follow only the call on &tree->root with the original path in RDX.
    // Lookup scans for '/' in a chained unwind region after the entry.
    static const uint8_t lookup[] = {
        0x48,0x81,0xc1, DISP32(DD_ABI_VFS_TREE_ROOT), 0x49,0x8b,0xd6, 0xe8,0,0,0,0
    };
    static const uint8_t slash[] = {0xba,'/',0,0,0, 0x48,0x8b,0xcf, 0xff,0x15};
    dd_pe_function resolve = t[DD_STORAGE_RESOLVE_FILE].function, part, parent;
    uint32_t site = 0;
    while ((site = dd_pe_find_aob(pe, &resolve, lookup, "xxxxxxxxxxx????", site))) {
        if (direct_entry(pe, site + sizeof(lookup) - REL32_BRANCH_SIZE, &fn) &&
            saves_rbx(pe, fn, 0x20) && dd_pe_find_function(pe, fn.end_rva, &part) &&
            dd_pe_chain_parent(pe, part, &parent) && parent.begin_rva == fn.begin_rva &&
            dd_pe_find_aob(pe, &part, slash, "xxxxxxxxxx", 0))
            candidate(&t[DD_VFS_TREE_LOOKUP], fn);
        ++site;
    }
}

#undef DISP32

unsigned dd_targets_resolve_all(const dd_pe_image *image, dd_target out[DD_TARGET_COUNT])
{
    for (unsigned i = 0; i < DD_TARGET_COUNT; ++i) {
        out[i].name = names[i];
        out[i].status = DD_TARGET_MISS;
        out[i].function = (dd_pe_function){0};
    }
    if (!image)
        return 0;
    dd_target state = {0};
    resolve_strings(image, out, &state);
    resolve_sprites(image, out);
    resolve_resources(image, out);
    resolve_combat(image, out);
    resolve_panel(image, out);
    resolve_helpers(image, out);
    resolve_event_helpers(image, out);
    resolve_unload(image, state.function, out);
    resolve_campaign_mods(image, out);
    resolve_storage(image, out);

    unsigned resolved = 0;
    for (unsigned i = 0; i < DD_TARGET_COUNT; ++i)
        resolved += out[i].status == DD_TARGET_OK;
    return resolved;
}

static void global_candidate(dd_global *dst, uint32_t rva)
{
    if (dst->status == DD_TARGET_MISS) {
        dst->status = DD_TARGET_OK;
        dst->rva = rva;
    } else if (dst->rva != rva) {
        dst->status = DD_TARGET_AMBIGUOUS;
        dst->rva = 0;
    }
}

// The pointer-sized objects are in the virtual (zero-filled) part of .data on disk.
// Validate the storage span without reading through it in either view.
static void data_ref(const dd_pe_image *pe, dd_global *dst, uint32_t next, const uint8_t *disp)
{
    uint32_t rva = dd_pe_rel32(next, disp);
    const dd_pe_section *data = &pe->data;
    if (rva && !(rva % DD_ABI_WIN64_POINTER_SIZE) && rva >= data->rva &&
        data->virtual_size >= DD_ABI_WIN64_POINTER_SIZE &&
        rva - data->rva <= data->virtual_size - DD_ABI_WIN64_POINTER_SIZE)
        global_candidate(dst, rva);
}

// Require agreement of independent references. Conflicting candidates in
// either scope remain ambiguous even if the other scope has only one hit.
static void paired_refs(const dd_pe_image *pe, dd_global *dst, dd_pe_function first,
                        const uint8_t op1[REX_DISP32_SIZE], dd_pe_function second,
                        const uint8_t op2[REX_DISP32_SIZE])
{
    const dd_pe_function scopes[] = {first, second};
    const uint8_t *ops[] = {op1, op2};
    dd_global refs[2] = {0};
    for (unsigned i = 0; i < sizeof(refs) / sizeof(*refs); ++i) {
        uint32_t site = 0;
        while ((site = dd_pe_find_aob(pe, &scopes[i], ops[i], "xxx????", site))) {
            data_ref(pe, &refs[i], site + REX_DISP32_SIZE,
                     dd_pe_rva(pe, site + DISP32_OFFSET, sizeof(int32_t)));
            ++site;
        }
    }
    if (refs[0].status == DD_TARGET_AMBIGUOUS || refs[1].status == DD_TARGET_AMBIGUOUS) {
        dst->status = DD_TARGET_AMBIGUOUS;
    } else if (refs[0].status == DD_TARGET_OK && refs[1].status == DD_TARGET_OK) {
        global_candidate(dst, refs[0].rva);
        global_candidate(dst, refs[1].rva);
    }
}

static void resolve_ui_map(const dd_pe_image *pe, const dd_target *t, dd_global *map)
{
    static const uint8_t mov_r9[REX_DISP32_SIZE] = {0x4c,0x8b,0x0d};
    static const uint8_t lea_rcx[REX_DISP32_SIZE] = {0x48,0x8d,0x0d};
    paired_refs(pe, map, t[DD_UPDATE_PREVIEW].function, mov_r9, t[DD_LOAD_HERO_UI].function, lea_rcx);
}

static void resolve_queue(const dd_pe_image *pe, uint32_t destroy, dd_global *dst)
{
    // Destroy is a shared vector helper. Match only the sprite release idiom:
    // LEA RDX,[object+field]; LEA RCX,[RIP+queue]; CALL Destroy;
    // MOV [object+same field],reg. Collect all such callers, including unload.
    enum {
        QUEUE_DISP_OFFSET = REX_DISP32_SIZE + DISP32_OFFSET,
        BEFORE_CALL = 2 * REX_DISP32_SIZE,
        CALL_AND_STORE = REL32_BRANCH_SIZE + REX_DISP32_SIZE
    };
    uint32_t index = 0;
    dd_pe_function caller;
    while (destroy && dd_pe_next_caller(pe, destroy, &index, &caller)) {
        dd_pe_branch edge = {0};
        while (dd_pe_next_branch(pe, caller, &edge)) {
            if (edge.target_rva != destroy || edge.opcode != 0xe8 ||
                edge.site_rva - caller.begin_rva < BEFORE_CALL ||
                caller.end_rva - edge.site_rva < CALL_AND_STORE)
                continue;
            const uint8_t *p = dd_pe_rva(pe, edge.site_rva - BEFORE_CALL, BEFORE_CALL + CALL_AND_STORE);
            // p[0..6] and p[7..13] are the LEAs, p[19..25] the matching store.
            // Require the same base and disp32 and exclude SIB addressing.
            if (!p || p[0] != 0x48 || p[1] != 0x8d || (p[2] & 0xf8) != 0x90 ||
                (p[2] & 7) == 4 || p[7] != 0x48 || p[8] != 0x8d || p[9] != 0x0d ||
                (p[19] & 0xfb) != 0x48 || p[20] != 0x89 || (p[21] & 0xc7) != (p[2] & 0xc7))
                continue;
            if (p[3] == p[22] && p[4] == p[23] && p[5] == p[24] && p[6] == p[25])
                data_ref(pe, dst, edge.site_rva, p + QUEUE_DISP_OFFSET);
        }
    }
}

static bool step_hash(const dd_pe_image *pe, uint32_t rva)
{
    // A leaf initializer (no .pdata) hashes "step" from zero using
    // h = h * 0x35 + (unsigned char)c. The event map's internal FNV hash
    // of that four-byte key is a separate operation. Never read BSS here.
    const dd_pe_section *data = &pe->data;
    enum { HASH_SIZE = sizeof(uint32_t) };
    if (!rva || rva % HASH_SIZE || rva < data->rva ||
        data->virtual_size < HASH_SIZE || rva - data->rva > data->virtual_size - HASH_SIZE)
        return false;
    static const uint8_t init[] = {
        0x33,0xc0, 0x48,0x8d,0x15,0,0,0,0, 0,0,0,0,0,0,0,
        0x0f,0xb6,0x0a, 0x48,0x8d,0x52,1, 0x6b,0xc0,0x35, 0x03,0xc1,
        0x80,0x3a,0, 0x75,0xef, 0x89,0x05,0,0,0,0, 0xc3
    };
    enum { PREFIX_SIZE = 2 + REX_DISP32_SIZE }; // XOR EAX,EAX followed by LEA RDX,[RIP+disp32].
    uint32_t site = 0;
    while ((site = dd_pe_find_aob(pe, NULL, init, "xxxxx???????????xxxxxxxxxxxxxxxxxxx????x", site))) {
        if (rel_at(pe, site + sizeof(init) - 1) == rva &&
            has(pe, (dd_pe_function){site, site + PREFIX_SIZE}, "step"))
            return true;
        ++site;
    }
    return false;
}

static bool step_vtable(const dd_pe_image *pe, uint32_t rva)
{
    // The inline implementation's copy routine writes this same vptr
    // and copies only Hero*. Invoke uses the existing Hero+0x1430 event.
    static const uint8_t copy[] = {
        0x48,0x8d,0x05,0,0,0,0, 0x48,0x89,0x02, 0x48,0x8b,0x41,8,
        0x48,0x89,0x42,8, 0x48,0x8b,0xc2, 0xc3
    };
    static const uint8_t invoke[] = {
        0x48,0x8b,0x49,8, 0x48,0x8b,0x89,0x30,0x14,0,0, 0xe9,0,0,0,0
    };
    const dd_pe_section *s = &pe->rdata;
    enum { TABLE_SIZE = DD_ABI_STEP_VTABLE_COUNT * DD_ABI_WIN64_POINTER_SIZE };
    if (!rva || rva % DD_ABI_WIN64_POINTER_SIZE || rva < s->rva ||
        s->size < TABLE_SIZE || rva - s->rva > s->size - TABLE_SIZE)
        return false;
    const uint8_t *table = s->bytes + (rva - s->rva);
    // Use a single base for both absolute VAs. The offline mapped copy
    // retains preferred VAs, while the loader may have rebased the DLL host.
    uint64_t base = pe->image_base;
    uint64_t clone = read_va(table + DD_ABI_STEP_COPY_INDEX * DD_ABI_WIN64_POINTER_SIZE);
    uint64_t call = read_va(table + DD_ABI_STEP_INVOKE_INDEX * DD_ABI_WIN64_POINTER_SIZE);
    if (pe->is_mapped && clone - (uintptr_t)pe->base < pe->size_of_image)
        base = (uintptr_t)pe->base;
    clone -= base;
    call -= base;
    if (clone > UINT32_MAX - sizeof(copy) || call > UINT32_MAX - sizeof(invoke))
        return false;
    dd_pe_function a = {(uint32_t)clone, (uint32_t)(clone + sizeof(copy))};
    dd_pe_function b = {(uint32_t)call, (uint32_t)(call + sizeof(invoke))};
    dd_pe_function play;
    return dd_pe_find_aob(pe, &a, copy, "xxx????xxxxxxxxxxxxxxx", 0) &&
           rel_at(pe, a.begin_rva + REX_DISP32_SIZE) == rva &&
           dd_pe_find_aob(pe, &b, invoke, "xxxxxxxxxxxx????", 0) &&
           direct_entry(pe, b.end_rva - REL32_BRANCH_SIZE, &play);
}

static void resolve_step_globals(const dd_pe_image *pe, dd_pe_function init, dd_global *out)
{
    // LEA vtable, save {vptr, Hero*}, point impl back to inline storage.
    static const uint8_t capture[] = {
        0x48,0x8d,0x05,0,0,0,0, 0x48,0x89,0x44,0x24,0x30, 0x48,0x89,0x5c,0x24,0x38,
        0x48,0x8d,0x44,0x24,0x30, 0x48,0x89,0x44,0x24,0x68
    };
    // Read the DWORD key into the stack local passed by address in R8.
    static const uint8_t key[] = {
        0x8b,0x05,0,0,0,0, 0x89,0x84,0x24,0,0,0,0, 0x80,0xbf,0x90,0,0,0,0
    };
    uint32_t site = 0;
    while ((site = dd_pe_find_aob(pe, &init, capture, "xxx????xxxxxxxxxxxxxxxxxxxx", site))) {
        uint32_t rva = rel_at(pe, site + REX_DISP32_SIZE);
        if (step_vtable(pe, rva))
            global_candidate(&out[DD_HERO_STEP_VTABLE], rva);
        ++site;
    }
    site = 0;
    while ((site = dd_pe_find_aob(pe, &init, key, "xx????xxx????xxxxxxx", site))) {
        uint32_t rva = rel_at(pe, site + MOV32_RIP_SIZE);
        if (step_hash(pe, rva))
            global_candidate(&out[DD_HERO_STEP_HASH], rva);
        ++site;
    }
}

unsigned dd_globals_resolve_all(const dd_pe_image *pe, const dd_target t[DD_TARGET_COUNT],
                                dd_global out[DD_GLOBAL_COUNT])
{
    static const char *const globals[DD_GLOBAL_COUNT] = {
        [DD_HERO_UI_ASSETS_MAP] = "g_HeroUIAssetsMap",
        [DD_SPINE_SPRITE_DESTROY_QUEUE] = "g_SpineSpriteDestroyQueue",
        [DD_FX_MANAGER] = "g_FxManager",
        [DD_RESOURCE_MANAGER] = "g_ResourceManager",
        [DD_HERO_STEP_HASH] = "g_HeroStepHash",
        [DD_HERO_STEP_VTABLE] = "HeroStepCallback::vftable"
    };
    for (unsigned i = 0; i < DD_GLOBAL_COUNT; ++i)
        out[i] = (dd_global){globals[i], DD_TARGET_MISS, 0};
    if (!pe || !t)
        return 0;

    static const uint8_t mov_rax[REX_DISP32_SIZE] = {0x48,0x8b,0x05};
    static const uint8_t mov_r15[REX_DISP32_SIZE] = {0x4c,0x8b,0x3d};
    static const uint8_t mov_rcx[REX_DISP32_SIZE] = {0x48,0x8b,0x0d};
    resolve_ui_map(pe, t, &out[DD_HERO_UI_ASSETS_MAP]);
    resolve_step_globals(pe, t[DD_INIT_SPINE_SPRITES].function, out);
    paired_refs(pe, &out[DD_FX_MANAGER], t[DD_PLAY_TARGET_FX].function, mov_rax,
                t[DD_PLAY_SKILL_PRESENTATION].function, mov_r15);
    resolve_queue(pe, t[DD_DESTROY].function.begin_rva, &out[DD_SPINE_SPRITE_DESTROY_QUEUE]);

    // Get's cache-miss path saves RSI in a separate chained unwind interval.
    dd_pe_function get = t[DD_RESOURCE_HANDLE_GET].function, part, parent;
    if (get.begin_rva && dd_pe_find_function(pe, get.end_rva, &part) &&
        dd_pe_chain_parent(pe, part, &parent) && parent.begin_rva == get.begin_rva)
        paired_refs(pe, &out[DD_RESOURCE_MANAGER], part, mov_rcx, t[DD_GET_TEXTURE].function, mov_rcx);

    unsigned resolved = 0;
    for (unsigned i = 0; i < DD_GLOBAL_COUNT; ++i)
        resolved += out[i].status == DD_TARGET_OK;
    return resolved;
}
