#pragma once

#include "art_parser.h"

typedef struct {
    const char *name; // e.g. SK2FX from crusader.sprite.SK2FX.skel
    const char *skel_path, *atlas_path;
} dd_skin_skeleton;

typedef struct {
    const char *logical_palette_dir; // ActorClass palette path without the MOD prefix.
    const char *palette_dir;         // MOD-prefixed slot path ending in '/', also used for portraits.
    const char *anim_tex_dir;        // MOD-prefixed slot anim/ directory.
} dd_skin_slot;

typedef struct {
    size_t mod_index;      // Index in mod_roots, highest priority first.
    const char *mod_root;  // Resource prefix with forward slashes and a trailing slash.
    const char *pack_name, *class_id; // ASCII lowercase ID, original case in paths.
    // Independent layers. A zero count means the corresponding array is NULL.
    // With no custom anim, the slot textures use the class skeletons.
    const dd_skin_skeleton *anim, *fx;
    size_t anim_count, fx_count;
    const char *idle_skel; // Unique paired idle skeleton, NULL when inheriting.
    const char *dead_skel; // Optional paired dead skeleton, NULL when absent.
    bool has_art;
    const dd_skin_art_table *art;
    const dd_skin_slot *slots;
    size_t slot_count; // At least one slot for this MOD and class.
} dd_skin_pack;

typedef struct {
    const dd_skin_pack *packs;
    size_t count;
    struct dd_skin_storage *storage;
} dd_skin_pack_list;

// UTF-8 paths on both platforms. Free a successful result before rescanning.
// The callback borrows its strings only during the call. NULL silences it.
// The non-ex variants use the framework log on Windows and stderr on Linux.
typedef void (*dd_skin_diagnostic)(void *context, const char *path, const char *message);
// Scan only the supplied roots in campaign order. Relative paths are read under
// game_root and remain relative in the result. Absolute paths stay absolute.
// Identical logical slots in different MODs remain separate.
// Skip class definitions and classes without any matching slot containing anim/.
// Once a class qualifies, a bad slot or asset drops only that MOD's class.
// Allocation failure clears the whole list.
bool dd_skin_packs_scan_mods_ex(const char *game_root, const char *const *mod_roots,
                                size_t mod_count, dd_skin_pack_list *list,
                                dd_skin_diagnostic diagnostic, void *context);
bool dd_skin_packs_scan_mods(const char *game_root, const char *const *mod_roots,
                             size_t mod_count, dd_skin_pack_list *list);

void dd_skin_packs_free(dd_skin_pack_list *list);
