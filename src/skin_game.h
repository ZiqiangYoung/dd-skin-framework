#pragma once

#define WIN32_LEAN_AND_MEAN
#include "skin_runtime.h"
#include "game_abi.h"

// Both Win64 builds use inline char arrays, 16-byte resource handles and
// three-pointer vectors. Only the game's own PushBack may grow a game vector.
typedef struct {
    int32_t index, generation;
    void *resource;
} handle;

typedef struct {
    handle *begin, *end, *cap;
} handles;

typedef struct {
    char path[DD_ABI_DIRECTORY_CAP];
} directory;

typedef struct {
    directory *begin, *end, *cap;
} directories;

_Static_assert(sizeof(handle) == 0x10 && sizeof(handles) == 0x18, "Win64 resource ABI");
_Static_assert(offsetof(handles, begin) == DD_ABI_VECTOR_BEGIN &&
               offsetof(handles, end) == DD_ABI_VECTOR_END &&
               offsetof(handles, cap) == DD_ABI_VECTOR_CAP,
               "Win64 vector ABI");
_Static_assert(DD_ABI_FUNCTION_IMPL + sizeof(void *) == DD_ABI_FUNCTION_SIZE,
               "MSVC inline function ABI");
_Static_assert(DD_ABI_SKILL_AREA_POS_OFFSET + 2 * sizeof(float) == DD_ABI_SKILL_TARGET_AREA_POS_OFFSET,
               "Skill area and target offsets must be contiguous");

#define AT(object, offset) ((uint8_t *)(object) + (offset))
#define FIELD(object, offset, type) (*(type *)AT(object, offset))
#define PTR(object, offset) FIELD(object, offset, void *)
#define TEXT_AT(object, offset) ((const char *)(object) + (offset))

// entry[] is populated once at attach. For each installed detour its entry
// is the trampoline. No references into the probe's stack survive attach.
typedef void (*DD_LOAD_RESOURCES_fn)(void *, uint8_t);
typedef void (*DD_VECTOR512_PUSH_BACK_fn)(directories *, const directory *);
typedef void (*DD_SET_PALETTE_fn)(void *, int32_t);
typedef void (*DD_INIT_SPINE_SPRITES_fn)(void *);
typedef void (*DD_UPDATE_PREVIEW_fn)(void *, void *);
typedef void (*DD_PLAY_ANIMATION_fn)(void *, const char *, const void *, uint8_t, uint8_t);
typedef uint32_t (*DD_PLAY_FX_ON_SPRITE_fn)(void *, void *, uint32_t, void *, const char *,
                                            void *, void *, const char *, uint8_t);
typedef void (*DD_PLAY_TARGET_FX_fn)(void *, void *, void *, const void *, uint8_t);
typedef uint32_t (*DD_PLAY_SKILL_FX_fn)(void *, void *, uint32_t, const handles *, handles *,
                                       const char *, void *, void *, const char *);
typedef void *(*DD_GET_BATTLE_TIMELINE_fn)(void);
typedef handle *(*DD_GET_SPINE_DATA_fn)(handle *, const char *, uint8_t, void *);
typedef void *(*DD_RESOURCE_HANDLE_GET_fn)(handle *);
typedef void (*DD_RESOURCE_HANDLE_RELEASE_fn)(void *, handle *);
typedef void *(*DD_FIND_ANIMATION_fn)(void *, const char *);
typedef void (*DD_ENSURE_FX_LOADED_fn)(void *, const char *);
typedef void *(*DD_CREATE_VECTOR_fn)(const handles *, uint8_t);
typedef void *(*DD_CREATE_SINGLE_fn)(handle *, uint8_t);
typedef uint8_t (*DD_SET_ANIMATION_fn)(void *, const char *, uint8_t, uint8_t);
typedef void (*DD_SET_OVERRIDE_DIR_fn)(void *, const char *);
typedef void (*DD_DESTROY_fn)(void *, void **);

extern void *entry[DD_TARGET_COUNT], *storage[DD_GLOBAL_COUNT];
#define GAME(id) ((id##_fn)entry[id])
#define GLOBAL(id) (*(void **)storage[id])

// Detours installed together by dd_skin_runtime_init.
void load_resources(void *object, uint8_t load_palettes);
void set_palette(void *actor, int32_t index);
void init_spine_sprites(void *actor);
void update_preview(void *panel, void *hero);
void play_animation(void *actor, const char *name, const void *source,
                    uint8_t loop, uint8_t random_start);
uint32_t play_fx_on_sprite(void *manager, void *timeline, uint32_t flags, void *sprite,
                           const char *name, void *mode, void *actor, const char *bone,
                           uint8_t destroy);
void play_target_fx(void *context, void *performer, void *target,
                    const void *skill, uint8_t hit);
void start_teleport_zoom(void *battle, void *performer, const void *skill, const void *targets);
void start_skill_zoom(void *battle, void *performer, const void *skill, const void *targets);
void perform_friendly_skill_presentation(void *battle, void *timeline, void *performer,
                                         const void *skill, void *targets, const void *callback,
                                         uint8_t zoom, uint8_t battle_active);
void play_friendly_attack_fx(const void *capture);
uint32_t play_skill_fx(void *manager, void *timeline, uint32_t flags,
                       const handles *local_fx, handles *shared_fx, const char *name,
                       void *mode, void *target, const char *bone);
void setup_dead_hero(void *hero_data, uint32_t roster_guid, uint8_t palette_char);
void setup_prisoner(void *prisoner_prop, void *hero);
handle *get_spine_data(handle *out, const char *path, uint8_t textures, void *callback);
void set_override_dir(void *sprite, const char *dir);
void mount_campaign_mods(void *app);
void unmount_campaign_mods(void *app);
void storage_add_alt_dir(void *manager, uint8_t unused, const char *root, void *tree);
void storage_find_files_alt_dir(void *unused, void *out, void *device, uint32_t index,
                                const char *directory, const char *filter,
                                uint32_t mode, int32_t depth, uint32_t flags);
void storage_resolve_file(void *unused, void *device, const char *path, void *out);
void unload_campaign(void *app);
