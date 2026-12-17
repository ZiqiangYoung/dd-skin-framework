#pragma once

#include "pe_scanner.h"

typedef enum {
    DD_LOAD_HERO_CLASS,
    DD_LOAD_RESOURCES,
    DD_PARSE_ART_DARKEST,
    DD_ACQUIRE_SPINE_ASSETS,
    DD_ENSURE_FX_LOADED,
    DD_BUILD_SPINE_DATA,
    DD_GET_SPINE_DATA,
    DD_GET_TEXTURE,
    DD_CREATE_SINGLE,
    DD_CREATE_VECTOR,
    DD_SET_OVERRIDE_DIR,
    DD_DESTROY,
    DD_FIND_ANIMATION,
    DD_PLAY_ANIMATION,
    DD_SET_PALETTE,
    DD_INIT_SPINE_SPRITES,
    DD_PLAY_SKILL_PRESENTATION,
    DD_PLAY_TARGET_FX,
    DD_PLAY_SKILL_FX,
    DD_PLAY_FRIENDLY_ATTACK_FX,
    DD_LOAD_HERO_UI,
    DD_CYCLE_PALETTE,
    DD_UPDATE_PREVIEW,
    DD_SETUP_PRISONER,
    DD_SETUP_DEAD_HERO,
    DD_SERIALIZE_HERO,
    DD_DESERIALIZE_HERO,
    DD_VECTOR512_PUSH_BACK,
    DD_RESOURCE_HANDLE_GET,
    DD_RESOURCE_HANDLE_RELEASE,
    DD_SET_ANIMATION,
    DD_PLAY_FX_ON_SPRITE,
    DD_GET_BATTLE_TIMELINE,
    DD_UNLOAD_CAMPAIGN,
    DD_SPINE_EVENT_TRY_EMPLACE,
    DD_SPINE_CALLBACK_REALLOCATE,
    DD_START_TELEPORT_ZOOM,
    DD_START_SKILL_ZOOM,
    DD_PERFORM_FRIENDLY_SKILL_PRESENTATION,
    DD_MOUNT_CAMPAIGN_MODS,
    DD_UNMOUNT_CAMPAIGN_MODS,
    DD_STORAGE_ADD_ALT_DIR,
    DD_STORAGE_FIND_FILES_ALT_DIR,
    DD_STORAGE_RESOLVE_FILE,
    DD_VFS_TREE_LOOKUP,
    DD_TARGET_COUNT
} dd_target_id;

// RaidResults::SetupDeadHero (Win64). RCX = hero data, EDX = roster GUID,
// R8B = palette letter ('A' + index). No stack arguments.
typedef void (*DD_SETUP_DEAD_HERO_fn)(void *hero_data, uint32_t roster_guid, uint8_t palette_char);

// PrisonerCurio::SetupHero (Win64). RCX = prisoner prop, RDX = Hero*.
// No stack arguments. The game reads the palette index directly from Hero.
typedef void (*DD_SETUP_PRISONER_fn)(void *prisoner_prop, void *hero);

// MSVC lambda RTTI identifies Battle::Actor_DoTeleportSkill and
// Battle::Actor_DoAttackSkill. Both return void. Win64 RCX = Battle*,
// RDX = Actor*, R8 = const ActorCombatSkill*, R9 = const std::vector<Actor*>&.
// No stack arguments. The dispatcher spills R8 at its [rsp+0x20] while
// comparing the skill type. Both entries copy x/y into timeline values
// synchronously. Keep the original skill pointer because the battle field
// DD_ABI_BATTLE_SKILL and queued callbacks retain it.
typedef void (*DD_START_TELEPORT_ZOOM_fn)(
    void *battle, void *performer, const void *skill, const void *targets);
typedef void (*DD_START_SKILL_ZOOM_fn)(
    void *battle, void *performer, const void *skill, const void *targets);

// Battle::PerformFriendlySkillPresentationAndEffects bypasses both zoom
// entries above. RCX/RDX/R8/R9 = battle/timeline/performer/skill. At entry
// [rsp+0x28] = vector<Actor*>&, +0x30 = const std::function& taking
// (Actor*, const ActorCombatSkill*, vector<Actor*>), +0x38 = zoom flag,
// +0x40 = battle state != 0. Both flags are one byte. When zoom is enabled,
// the helper receives both float pairs by value. Callbacks still keep skill.
typedef void (*DD_PERFORM_FRIENDLY_SKILL_PRESENTATION_fn)(
    void *battle, void *timeline, void *performer, const void *skill,
    void *targets, const void *callback, uint8_t zoom, uint8_t battle_active);

// Behaviors::Combat_StartTurn void() callback. The invoke thunk adds 8
// before the tail jump. RCX already points at the capture, with no other
// register or stack arguments. Dereference capture + DD_ABI_ACT_OUT_PERFORMER
// for Actor*, then use its DD_ABI_VT_GET_ACTOR_CLASS slot for all three names.
// RefreshAnimation selects the animation. This callback reads the two FX.
typedef void (*DD_PLAY_FRIENDLY_ATTACK_FX_fn)(const void *capture);

// Win64. UnloadCampaign takes the Darkest instance in RCX. Restore UI slots
// and retire framework ownership BEFORE forwarding this call exactly once.
typedef void (*DD_UNLOAD_CAMPAIGN_fn)(void *app);

// Win64. Both walk the active profile's applied_ugcs on the Darkest
// instance in RCX. No stack arguments or return value.
typedef void (*DD_MOUNT_CAMPAIGN_MODS_fn)(void *app);
typedef void (*DD_UNMOUNT_CAMPAIGN_MODS_fn)(void *app);

// Win64. RCX = StorageManager*, R8 = NUL-terminated mod root, R9 = optional
// VFS tree. DL is spilled into scratch space. Both builds set device ID 1
// in the command independently of DL. No stack arguments or return value.
typedef void (*DD_STORAGE_ADD_ALT_DIR_fn)(
    void *manager, uint8_t unused, const char *root, void *vfs_tree);

// Win64. RCX is unused. RDX = output vector of inline 256-byte paths,
// R8 = StorageDevice*, R9D = zero-based alt_dir index (visited in reverse).
// At entry [rsp+0x28] = directory (nullable), +0x30 = filter string,
// +0x38 = path mode, +0x40 = depth limit, +0x48 = flags. Returns void.
typedef void (*DD_STORAGE_FIND_FILES_ALT_DIR_fn)(
    void *unused, void *out, void *device, uint32_t index, const char *directory,
    const char *filter, uint32_t path_mode, int32_t depth, uint32_t flags);

// Win64. RCX is unused. RDX = StorageDevice*, R8 = relative path (leading
// '>' bypasses alt_dirs), R9 = caller-owned result. No stack arguments.
// Read DD_ABI_RESOLVE_FILE_SIZE in the result. No return value is consumed.
typedef void (*DD_STORAGE_RESOLVE_FILE_fn)(
    void *unused, void *device, const char *path, void *out);

// Win64. RCX = address of the inline root node at tree + DD_ABI_VFS_TREE_ROOT,
// RDX = relative path. No stack arguments. RAX = borrowed file record
// (first DWORD is the size) or NULL on a miss.
typedef const void *(*DD_VFS_TREE_LOOKUP_fn)(const void *root, const char *path);

// Native event map at sprite+0x50. RDX is caller-provided result storage,
// also returned in RAX. The key in R8 is passed by address, not by value.
typedef struct {
    void *node;
    uint8_t inserted;
} dd_spine_event_result;
typedef dd_spine_event_result *(*DD_SPINE_EVENT_TRY_EMPLACE_fn)(
    void *map, dd_spine_event_result *out, const uint32_t *key);

// For a post-init rebuild, find the native step slot before retiring the
// old sprite. Walk its list from *(sprite+0x58) (sentinel, next at +0,
// key at node+0x10). Scan [*(node+0x18), *(node+0x20)) by 0x40-byte slots.
// On a fresh sprite (+0x90 clear), pass a newly inserted node's empty
// vector (node+0x18), NULL end and the live old slot. The game clones it
// via vtable[0] and returns the new slot. This is the full-vector path
// only. Never byte-copy std::function or rerun Hero init.
typedef void *(*DD_SPINE_CALLBACK_REALLOCATE_fn)(
    void *vector, void *end, const void *source_slot);

typedef enum { DD_TARGET_MISS, DD_TARGET_OK, DD_TARGET_AMBIGUOUS } dd_target_status;

typedef struct {
    const char *name;
    dd_target_status status;
    dd_pe_function function; // Zero unless the function is unique.
} dd_target;

const char *dd_target_status_name(dd_target_status status);
// Returns the number of OK targets. A NULL image reports all targets as MISS.
unsigned dd_targets_resolve_all(const dd_pe_image *image, dd_target out[DD_TARGET_COUNT]);

typedef enum {
    DD_HERO_UI_ASSETS_MAP,
    DD_SPINE_SPRITE_DESTROY_QUEUE,
    DD_FX_MANAGER,
    DD_RESOURCE_MANAGER,
    DD_HERO_STEP_HASH,   // .data uint32_t, initialized by the game before Hero init.
    DD_HERO_STEP_VTABLE, // .rdata table itself. Match inline slot+0, Hero* at +8, self at +0x38.
    DD_GLOBAL_COUNT
} dd_global_id;

typedef struct {
    const char *name;
    dd_target_status status;
    uint32_t rva; // Address of static storage, never the pointer value.
} dd_global;

// Pass the targets resolved from this same image.
unsigned dd_globals_resolve_all(const dd_pe_image *image, const dd_target targets[DD_TARGET_COUNT],
                                dd_global out[DD_GLOBAL_COUNT]);
