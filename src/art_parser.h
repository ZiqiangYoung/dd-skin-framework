#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DD_ART_COMBAT, DD_ART_RIPOSTE, DD_ART_MOVE
} dd_art_skill_kind;

typedef struct {
    dd_art_skill_kind kind;
    bool has_level;
    uint32_t level;
    const char *id, *anim, *fx;
    const char *targfx, *targheadfx, *targchestfx;
    const char *misstargfx, *misstargheadfx, *misstargchestfx;
    bool has_area_pos_offset, has_target_area_pos_offset;
    float area_pos_offset[2], target_area_pos_offset[2];
} dd_art_skill;

typedef struct {
    bool has_act_out_display;
    const char *attack_friendly_anim, *attack_friendly_fx;
    const char *attack_friendly_targchestfx, *attack_friendly_sfx;
    const char *deathfx;
    size_t skill_count;
    dd_art_skill skills[];
} dd_skin_art_table;

// One caller-owned allocation holds the immutable table and its strings.
// Input need not be NUL-terminated and may be discarded immediately.
// Within a record the last field wins. Repeated (kind, id) records, even at
// different levels, are rejected because lookup has no level argument.
// The optional error receives a static diagnostic on failure and NULL on success.
typedef void *(*dd_art_allocate)(void *context, size_t bytes);
const dd_skin_art_table *dd_art_parse_ex(const char *text, size_t size,
                                         dd_art_allocate allocate, void *context,
                                         const char **error);
const dd_skin_art_table *dd_art_parse(const char *text, size_t size,
                                      dd_art_allocate allocate, void *context);

// IDs are case-sensitive. NULL means no override. On a hit every absent FX
// is "" (explicit removal). The legacy lookup only accepts an unambiguous ID
// across all kinds. Use the typed lookup when the caller knows the kind.
const dd_art_skill *dd_art_find_skill_of_kind(const dd_skin_art_table *art,
                                               const char *skill_id, dd_art_skill_kind kind);
const dd_art_skill *dd_art_find_skill(const dd_skin_art_table *art, const char *skill_id);
