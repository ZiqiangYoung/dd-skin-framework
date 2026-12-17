#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "log.h"
#else
#define _XOPEN_SOURCE 700
#include <errno.h>
#include <ftw.h>
#include <limits.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "skin_pack.h"
#include "game_abi.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
// The standalone PE test links the DLL's scanner object without log.o.
void dd_skin_log_utf8(const char *line)
{
    fprintf(stderr, "%s\n", line);
    abort(); // The real fixtures should produce no diagnostics.
}
#endif

static void same(const char *actual, const char *expected)
{
    if (!actual || strcmp(actual, expected)) {
        fprintf(stderr, "expected '%s', got '%s'\n", expected, actual ? actual : "(null)");
        abort();
    }
}

static void unexpected_diagnostic(void *context, const char *path, const char *message)
{
    (void)context;
    fprintf(stderr, "unexpected diagnostic at '%s': %s\n", path, message);
    abort();
}

static void *test_alloc(void *context, size_t size)
{
    void **owner = context;
    assert(!*owner);
    return *owner = malloc(size);
}

static const dd_art_skill *skill(const dd_skin_art_table *art, const char *id)
{
    const dd_art_skill *s = dd_art_find_skill(art, id);
    assert(s);
    same(s->id, id);
    return s;
}

static void test_parser(void)
{
    char text[] =
        "\xef\xbb\xbf// combat_skill: .id fake\r\n\tcommonfx : .deathfx death_small\n"
        "combat_skill: .icon \"a // b\" .id foo .anim \"with spaces\" .fx light // .fx fake\n"
        "  .targfx hit .targheadfx \"head\" .targchestfx chest .misstargfx miss\r\n"
        "  .misstargheadfx mh .misstargchestfx \"mc\" .area_pos_offset -12.5 +.25\n"
        "  .target_area_pos_offset \"1e2\" -3.0//no space\n"
        "armour: .id ignored .anim wrong .fx wrong\n"
        "riposte_skill: .id \"r\" .anim shield .targfx \"\" \r\n"
        "combat_move_skill: .anim idle .id move\n"
        "act_out_display: .attack_friendly_anim \"a\\\"b\" .attack_friendly_fx glow\n"
        " .attack_friendly_targchestfx thump .attack_friendly_sfx \"/char//a b\"";
    void *owner = NULL;
    const dd_skin_art_table *art = dd_art_parse(text, sizeof(text) - 1, test_alloc, &owner);
    memset(text, '!', sizeof(text));
    assert(art && art->skill_count == 3);
    assert(!dd_art_find_skill(art, "fo") && !dd_art_find_skill(art, "fooX"));
    assert(!dd_art_find_skill(art, "Foo") && !dd_art_find_skill(NULL, "foo"));
    assert(!dd_art_find_skill(art, "fake") && !dd_art_find_skill(art, "ignored"));
    const dd_art_skill *s = skill(art, "foo");
    assert(s->kind == DD_ART_COMBAT);
    same(s->anim, "with spaces");
    same(s->fx, "light");
    same(s->targfx, "hit");
    same(s->targheadfx, "head");
    same(s->targchestfx, "chest");
    same(s->misstargfx, "miss");
    same(s->misstargheadfx, "mh");
    same(s->misstargchestfx, "mc");
    assert(s->has_area_pos_offset && s->has_target_area_pos_offset);
    assert(s->area_pos_offset[0] == -12.5f && s->area_pos_offset[1] == 0.25f);
    assert(s->target_area_pos_offset[0] == 100 && s->target_area_pos_offset[1] == -3);
    s = skill(art, "r");
    assert(s->kind == DD_ART_RIPOSTE && !s->has_area_pos_offset);
    same(s->fx, "");
    same(s->targfx, "");
    same(s->targheadfx, "");
    same(s->targchestfx, "");
    same(s->misstargfx, "");
    same(s->misstargheadfx, "");
    same(s->misstargchestfx, "");
    s = skill(art, "move");
    assert(s->kind == DD_ART_MOVE && !s->has_target_area_pos_offset);
    same(s->anim, "idle");
    same(art->deathfx, "death_small");
    assert(art->has_act_out_display);
    same(art->attack_friendly_anim, "a\"b");
    same(art->attack_friendly_fx, "glow");
    same(art->attack_friendly_targchestfx, "thump");
    same(art->attack_friendly_sfx, "/char//a b");
    free(owner);

    owner = NULL;
    const char broken[] = "combat_skill: .id \"unclosed";
    assert(!dd_art_parse(broken, sizeof(broken) - 1, test_alloc, &owner) && !owner);
    art = dd_art_parse("", 0, test_alloc, &owner);
    assert(art && !art->skill_count && !dd_art_find_skill(art, "foo"));
    free(owner);
    puts("art parser PASS");
}

static void test_records(void)
{
    const char text[] =
        "riposte_skill: .id same .anim block .level 0\n"
        "combat_move_skill: .id same .anim step\n"
        "combat_skill: .id first .id \"same\" .level 1 .level \"3\" .anim a .anim \"b//c\""
        " .fx old .fx \"\" .targfx \"a\\\\b\\\"c\\q\"// \"unterminated comment\n"
        " .area_pos_offset 1 2 .area_pos_offset -.25 0 .unknown a b c\n"
        "combat_skill: .id first .anim \"a:b\" .fx a\\\\b\n"
        "commonfx: .deathfx old .deathfx new";
    void *owner = NULL;
    const char *error;
    const dd_skin_art_table *art = dd_art_parse_ex(text, sizeof(text) - 1, test_alloc, &owner, &error);
    assert(art && !error && art->skill_count == 4);
    assert(!art->has_act_out_display);
    assert(!dd_art_find_skill(art, "same"));
    const dd_art_skill *combat = dd_art_find_skill_of_kind(art, "same", DD_ART_COMBAT);
    const dd_art_skill *riposte = dd_art_find_skill_of_kind(art, "same", DD_ART_RIPOSTE);
    const dd_art_skill *move = dd_art_find_skill_of_kind(art, "same", DD_ART_MOVE);
    assert(combat && combat->has_level && combat->level == 3);
    assert(riposte && riposte->has_level && !riposte->level);
    assert(move && !move->has_level);
    same(combat->anim, "b//c");
    same(combat->fx, "");
    same(combat->targfx, "a\\b\"c\\q");
    assert(combat->has_area_pos_offset && combat->area_pos_offset[0] == -.25f &&
           combat->area_pos_offset[1] == 0);
    same(riposte->anim, "block");
    same(move->anim, "step");
    same(skill(art, "first")->anim, "a:b");
    same(skill(art, "first")->fx, "a\\\\b");
    same(art->deathfx, "new");
    assert(!dd_art_find_skill_of_kind(art, "first", DD_ART_RIPOSTE));
    assert(!dd_art_find_skill_of_kind(art, NULL, DD_ART_COMBAT));
    assert(!dd_art_find_skill_of_kind(NULL, "same", DD_ART_COMBAT));
    free(owner);

    static const char *const broken[] = {
        "combat_skill: .id x .anim a\ncombat_skill: .id x .anim b",
        "combat_skill: .id x .level 1\ncombat_skill: .id x .level 2",
        "combat_skill: .id x .level 0\ncombat_skill: .id x .level 0",
        "riposte_skill: .id x .level 1\nriposte_skill: .id x",
        "combat_move_skill: .id a\\b\ncombat_move_skill: .id x .id \"a\\\\b\"",
        "combat_skill: .id x .level -1", "combat_skill: .id x .level 4294967296",
        "combat_skill: .id x .level 1.5", "combat_skill: .id x .level \"\"",
        "combat_skill: .anim missing_id", "combat_skill: .id \"\"",
        "combat_skill: .id x .anim", "combat_skill: .id x .fx .anim y",
        "combat_skill: .id x .area_pos_offset 1 .anim b",
        "combat_skill: .id x .target_area_pos_offset 2 bad",
        "combat_skill: .id \"x\\\"", "combat_skill: .id \"x\"y",
        "combat_skill: .id x\"y\"", "combat_skill: .id \"x\ny\"",
        "combat_skill .id x", "combat_skill: .id x stray", ".anim x", ":",
        "unknown: .desc \"unclosed", "combat_skill: .id x .anim : a"
    };
    owner = NULL;
    for (size_t i = 0; i < sizeof(broken) / sizeof(*broken); ++i) {
        assert(!dd_art_parse_ex(broken[i], strlen(broken[i]), test_alloc, &owner, &error));
        assert(!owner && error && *error);
    }
    const char nul[] = "combat_skill: .id x\0 .anim wrong";
    assert(!dd_art_parse(nul, sizeof(nul) - 1, test_alloc, &owner) && !owner);
    puts("Art kinds, levels, last fields, escapes and invalid syntax PASS");
}

static void make_dir(const char *path)
{
#ifdef _WIN32
    assert(CreateDirectoryA(path, NULL));
#else
    assert(mkdir(path, 0700) == 0);
#endif
}

static void write_text(const char *path, const char *content)
{
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(content, 1, strlen(content), file) == strlen(content));
    assert(fclose(file) == 0);
}

typedef struct {
    const char *path, *message;
    bool seen;
} diagnostic;

static void capture(void *context, const char *path, const char *message)
{
    diagnostic *want = context;
    assert(path && *path && message && *message);
    if (strstr(path, want->path) && strstr(message, want->message))
        want->seen = true;
}

#define TINT "Tint/heroes/unit/"
#define TINT_ART TINT "unit.art.darkest"
static const char *const colour_roots[] = {"Tint", "Dye"};

static void check_inherited(const dd_skin_pack *p)
{
    assert(!p->anim_count && !p->anim && !p->idle_skel && !p->dead_skel);
}

static void check_dye(const dd_skin_pack *p)
{
    check_inherited(p);
    assert(p->mod_index == 1 && p->slot_count == 1);
    assert(!p->fx_count && !p->fx && !p->has_art && !p->art);
    same(p->pack_name, "Dye");
    same(p->slots[0].palette_dir, "Dye/heroes/unit/unit_A/");
    same(p->slots[0].anim_tex_dir, "Dye/heroes/unit/unit_A/anim/");
}

static void check_tint(bool fx, bool art)
{
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods_ex(".", colour_roots, 2, &list, unexpected_diagnostic, NULL));
    assert(list.count == 2);
    const dd_skin_pack *p = &list.packs[0];
    check_inherited(p);
    check_dye(&list.packs[1]);
    assert(p->mod_index == 0 && p->slot_count == 2);
    same(p->class_id, "unit");
    same(p->slots[0].logical_palette_dir, "heroes/unit/unit_A/");
    same(p->slots[0].logical_palette_dir, list.packs[1].slots[0].logical_palette_dir);
    same(p->slots[0].palette_dir, TINT "unit_A/");
    same(p->slots[0].anim_tex_dir, TINT "unit_A/Anim/");
    same(p->slots[1].anim_tex_dir, TINT "v2_unit_B/anim/");
    assert(p->fx_count == (size_t)fx && (p->fx != NULL) == fx);
    if (fx) {
        same(p->fx[0].name, "glow");
        same(p->fx[0].skel_path, TINT "fx/glow.skel");
        same(p->fx[0].atlas_path, TINT "fx/glow.atlas");
    }
    assert(p->has_art == art && (p->art != NULL) == art);
    if (art)
        same(skill(p->art, "strike")->fx, "glow");
    dd_skin_packs_free(&list);
}

static void rejected_tint(const char *path, const char *message)
{
    diagnostic want = {path, message, false};
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods_ex(".", colour_roots, 2, &list, capture, &want));
    assert(want.seen && list.count == 1);
    check_dye(&list.packs[0]); // Reuses the entry from the failed candidate.
    dd_skin_packs_free(&list);
}

static void test_recolours(void)
{
    const char *dirs[] = {
        "Tint", "Tint/heroes", "Tint/heroes/unit", TINT "unit_A", TINT "unit_A/Anim",
        TINT "v2_unit_B", TINT "v2_unit_B/anim",
        "Dye", "Dye/heroes", "Dye/heroes/unit", "Dye/heroes/unit/unit_A",
        "Dye/heroes/unit/unit_A/anim"
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); ++i)
        make_dir(dirs[i]);
    write_text(TINT "unit_A/Anim/body.png", "pixels");
    write_text(TINT "unit_A/unit_portrait_roster.png", "portrait");
    check_tint(false, false);
    puts("recolours inherit skeletons and keep identical logical slots across MODs PASS");

    make_dir(TINT "fx");
    write_text(TINT "fx/glow.atlas", "glow.png");
    rejected_tint(TINT "fx/", "unpaired");
    write_text(TINT "fx/glow.skel", "");
    rejected_tint(TINT "fx/glow.png", "PNG missing");
    write_text(TINT "fx/glow.png", "fx");
    check_tint(true, false);
    write_text(TINT_ART, "combat_skill: .id \"broken");
    rejected_tint(TINT_ART, "quotes");
    write_text(TINT_ART, "combat_skill: .id strike .fx glow");
    check_tint(true, true);
    assert(remove(TINT "fx/glow.skel") == 0 && remove(TINT "fx/glow.atlas") == 0);
    make_dir(TINT "anim");
    write_text(TINT "anim/extra.png", "pixels");
    check_tint(false, true);
    puts("independent FX and Art without custom animation PASS");

    write_text(TINT "anim/idle.atlas", "body.png");
    rejected_tint(TINT "anim/", "unpaired");
    write_text(TINT "anim/idle.skel", "");
    rejected_tint(TINT "anim/", "combat or walk");
    assert(remove(TINT "anim/idle.atlas") == 0);
    rejected_tint(TINT "anim/", "unpaired");
    puts("broken optional layers reject only their own candidate PASS");
}

#ifndef _WIN32
#define HERO "mods/Mixed 英雄/Heroes/Real_Class/"
#define SLOT(letter) HERO "real_class_" letter "/"

static void make_slot(const char *path)
{
    char child[256];
    make_dir(path);
    snprintf(child, sizeof(child), "%sAnim", path);
    make_dir(child);
    snprintf(child, sizeof(child), "%sAnim/idle.png", path);
    write_text(child, "shared");
    snprintf(child, sizeof(child), "%sReal_Class_portrait_roster.png", path);
    write_text(child, "shared portrait");
}

static const char *const mixed_roots[] = {"mods/Mixed 英雄"};
static const char *const ordered_roots[] = {"mods/before", "mods/middle", "mods/z-last"};

static void test_slot_names(void)
{
    // All aliases point to a complete slot. Only the name determines eligibility.
    const char *valid[] = {
        HERO "real_class_X_real_class_C", HERO "skin pack real_class_B",
        HERO "作者-real_class_Z", HERO "无分隔real_class_A",
    };
    const char *invalid[] = {
        HERO "real_class_", HERO "real_class_a", HERO "real_class_0", HERO "real_class_AA",
        HERO "real_class_A_extra", HERO "real_class_A.bak", HERO "real_class-A",
        HERO "prefix_other_A", HERO "prefix_REAL_CLASS_A", HERO "prefix_real_class_字",
    };
    const size_t count = sizeof(valid) / sizeof(*valid);
    for (size_t i = 0; i < count; ++i)
        assert(symlink("real_class_A", valid[i]) == 0);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        assert(symlink("real_class_A", invalid[i]) == 0);
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods_ex(".", mixed_roots, 1, &list, unexpected_diagnostic, NULL) && list.count == 1);
    assert(list.packs[0].slot_count == count + 1);
    same(list.packs[0].slots[0].palette_dir, SLOT("A"));
    for (size_t i = 0; i < count; ++i) {
        char path[256];
        snprintf(path, sizeof(path), "%s/", valid[i]);
        same(list.packs[0].slots[i + 1].palette_dir, path);
        assert(unlink(valid[i]) == 0);
    }
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        assert(unlink(invalid[i]) == 0);
    dd_skin_packs_free(&list);
    puts("class suffix, arbitrary prefixes and uppercase slot letters PASS");
}

static void test_synthetic(void)
{
    dd_skin_pack_list list;
    make_dir("mods");
    make_dir("mods/Mixed 英雄");
    make_dir("mods/Mixed 英雄/Heroes");
    make_dir("mods/Mixed 英雄/Heroes/Empty");
    make_dir(HERO);
    make_dir(HERO "Anim");
    make_dir(HERO "FX");
    write_text(HERO "Anim/Real_Class.sprite.idle.SKEL", "");
    write_text(HERO "Anim/Real_Class.sprite.idle.ATLAS", "\nidle.png\nsize: 1,1\nregion.png\n");
    write_text(HERO "Anim/walk.skel", "");
    write_text(HERO "Anim/walk.atlas", "idle.png\n");
    write_text(HERO "Anim/combat.skel", "");
    write_text(HERO "Anim/combat.atlas", "idle.png");
    make_slot(SLOT("A"));
    test_slot_names();
    make_slot(SLOT("C"));
    make_slot(SLOT("B"));
    // Only atlas pages need to be readable. A and B are byte-for-byte identical.
    write_text(SLOT("C") "Anim/unused.png", "");
    assert(chmod(SLOT("C") "Anim/unused.png", 0) == 0);
    assert(chmod(SLOT("C") "Real_Class_portrait_roster.png", 0) == 0);
    assert(dd_skin_packs_scan_mods_ex(".", mixed_roots, 1, &list, unexpected_diagnostic, NULL));
    assert(list.count == 1);
    const dd_skin_pack *p = list.packs;
    same(p->pack_name, "Mixed 英雄");
    same(p->class_id, "real_class");
    assert(p->anim_count == 3 && !p->fx_count && !p->has_art && !p->art);
    same(p->idle_skel, HERO "Anim/Real_Class.sprite.idle.SKEL");
    assert(!p->dead_skel);
    same(p->anim[0].atlas_path, HERO "Anim/Real_Class.sprite.idle.ATLAS");
    const char *expected[] = {SLOT("A"), SLOT("B"), SLOT("C")};
    assert(p->slot_count == sizeof(expected) / sizeof(*expected));
    for (size_t i = 0; i < p->slot_count; ++i) {
        char path[256];
        same(p->slots[i].palette_dir, expected[i]);
        snprintf(path, sizeof(path), "%sAnim/", expected[i]);
        same(p->slots[i].anim_tex_dir, path);
    }
    dd_skin_packs_free(&list);
    assert(!list.packs && !list.count && !list.storage);
    dd_skin_packs_free(&list);

    write_text(HERO "Real_Class.art.darkest", "combat_skill: .id \"broken");
    diagnostic want = {HERO "Real_Class.art.darkest", "quotes", false};
    assert(dd_skin_packs_scan_mods_ex(".", mixed_roots, 1, &list, capture, &want) && want.seen);
    assert(!list.packs && !list.count && !list.storage);
    puts("identical slots, independent texture paths and cleanup PASS");
}

#define MIDDLE "mods/middle/heroes/"
#define CUSTOM MIDDLE "custom/"
#define ANIM CUSTOM "anim/"
#define FX CUSTOM "fx/"
#define TEX(slot) CUSTOM "custom_" slot "/anim/"
#define ART CUSTOM "custom.art.darkest"

static void make_basic_hero(const char *path)
{
    char cwd[PATH_MAX], slot[128];
    assert(getcwd(cwd, sizeof(cwd)));
    make_dir(path);
    assert(chdir(path) == 0);
    make_dir("anim");
    write_text("anim/idle.skel", "");
    write_text("anim/idle.atlas", "body.png");
    write_text("anim/combat.skel", "");
    write_text("anim/combat.atlas", "body.png");
    write_text("anim/walk.skel", "");
    write_text("anim/walk.atlas", "body.png");
    snprintf(slot, sizeof(slot), "%s_A", strrchr(path, '/') + 1);
    make_dir(slot);
    assert(chdir(slot) == 0);
    make_dir("anim");
    write_text("anim/body.png", "pixels");
    assert(chdir(cwd) == 0);
}

#define MIXED "game/mods/Mixed 英雄/"
#define CLASSES MIXED "heroes/"

static void test_mod_candidates(void)
{
    const char *roots[] = {"mods/UI/", "mods/Mixed 英雄"};
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods_ex("game", NULL, 0, &list, unexpected_diagnostic, NULL));
    assert(!list.count && !list.packs && !list.storage);
    assert(!dd_skin_packs_scan_mods_ex("game", NULL, 1, &list, NULL, NULL));
    assert(!list.count && !list.packs && !list.storage);

    make_dir("game");
    make_dir("game/mods");
    make_dir("game/mods/UI");
    make_dir("game/mods/UI/panels");
    assert(symlink("missing", "game/mods/UI/unrelated") == 0);
    make_dir(MIXED);
    make_dir(MIXED "trinkets");
    make_dir(CLASSES);

    // A definition wins even over a complete skin with malformed Art.
    make_basic_hero(CLASSES "new_class");
    write_text(CLASSES "new_class/NEW_Class.InFo.DARKEST", "");
    write_text(CLASSES "new_class/new_class.art.darkest", "combat_skill: .id \"broken");
    assert(symlink("missing", CLASSES "new_class/fx") == 0);
    // Class assets are irrelevant if none of the named slots has an anim directory.
    make_dir(CLASSES "Portrait");
    make_dir(CLASSES "Portrait/portrait_A");
    write_text(CLASSES "Portrait/portrait_A/portrait_portrait_roster.png", "portrait");
    make_dir(CLASSES "Portrait/portrait_B");
    write_text(CLASSES "Portrait/portrait_B/anim", "file");
    make_dir(CLASSES "Portrait/anim");
    write_text(CLASSES "Portrait/anim/idle.skel", "");
    assert(symlink("missing", CLASSES "Portrait/anim/unused") == 0);
    // A global animation fix has no native slot, even with these lookalikes.
    make_dir(CLASSES "fix");
    make_dir(CLASSES "fix/anim");
    write_text(CLASSES "fix/anim/idle.skel", "");
    make_dir(CLASSES "fix/fx");
    write_text(CLASSES "fix/fx/glow.atlas", "broken");
    write_text(CLASSES "fix/fix.art.darkest", "combat_skill: .id \"broken");
    make_dir(CLASSES "fix/prefix_fix_a");
    make_dir(CLASSES "fix/prefix_fix_a/anim");
    make_dir(CLASSES "fix/fix_AA");
    make_dir(CLASSES "fix/other_A");
    write_text(CLASSES "fix/fix_B", "");
    make_dir(CLASSES "ui");
    write_text(CLASSES "ui/ui_guild_header.png", "header");
    assert(dd_skin_packs_scan_mods_ex("game/", roots, 2, &list, unexpected_diagnostic, NULL));
    assert(!list.count && !list.packs && !list.storage);
    puts("class definitions, portrait-only slots and slotless global edits skipped PASS");

    make_basic_hero(CLASSES "hero");
    assert(rename(CLASSES "hero", CLASSES "Hero") == 0);
    write_text(CLASSES "Hero/other.info.darkest", "");
    make_dir(CLASSES "sibling");
    make_dir(CLASSES "sibling/sibling_A");
    make_dir(CLASSES "sibling/sibling_A/anim");
    // Inherited skeletons have no local atlas to validate against.
    assert(symlink("missing", CLASSES "sibling/sibling_A/anim/unused") == 0);
    assert(dd_skin_packs_scan_mods_ex("game", roots, 2, &list, unexpected_diagnostic, NULL));
    assert(list.count == 2 && list.packs[0].mod_index == 1 && list.packs[1].mod_index == 1);
    same(list.packs[0].class_id, "hero");
    same(list.packs[0].pack_name, "Mixed 英雄");
    same(list.packs[0].slots[0].logical_palette_dir, "heroes/Hero/hero_A/");
    same(list.packs[0].slots[0].palette_dir, "mods/Mixed 英雄/heroes/Hero/hero_A/");
    same(list.packs[1].class_id, "sibling");
    check_inherited(&list.packs[1]);
    dd_skin_packs_free(&list);

    // A missing anim directory or a missing page invalidates only this class.
    make_dir(CLASSES "Hero/hero_B");
    diagnostic want = {"mods/Mixed 英雄/heroes/Hero/hero_B/", "missing slot anim", false};
    assert(dd_skin_packs_scan_mods_ex("game", roots, 2, &list, capture, &want));
    assert(want.seen && list.count == 1 && list.packs[0].mod_index == 1);
    same(list.packs[0].class_id, "sibling");
    same(list.packs[0].slots[0].logical_palette_dir, "heroes/sibling/sibling_A/");
    dd_skin_packs_free(&list);
    make_dir(CLASSES "Hero/hero_B/anim");
    want = (diagnostic){"hero_B/anim/body.png", "PNG missing", false};
    assert(dd_skin_packs_scan_mods_ex("game", roots, 2, &list, capture, &want));
    assert(want.seen && list.count == 1 && list.packs[0].slot_count == 1);
    same(list.packs[0].class_id, "sibling");
    check_inherited(&list.packs[0]);
    dd_skin_packs_free(&list);
    write_text(CLASSES "Hero/hero_B/anim/body.png", "pixels");
    assert(dd_skin_packs_scan_mods_ex("game", roots, 2, &list, unexpected_diagnostic, NULL));
    assert(list.count == 2 && list.packs[0].slot_count == 2);
    same(list.packs[0].slots[1].logical_palette_dir, "heroes/Hero/hero_B/");
    dd_skin_packs_free(&list);
    puts("mixed MOD classification and atomic class validation PASS");
}

static void rejected_mod_class(const char *path, const char *message)
{
    const char *roots[] = {"mods/middle/", "mods/z-last", "mods/before"};
    diagnostic want = {path, message, false};
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods_ex(".", roots, 3, &list, capture, &want));
    assert(want.seen && list.count == 3);
    same(list.packs[0].class_id, "sibling");
    same(list.packs[1].pack_name, "z-last");
    same(list.packs[2].pack_name, "before");
    for (size_t i = 0; i < list.count; ++i)
        assert(list.packs[i].mod_index == i && list.packs[i].slot_count == 1);
    dd_skin_packs_free(&list);
}

// Valid packs sort before and after the damaged class. A second hero must
// survive the same pack's failure even when it reuses the rejected entry.
static void survivors(const char *path, const char *message)
{
    rejected_mod_class(path, message);
    dd_skin_pack_list list;
    diagnostic want = {path, message, false};
    assert(dd_skin_packs_scan_mods_ex(".", ordered_roots, 3, &list, capture, &want));
    assert(want.seen && list.count == 3);
    same(list.packs[0].pack_name, "before");
    same(list.packs[1].pack_name, "middle");
    same(list.packs[1].class_id, "sibling");
    same(list.packs[2].pack_name, "z-last");
    for (size_t i = 0; i < list.count; ++i) {
        const dd_skin_pack *p = &list.packs[i];
        assert(!p->has_art && !p->art && p->slot_count == 1 && p->anim_count == 3);
        assert(!p->dead_skel);
        assert(strstr(p->idle_skel, p->pack_name) && strstr(p->slots[0].anim_tex_dir, p->class_id));
    }
    dd_skin_packs_free(&list);
}

static void test_dead_skel(void)
{
    dd_skin_pack_list list;
    write_text(ANIM "undead.skel", "");
    write_text(ANIM "undead.atlas", "body.png");
    assert(dd_skin_packs_scan_mods(".", ordered_roots, 3, &list) && list.count == 4);
    assert(!list.packs[1].dead_skel);
    dd_skin_packs_free(&list);

    write_text(ANIM "custom.sprite.dead.skel", "");
    write_text(ANIM "custom.sprite.dead.atlas", "body.png");
    assert(dd_skin_packs_scan_mods(".", ordered_roots, 3, &list) && list.count == 4);
    same(list.packs[1].dead_skel, ANIM "custom.sprite.dead.skel");
    same(list.packs[1].idle_skel, ANIM "idle.skel");
    dd_skin_packs_free(&list);

    write_text(ANIM "dead.skel", "");
    write_text(ANIM "dead.atlas", "body.png");
    survivors(ANIM, "multiple dead skeletons");
    assert(unlink(ANIM "custom.sprite.dead.skel") == 0);
    assert(unlink(ANIM "custom.sprite.dead.atlas") == 0);
    assert(dd_skin_packs_scan_mods(".", ordered_roots, 3, &list) && list.count == 4);
    same(list.packs[1].dead_skel, ANIM "dead.skel");
    dd_skin_packs_free(&list);
    assert(unlink(ANIM "dead.skel") == 0 && unlink(ANIM "dead.atlas") == 0);
    assert(unlink(ANIM "undead.skel") == 0 && unlink(ANIM "undead.atlas") == 0);
    puts("optional dead skeleton discovery and duplicate rejection PASS");
}

static void test_oom(void)
{
    // A sparse file larger than this process's temporary address-space limit
    // makes the middle class fail allocation after a valid pack was scanned.
    struct rlimit saved;
    assert(getrlimit(RLIMIT_AS, &saved) == 0);
    struct rlimit limited = saved;
    if (limited.rlim_cur > 64 * 1024 * 1024)
        limited.rlim_cur = 64 * 1024 * 1024;
    assert(truncate(ART, 128 * 1024 * 1024) == 0);
    assert(setrlimit(RLIMIT_AS, &limited) == 0);
    diagnostic want = {".", "allocation failed", false};
    dd_skin_pack_list list;
    bool ok = dd_skin_packs_scan_mods_ex(".", ordered_roots, 3, &list, capture, &want);
    assert(setrlimit(RLIMIT_AS, &saved) == 0);
    assert(truncate(ART, 0) == 0);
    assert(!ok && want.seen && !list.count && !list.packs && !list.storage);
    puts("fatal allocation failure cleanup PASS");
}

static void test_isolation(void)
{
    dd_skin_pack_list list;
    make_dir("mods");
    make_dir("mods/before");
    make_dir("mods/before/heroes");
    make_basic_hero("mods/before/heroes/a");
    make_dir("mods/middle");
    make_dir(MIDDLE);
    make_basic_hero(MIDDLE "custom");
    make_basic_hero(MIDDLE "sibling");
    make_dir("mods/z-last");
    make_dir("mods/z-last/heroes");
    make_basic_hero("mods/z-last/heroes/z");
    test_dead_skel();
    assert(symlink("nowhere", CUSTOM "custom_bad") == 0);
    survivors(CUSTOM "custom_bad", "cannot inspect");
    assert(unlink(CUSTOM "custom_bad") == 0);
    write_text(ART, "combat_skill: .id \"broken");
    survivors(ART, "quotes");
    write_text(ART, "combat_skill: .id x .level 2\ncombat_skill: .id x .level 3");
    survivors(ART, "duplicate");
    test_oom();
    // A clip may live inside a differently named skeleton.
    write_text(ART, "combat_skill: .id x .anim extra_clip");
    if (geteuid()) {
        assert(chmod(ART, 0) == 0);
        survivors(ART, "cannot open file");
        assert(chmod(ART, 0600) == 0);
    }
    write_text(ANIM "WALK.skel", "");
    write_text(ANIM "unrelated.atlas", "body.png");
    survivors(ANIM "walk.atlas", "multiple skeletons");
    assert(unlink(ANIM "WALK.skel") == 0 && unlink(ANIM "unrelated.atlas") == 0);
    write_text(ANIM "second.IDLE.SKEL", "");
    survivors(ANIM, "multiple idle");
    write_text(ANIM "second.IDLE.atlas", "body.png");
    survivors(ANIM, "multiple idle");
    assert(unlink(ANIM "second.IDLE.SKEL") == 0);
    assert(unlink(ANIM "second.IDLE.atlas") == 0);
    assert(rename(ANIM "walk.skel", ANIM "other.skel") == 0);
    assert(rename(ANIM "walk.atlas", ANIM "other.atlas") == 0);
    survivors(ANIM, "combat or walk");
    assert(rename(ANIM "other.skel", ANIM "walk.skel") == 0);
    assert(rename(ANIM "other.atlas", ANIM "walk.atlas") == 0);
    write_text(ANIM "walk.atlas", " \r\n");
    survivors(ANIM "walk.atlas", "no PNG pages");
    write_text(ANIM "walk.atlas", "body.png\n\n../escape.png\n");
    survivors(ANIM "walk.atlas", "local filename");
    write_text(ANIM "walk.atlas", "body.png\n\nbroken.atlas");
    survivors(ANIM "walk.atlas", "expected a PNG");
    write_text(ANIM "walk.atlas",
               "\xef\xbb\xbf\r\nbody.png\r\nsize: 16,16\r\nregion.png\r\n \t\r\n"
               "\r\n second.png \r\nformat: RGBA8888");
    write_text(TEX("A") "SECOND.png", "wrong spelling");
    survivors(TEX("A") "second.png", "PNG missing");
    make_dir(CUSTOM "custom_B");
    make_dir(TEX("B"));
    write_text(TEX("B") "body.png", "pixels");
    write_text(TEX("B") "second.png", "more");
    survivors(TEX("A") "second.png", "PNG missing");
    write_text(TEX("A") "second.png", "more");
    if (geteuid()) {
        assert(chmod(TEX("A") "body.png", 0) == 0);
        survivors(TEX("A") "body.png", "cannot open file");
        assert(chmod(TEX("A") "body.png", 0600) == 0);
    }
    make_dir(FX);
    write_text(FX "glow.skel", "");
    write_text(FX "glow.atlas", "glow.png\nsize: 16,16\n\nglow2.png");
    write_text(FX "glow.png", "fx");
    survivors(FX "glow2.png", "PNG missing");
    write_text(FX "glow2.png", "fx2");
    if (geteuid()) {
        assert(chmod(FX "glow2.png", 0) == 0);
        survivors(FX "glow2.png", "cannot open file");
        assert(chmod(FX "glow2.png", 0600) == 0);
    }
    assert(dd_skin_packs_scan_mods(".", ordered_roots, 3, &list) && list.count == 4);
    assert(list.packs[1].fx_count == 1 && list.packs[1].slot_count == 2);
    same(skill(list.packs[1].art, "x")->anim, "extra_clip");
    dd_skin_packs_free(&list);
    puts("isolated pack, class, file, idle, animation and multi-page failures PASS");
}

static void make_long_png(char *path, const char *prefix, size_t bytes)
{
    size_t n = strlen(prefix);
    const size_t ext = sizeof(".png") - 1;
    assert(bytes >= n + 1 + ext && bytes <= 256);
    memcpy(path, prefix, n);
    memset(path + n, 'p', bytes - n - ext);
    strcpy(path + bytes - ext, ".png");
    assert(strlen(path) == bytes);
    write_text(path, "pixels");
}

static void test_mod_root_limits(void)
{
    // Point several prefixes at the same valid skin. Both the longest atlas
    // and PNG have 26 bytes after the normalized prefix.
    char root[DD_ABI_DIRECTORY_CAP];
    const char *roots[] = {root, "mods/z-last"};
    dd_skin_pack_list list;
    for (size_t bytes = DD_ABI_RESOURCE_CAP - 1; bytes <= DD_ABI_RESOURCE_CAP; ++bytes) {
        size_t n = bytes - strlen("/heroes/a/anim/combat.atlas");
        memset(root, 'r', n);
        root[n] = 0;
        assert(symlink("mods/before", root) == 0);
        if (bytes < DD_ABI_RESOURCE_CAP) {
            assert(dd_skin_packs_scan_mods_ex(".", roots, 2, &list, unexpected_diagnostic, NULL));
            assert(list.count == 2 && list.packs[0].mod_index == 0);
        } else {
            diagnostic want = {root, "path exceeds 255", false};
            assert(dd_skin_packs_scan_mods_ex(".", roots, 2, &list, capture, &want));
            assert(want.seen && list.count == 1 && list.packs[0].mod_index == 1);
        }
        dd_skin_packs_free(&list);
    }

    // A recolour only needs the directory limit, including the slot's anim/.
    memset(root, 'd', sizeof(root));
    root[200] = 0;
    make_dir(root);
    root[200] = '/';
    root[401] = 0;
    make_dir(root);
    root[401] = '/';
    for (size_t bytes = DD_ABI_DIRECTORY_CAP - 1; bytes <= DD_ABI_DIRECTORY_CAP; ++bytes) {
        size_t n = bytes - strlen("/heroes/unit/unit_A/anim/");
        root[n] = 0;
        assert(symlink("../../../Dye", root) == 0);
        if (bytes < DD_ABI_DIRECTORY_CAP) {
            assert(dd_skin_packs_scan_mods_ex(".", roots, 2, &list, unexpected_diagnostic, NULL));
            assert(list.count == 2 && strlen(list.packs[0].slots[0].anim_tex_dir) == bytes);
            check_inherited(&list.packs[0]);
        } else {
            diagnostic want = {root, "palette directory with anim/ exceeds 511", false};
            assert(dd_skin_packs_scan_mods_ex(".", roots, 2, &list, capture, &want));
            assert(want.seen && list.count == 1 && list.packs[0].mod_index == 1);
        }
        dd_skin_packs_free(&list);
        root[n] = 'd';
    }
    // The added slash makes the MOD directory itself 512 bytes.
    root[sizeof(root) - 1] = 0;
    assert(symlink("../../mods/before", root) == 0);
    diagnostic want = {root, "directory exceeds 511", false};
    assert(dd_skin_packs_scan_mods_ex(".", roots, 2, &list, capture, &want));
    assert(want.seen && list.count == 1 && list.packs[0].mod_index == 1);
    dd_skin_packs_free(&list);
    puts("MOD prefix included in resource and directory limits PASS");
}

static void test_paths(void)
{
    char path[300], skel[300], atlas[300];
    dd_skin_pack_list list;
    // Reuse the other valid classes from test_isolation. Both page names
    // below fit the filesystem even when the game's final path does not.
    make_long_png(path, FX "光", 255);
    write_text(FX "glow.atlas", path + strlen(FX));
    assert(dd_skin_packs_scan_mods(".", ordered_roots, 3, &list) && list.count == 4);
    dd_skin_packs_free(&list);
    make_long_png(path, FX "光", 256);
    write_text(FX "glow.atlas", path + strlen(FX));
    survivors(path, "PNG path exceeds 255");
    write_text(FX "glow.atlas", "glow.png");

    make_dir(CUSTOM "xcustom_C");
    make_dir(CUSTOM "xcustom_C/anim/");
    write_text(CUSTOM "xcustom_C/anim/body.png", "pixels");
    make_long_png(path, TEX("A") "色", 255);
    write_text(ANIM "walk.atlas", path + strlen(TEX("A")));
    make_long_png(path, TEX("B") "色", 255);
    make_long_png(path, CUSTOM "xcustom_C/anim/色", 256);
    survivors(path, "PNG path exceeds 255");
    write_text(ANIM "walk.atlas", "body.png");

    const char *dirs[] = {ANIM, FX};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); ++i) {
        for (size_t bytes = 255; bytes <= 257; ++bytes) {
            size_t n = strlen(dirs[i]);
            memcpy(atlas, dirs[i], n);
            size_t stem_length = bytes - (sizeof(".atlas") - 1);
            memset(atlas + n, 'x', stem_length - n);
            strcpy(atlas + stem_length, ".atlas");
            strcpy(skel, atlas);
            strcpy(skel + stem_length, ".skel");
            assert(strlen(skel) == bytes - 1 && strlen(atlas) == bytes);
            write_text(skel, "");
            write_text(atlas, i ? "glow.png" : "body.png");
            if (bytes == 255) {
                assert(dd_skin_packs_scan_mods(".", ordered_roots, 3, &list) && list.count == 4);
                const dd_skin_pack *p = &list.packs[1];
                assert(i ? p->fx_count == 2 : p->anim_count == 4);
                dd_skin_packs_free(&list);
            } else {
                survivors(dirs[i], "path exceeds 255");
            }
            assert(unlink(skel) == 0 && unlink(atlas) == 0);
        }
    }
    assert(unlink(ANIM "combat.skel") == 0);
    survivors(ANIM, "unpaired");
    assert(unlink(ANIM "combat.atlas") == 0);
    survivors(ANIM, "combat or walk");
    assert(unlink(ANIM "idle.skel") == 0 && unlink(ANIM "idle.atlas") == 0);
    assert(rename(ANIM "walk.skel", ANIM "random.skel") == 0);
    assert(rename(ANIM "walk.atlas", ANIM "random.atlas") == 0);
    survivors(ANIM, "missing idle");
    puts("UTF-8 resource path limits and incomplete skeletons PASS");
}

#endif

static const struct {
    const char *name, *id;
    size_t anim, fx;
} zimik[] = {
    {"ZIMIK-SKIN-Abomination", "abomination", 17, 0},
    {"ZIMIK-SKIN-Antiquarian", "antiquarian", 15, 3},
    {"ZIMIK-SKIN-Arbalest", "arbalest", 14, 2},
    {"ZIMIK-SKIN-Bounty_Hunter", "bounty_hunter", 14, 1},
    {"ZIMIK-SKIN-Crusader", "crusader", 14, 2},
    {"ZIMIK-SKIN-Flagellant", "flagellant", 13, 2},
    {"ZIMIK-SKIN-Grave_Robber", "grave_robber", 14, 4},
    {"ZIMIK-SKIN-Hellion", "hellion", 15, 0},
    {"ZIMIK-SKIN-Highwayman", "highwayman", 14, 0},
    {"ZIMIK-SKIN-Houndmaster", "houndmaster", 15, 7},
    {"ZIMIK-SKIN-Jester", "jester", 15, 4},
    {"ZIMIK-SKIN-Leper", "leper", 14, 0},
    {"ZIMIK-SKIN-Man-at-Arms", "man_at_arms", 14, 2},
    {"ZIMIK-SKIN-Musketeer", "musketeer", 15, 3},
    {"ZIMIK-SKIN-Occultist", "occultist", 14, 1},
    {"ZIMIK-SKIN-Plague_Doctor", "plague_doctor", 15, 3},
    {"ZIMIK-SKIN-Shieldbreaker", "shieldbreaker", 15, 2},
    {"ZIMIK-SKIN-Vestal", "vestal", 13, 3},
};

#define PACK_COUNT (sizeof(zimik) / sizeof(*zimik))

static void check_crusader(const dd_skin_pack *p)
{
    static const struct {
        const char *id, *anim, *target, *head, *chest;
    } expected[] = {
        {"smite", "attack_sword", "", "", "blood_splatter"},
        {"zealous_accusation", "attack_scroll", "", "", "SK2FX"},
        {"stunning_blow", "attack_stun", "", "stunning_blow_target", ""},
        {"bulwark_of_faith", "attack_heal", "", "", ""},
        {"battle_heal", "attack_banner", "inspiring_cry", "", ""},
        {"holy_lance", "attack_charge", "", "", "blood_splatter"},
        {"inspiring_cry", "attack_banner", "inspiring_cry", "", ""}
    };
    same(p->fx[0].name, "SK2FX");
    same(p->fx[0].skel_path, "mods/ZIMIK-SKIN-Crusader/heroes/crusader/fx/crusader.sprite.SK2FX.skel");
    same(p->fx[1].name, "inspiring_cry");
    const size_t combat_count = sizeof(expected) / sizeof(*expected);
    assert(p->art->skill_count == combat_count + 1); // Plus the move skill below.
    for (size_t i = 0; i < combat_count; ++i) {
        const dd_art_skill *s = skill(p->art, expected[i].id);
        assert(s->kind == DD_ART_COMBAT);
        same(s->anim, expected[i].anim);
        same(s->fx, "");
        same(s->targfx, expected[i].target);
        same(s->targheadfx, expected[i].head);
        same(s->targchestfx, expected[i].chest);
        same(s->misstargfx, "");
        same(s->misstargheadfx, "");
        same(s->misstargchestfx, "");
        assert(!s->has_area_pos_offset && !s->has_target_area_pos_offset);
    }
    const dd_art_skill *move = skill(p->art, "move");
    assert(move->kind == DD_ART_MOVE);
    same(move->anim, "idle");
    same(p->art->attack_friendly_anim, "attack_sword");
    same(p->art->attack_friendly_fx, "smite");
    same(p->art->attack_friendly_targchestfx, "blood_splatter");
    same(p->art->attack_friendly_sfx, "/char/ally/crusader_smite");
    same(p->art->deathfx, "death_medium");
}

static void check_skeletons(const dd_skin_skeleton *items, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        assert(strstr(items[i].skel_path, ".skel") && strstr(items[i].atlas_path, ".atlas"));
        if (i)
            assert(strcmp(items[i - 1].skel_path, items[i].skel_path) < 0);
    }
}

// The main loop checks sort order separately. Select class-specific fixtures by ID.
static const dd_skin_pack *zimik_class(const dd_skin_pack_list *list, const char *id)
{
    for (size_t i = 0; i < list->count; ++i) {
        if (!strcmp(list->packs[i].class_id, id))
            return &list->packs[i];
    }
    fprintf(stderr, "Missing ZIMIK class %s\n", id);
    abort();
}

static void check_zimik(const char *root)
{
    // Campaign order is deliberately the reverse of directory order.
    char paths[PACK_COUNT][128];
    const char *roots[PACK_COUNT];
    for (size_t i = 0; i < PACK_COUNT; ++i) {
        snprintf(paths[i], sizeof(paths[i]), "mods/%s%s", zimik[i].name, i % 2 ? "/" : "");
        roots[PACK_COUNT - 1 - i] = paths[i];
    }
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods_ex(root, roots, PACK_COUNT, &list, unexpected_diagnostic, NULL));
    memset(paths, '!', sizeof(paths)); // Result strings must outlive the inputs.
    assert(PACK_COUNT == 18 && list.count == PACK_COUNT);
    for (size_t i = 0; i < list.count; ++i) {
        const dd_skin_pack *p = &list.packs[PACK_COUNT - 1 - i];
        assert(p->mod_index == PACK_COUNT - 1 - i);
        same(p->pack_name, zimik[i].name);
        same(p->class_id, zimik[i].id);
        assert(p->anim_count == zimik[i].anim && p->fx_count == zimik[i].fx);
        check_skeletons(p->anim, p->anim_count);
        check_skeletons(p->fx, p->fx_count);
        bool hound = !strcmp(p->class_id, "houndmaster");
        assert(p->has_art == !hound && (p->art != NULL) == !hound);
        char path[256];
        snprintf(path, sizeof(path), "mods/%s/", p->pack_name);
        same(p->mod_root, path);
        snprintf(path, sizeof(path), "mods/%s/heroes/%s/anim/%s.sprite.idle.skel",
                 p->pack_name, p->class_id, p->class_id);
        same(p->idle_skel, path);
        assert(!p->dead_skel);
        assert(p->slot_count == 1);
        const dd_skin_slot *slot = &p->slots[0];
        snprintf(path, sizeof(path), "heroes/%s/ZIMIK_%s_A/", p->class_id, p->class_id);
        same(slot->logical_palette_dir, path);
        snprintf(path, sizeof(path), "mods/%s/heroes/%s/ZIMIK_%s_A/",
                 p->pack_name, p->class_id, p->class_id);
        same(slot->palette_dir, path);
        snprintf(path, sizeof(path), "mods/%s/heroes/%s/ZIMIK_%s_A/anim/",
                 p->pack_name, p->class_id, p->class_id);
        same(slot->anim_tex_dir, path);
        printf("%s anim=%zu fx=%zu slots=%zu art=%s\n", p->class_id, p->anim_count,
               p->fx_count, p->slot_count, p->has_art ? "yes" : "no");
    }
    const dd_skin_pack *abom = zimik_class(&list, "abomination");
    bool combat2 = false, transform2 = false;
    for (size_t i = 0; i < abom->anim_count; ++i) {
        combat2 |= !strcmp(abom->anim[i].name, "combat2");
        transform2 |= !strcmp(abom->anim[i].name, "attack_transform2");
    }
    assert(combat2 && transform2);
    const dd_art_skill *vapours = skill(zimik_class(&list, "antiquarian")->art, "fortifying_vapours");
    same(vapours->anim, "attack_heal");
    same(vapours->targfx, "fortifying_vapours_target");
    check_crusader(zimik_class(&list, "crusader"));
    const dd_skin_art_table *flagellant = zimik_class(&list, "flagellant")->art;
    same(skill(flagellant, "redeem")->anim, "attack_kuxsk5");
    assert(!skill(flagellant, "exsanguinate")->has_area_pos_offset);
    const dd_skin_art_table *maa = zimik_class(&list, "man_at_arms")->art;
    const dd_art_skill *riposte = skill(maa, "riposte1");
    assert(riposte->kind == DD_ART_RIPOSTE);
    same(riposte->fx, "");
    same(riposte->anim, "attack_shield");
    const dd_art_skill *bellow = skill(maa, "bellow");
    assert(bellow->has_area_pos_offset && bellow->area_pos_offset[0] == 100);
    assert(bellow->has_target_area_pos_offset && bellow->target_area_pos_offset[0] == -125);
    dd_skin_packs_free(&list);
    puts("ZIMIK 18/18 single-slot packs PASS");
}

#define WORKSHOP "workshop/content/262060/12345"

static void check_workshop(const char *root)
{
    char absolute[1024];
#ifdef _WIN32
    WCHAR native[1024];
    DWORD n = GetFullPathNameW(L"workshop\\content\\262060\\12345\\", ARRAYSIZE(native), native, NULL);
    assert(n && n < ARRAYSIZE(native));
    assert(WideCharToMultiByte(CP_UTF8, 0, native, -1, absolute, sizeof(absolute), NULL, NULL));
    assert(absolute[1] == ':' && absolute[2] == '\\');
#else
    char cwd[PATH_MAX];
    assert(getcwd(cwd, sizeof(cwd)));
    int n = snprintf(absolute, sizeof(absolute), "%s/" WORKSHOP, cwd);
    assert(n > 0 && (size_t)n + 1 < sizeof(absolute));
#endif
    const char *roots[] = {"mods\\ZIMIK-SKIN-Crusader\\\\", "mods/UI", absolute};
    dd_skin_pack_list list;
    assert(dd_skin_packs_scan_mods(root, roots, 3, &list) && list.count == 2);
    const dd_skin_pack *local = &list.packs[0], *remote = &list.packs[1];
    assert(local->mod_index == 0 && remote->mod_index == 2);
    same(local->mod_root, "mods/ZIMIK-SKIN-Crusader/");
    same(remote->pack_name, "12345");
    same(remote->class_id, "crusader");
    for (char *p = absolute; *p; ++p)
        if (*p == '\\')
            *p = '/';
    if (absolute[strlen(absolute) - 1] != '/')
        strcat(absolute, "/");
    same(remote->mod_root, absolute);
    assert(remote->slot_count == 1 && remote->fx_count == 2 && remote->has_art);
    const dd_skin_slot *slot = &remote->slots[0];
    same(slot->logical_palette_dir, local->slots[0].logical_palette_dir);
    char path[1200];
    snprintf(path, sizeof(path), "%sheroes/crusader/ZIMIK_crusader_A/", absolute);
    same(slot->palette_dir, path);
    strcat(path, "anim/");
    same(slot->anim_tex_dir, path);
    snprintf(path, sizeof(path), "%sheroes/crusader/anim/crusader.sprite.idle.skel", absolute);
    same(remote->idle_skel, path);
    snprintf(path, sizeof(path), "%sheroes/crusader/fx/crusader.sprite.SK2FX.atlas", absolute);
    same(remote->fx[0].atlas_path, path);
    dd_skin_packs_free(&list);
    puts("relative and absolute MOD roots, priority gaps and shared logical palettes PASS");
}

static void test_common(void)
{
    test_parser();
    test_records();
    test_recolours();
}

#ifdef _WIN32
int main(void)
{
    // The test runner links the packs in the isolated Proton working directory.
    test_common();
    check_zimik("测试 Game");
    check_workshop("测试 Game");
    puts("skin pack tests PASS");
    return 0;
}
#else
static int cleanup(const char *path, const struct stat *st, int type, struct FTW *info)
{
    (void)st;
    (void)type;
    (void)info;
    return remove(path);
}

static bool test_native(const char *skins_root)
{
    test_common();
    test_mod_candidates();
    make_dir("synthetic");
    assert(chdir("synthetic") == 0);
    test_synthetic();
    assert(chdir("..") == 0);
    make_dir("isolation");
    assert(chdir("isolation") == 0);
    test_isolation();
    test_mod_root_limits();
    test_paths();
    assert(chdir("..") == 0);
    if (!skins_root)
        return true;

    make_dir("mods");
    make_dir("mods/UI");
    assert(chdir("mods") == 0);
    for (size_t i = PACK_COUNT; i-- > 0;) {
        char target[PATH_MAX];
        int n = snprintf(target, sizeof(target), "%s/%s", skins_root, zimik[i].name);
        struct stat st;
        if (n < 0 || (size_t)n >= sizeof(target) || stat(target, &st) || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "Missing pack under DD_SKIN_ZIMIK_ROOT: %s/%s\n", skins_root, zimik[i].name);
            return false;
        }
        assert(symlink(target, zimik[i].name) == 0);
    }
    assert(chdir("..") == 0);
    make_dir("workshop");
    make_dir("workshop/content");
    make_dir("workshop/content/262060");
    assert(symlink("../../../mods/ZIMIK-SKIN-Crusader", WORKSHOP) == 0);
    check_zimik(".");
    check_workshop(".");
    return true;
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "--synthetic-only"))) {
        fprintf(stderr, "Usage: %s [--synthetic-only]\n", argv[0]);
        return EXIT_FAILURE;
    }
    const bool synthetic_only = argc == 2;
    char skins_root[PATH_MAX];
    if (!synthetic_only) {
        const char *root = getenv("DD_SKIN_ZIMIK_ROOT");
        struct stat st;
        if (!root || !*root) {
            fprintf(stderr, "Set DD_SKIN_ZIMIK_ROOT to the directory containing the ZIMIK-SKIN-* packs\n");
            return EXIT_FAILURE;
        }
        if (!realpath(root, skins_root) || stat(skins_root, &st) || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "DD_SKIN_ZIMIK_ROOT is not a directory: %s\n", root);
            return EXIT_FAILURE;
        }
    }

    const char *base = getenv("DD_SKIN_TEST_DIR");
    if (!base || !*base)
        base = getenv("TMPDIR");
    if (!base || !*base)
        base = ".build";
    if ((mkdir(base, 0700) && errno != EEXIST) || chdir(base)) {
        perror(base);
        return EXIT_FAILURE;
    }
    char temp[] = "skin-pack-XXXXXX";
    if (!mkdtemp(temp)) {
        perror("mkdtemp");
        return EXIT_FAILURE;
    }

    // Keep cleanup in the parent so even a failed assertion leaves no fixtures.
    pid_t child = fork();
    if (child == 0) {
        assert(chdir(temp) == 0);
        return test_native(synthetic_only ? NULL : skins_root) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    int status;
    if (child < 0)
        perror("fork");
    else
        assert(waitpid(child, &status, 0) == child);
    // Physical traversal unlinks the fixture symlinks without following them.
    assert(nftw(temp, cleanup, 16, FTW_DEPTH | FTW_PHYS) == 0);
    if (child < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
        return EXIT_FAILURE;
    puts("skin pack tests PASS");
    return 0;
}
#endif
