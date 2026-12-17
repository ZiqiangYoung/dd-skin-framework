#pragma once

#include "skin_game.h"
#include "skin_pack.h"
#include "log.h"
#include <stdatomic.h>

extern bool runtime_ready, verbose;
extern CRITICAL_SECTION lock;
extern DWORD init_actor, act_out_performer, sprite_setup, mount_scope;
extern char *saved_game_root;

void *actor_class(void *actor);
void *allocate(size_t count, size_t size);
void release(void *p);
bool equal(const char *a, const char *b);
void report(const char *event, const char *subject, const char *detail, size_t value);
char *game_root(const WCHAR *host_path);
bool copy_path(char *out, size_t cap, const char *prefix, const char *path);
bool matches_path(const char *path, const char *dir);
bool matches_class(const char *a, const char *b);

typedef struct {
    LONG refs;
    const char **mounted_mods;
    size_t count, capacity;
    bool failed;
    dd_skin_pack_list packs;
} campaign;

extern _Atomic(campaign *) mounted;
campaign *pin_campaign(void);
void release_campaign(campaign *state);

typedef struct pack_cache {
    struct pack_cache *next;
    const dd_skin_pack *pack;
    handles anim_handles, merged_fx_handles;
    handle *idle_handle; // Alias of the corresponding owned anim handle.
    void *preview;
    bool loaded, failed, shared_ready;
    size_t shared_count;
    handle shared_last;
} pack_cache;

// A slot can override textures and Art without owning either sprite.
static inline pack_cache *anim_owner(pack_cache *s)
{
    return s && s->pack->anim_count ? s : NULL;
}

static inline pack_cache *fx_owner(pack_cache *s)
{
    return s && s->pack->fx_count ? s : NULL;
}

static inline handles *local_fx_handles(void *object, pack_cache *s)
{
    return fx_owner(s) ? &s->merged_fx_handles : (handles *)AT(object, DD_ABI_CLASS_FX);
}

typedef struct {
    directory palette; // Owned copy, independent of game vector reallocations.
    pack_cache *skin;  // NULL for base entries.
    const char *anim_tex_dir;
} palette_binding;

typedef struct ClassSkinTable {
    struct ClassSkinTable *next;
    void *object;
    uint32_t hash;
    palette_binding *slots;
    size_t base_count, slot_count;
    int32_t fallback_palette;
    pack_cache *skins;
    void *node, *original_idle, *installed_idle;
} ClassSkinTable;

// The registry, caches and sprite ownership are protected by lock.
extern ClassSkinTable *classes;
extern struct binding *bindings;
ClassSkinTable *registered_class(void *object);
ClassSkinTable *registered_base_class(const char *id);
pack_cache *lookup(const ClassSkinTable *c, int32_t index);
size_t palette_count(const directories *v);
int32_t checked_palette(const ClassSkinTable *c, int32_t index);
void clear_registry(void);

size_t handle_count(const handles *v);
bool same_handle(const handle *a, const handle *b);
void *skeleton(handle *h);
void release_handle(handle *h);
bool has_fx(const handles *v, const char *name);
bool ensure_pack_loaded(void *object, pack_cache *s);
pack_cache *owner(void *sprite);
void destroy_sprite(void **slot);
const void *step_slot(void *sprite, void *actor, uint32_t key);
void *ensure_fx_sprite(void *actor, void *object, pack_cache *s);
void clear_bindings(void);
void release_skins(ClassSkinTable *c);

enum { STOCK_DIR_CAP = DD_ABI_DIRECTORY_CAP + sizeof("anim/") };
void restore_previews(ClassSkinTable *retired);
void *ui_node(uint32_t hash);
void *performer_mode(void *object, void *performer);
