// Tiny synthetic AMD64 image. All locations here belong to this fixture.
#include "targets.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum {
    PE = 64, OPT = PE + 24, SECTIONS = OPT + 240,
    HEADERS = 512, BLOCK = 128, FILE_SIZE = HEADERS + 4 * BLOCK,
    TEXT = 4096, RDATA = 2 * TEXT, DATA = 3 * TEXT, PDATA = 4 * TEXT,
    IMAGE_SIZE = 5 * TEXT, SECOND = TEXT + 32
};

static void put32(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(n >> (8 * i));
}

static void fixture(uint8_t *file)
{
    memcpy(file, "MZ", 2);
    put32(file + 60, PE);
    memcpy(file + PE, "PE", 2);
    put32(file + PE + 4, 0x8664 | (4u << 16));
    put32(file + PE + 20, SECTIONS - OPT);
    put32(file + OPT, 0x20b);
    put32(file + OPT + 56, IMAGE_SIZE);
    put32(file + OPT + 60, HEADERS);
    put32(file + OPT + 108, 16);
    // The exception directory starts after padding and ends before section end.
    put32(file + OPT + 136, PDATA + 4);
    put32(file + OPT + 140, 24);
    const char *const names[] = {".text", ".rdata", ".data", ".pdata"};
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t *s = file + SECTIONS + i * 40;
        memcpy(s, names[i], strlen(names[i]));
        put32(s + 8, i == 2 ? 2 * BLOCK : BLOCK);
        put32(s + 12, TEXT * (i + 1));
        put32(s + 16, BLOCK);
        put32(s + 20, HEADERS + i * BLOCK);
    }

    uint8_t *code = file + HEADERS;
    uint8_t *table = code + 3 * BLOCK + 4;
    put32(table, TEXT);
    put32(table + 4, TEXT + 24);
    put32(table + 12, SECOND);
    put32(table + 16, SECOND + 16);
    static const char anchor[] = "SpineDataFactory::LOADINGTHREAD_Build";
    memcpy(code + BLOCK, anchor, sizeof(anchor));
    memcpy(code + 3 * BLOCK - 4, "end", 4);
    for (unsigned i = 0; i <= 7; i += 7) {
        memcpy(code + i, "\x4c\x8d\x05", 3);
        put32(code + i + 3, RDATA - (TEXT + i + 7));
    }
    code[14] = code[19] = 0xe8;
    put32(code + 15, SECOND - (TEXT + 19));
    put32(code + 20, SECOND - (TEXT + 24));
    code[SECOND - TEXT + 11] = 0xe9;
    put32(code + SECOND - TEXT + 12, (uint32_t)TEXT - (SECOND + 16));
}

static void test_globals(dd_pe_image *pe, uint8_t *code, dd_pe_function first, dd_pe_function second)
{
    dd_target targets[DD_TARGET_COUNT] = {0};
    dd_global globals[DD_GLOBAL_COUNT];
    const dd_global *map = &globals[DD_HERO_UI_ASSETS_MAP];
    targets[DD_UPDATE_PREVIEW] = (dd_target){"preview", DD_TARGET_OK, first};
    targets[DD_LOAD_HERO_UI] = (dd_target){"load", DD_TARGET_OK, second};
    uint8_t *load = code + SECOND - TEXT;
    // Both reads point into virtual .data, past the last byte in the file.
    for (unsigned i = 0; i <= 7; i += 7) {
        memcpy(code + i, "\x4c\x8b\x0d", 3);
        put32(code + i + 3, DATA + BLOCK - (TEXT + i + 7));
    }
    memcpy(load, "\x48\x8d\x0d", 3);
    put32(load + 3, DATA + BLOCK - (SECOND + 7));
    assert(dd_globals_resolve_all(pe, targets, globals) == 1);
    assert(map->status == DD_TARGET_OK && map->rva == DATA + BLOCK);

    // Distinct destinations within one caller, then disagreement across callers.
    put32(code + 10, DATA + BLOCK + 8 - (TEXT + 14));
    assert(!dd_globals_resolve_all(pe, targets, globals));
    assert(map->status == DD_TARGET_AMBIGUOUS && !map->rva);
    put32(code + 10, DATA + BLOCK - (TEXT + 14));
    put32(load + 3, DATA + BLOCK + 8 - (SECOND + 7));
    assert(!dd_globals_resolve_all(pe, targets, globals));
    assert(map->status == DD_TARGET_AMBIGUOUS && !map->rva);

    // Missing, unaligned, wrong section, past virtual end or negative RVA.
    const uint32_t invalid[] = {0, DATA + 1, RDATA, DATA + 2 * BLOCK, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        put32(load + 3, invalid[i] - (SECOND + 7));
        assert(!dd_globals_resolve_all(pe, targets, globals));
        assert(map->status == DD_TARGET_MISS && !map->rva);
    }
}

enum { SPAN = SECOND - TEXT, LEA = 7 };

// Split .text into equal .pdata owners and leave .rdata for the test's strings.
static uint8_t *zoom_fixture(uint8_t *file, unsigned count)
{
    fixture(file);
    uint8_t *code = file + HEADERS;
    uint8_t *table = code + 3 * BLOCK + 4;
    assert(count * SPAN <= BLOCK);
    put32(file + OPT + 140, count * 12);
    for (unsigned i = 0; i < count; ++i) {
        put32(table + i * 12, TEXT + i * SPAN);
        put32(table + i * 12 + 4, TEXT + (i + 1) * SPAN);
    }
    memset(code, 0, 2 * BLOCK);
    return code;
}

static void string_ref(uint8_t *code, unsigned site, uint32_t offset)
{
    memcpy(code + site, "\x48\x8d\x05", 3);
    put32(code + site + 3, RDATA + offset - (TEXT + site + LEA));
}

static void test_zoom_targets(void)
{
    uint8_t file[FILE_SIZE] = {0};
    uint8_t *code = zoom_fixture(file, 2);
    dd_pe_image pe;
    assert(dd_pe_init_file(&pe, file, sizeof(file)));
    const char *const words[] = {"skill_area_pos_offset_x", "teleport_start", "riposte", "ranged"};
    size_t offset = 0;
    for (unsigned i = 0; i < sizeof(words) / sizeof(*words); ++i) {
        size_t size = strlen(words[i]) + 1;
        assert(offset + size <= BLOCK);
        memcpy(code + BLOCK + offset, words[i], size);
        for (unsigned j = 0; j < 2; ++j)
            string_ref(code, j * SPAN + i * LEA, (uint32_t)offset);
        offset += size;
    }

    dd_target result[DD_TARGET_COUNT];
    const dd_target *teleport = &result[DD_START_TELEPORT_ZOOM];
    const dd_target *skill = &result[DD_START_SKILL_ZOOM];
    assert(!dd_targets_resolve_all(&pe, result));
    assert(teleport->status == DD_TARGET_AMBIGUOUS && !teleport->function.begin_rva);
    assert(skill->status == DD_TARGET_AMBIGUOUS && !skill->function.begin_rva);

    // Only one owner left, but it would alias the two zoom targets.
    code[SPAN] = 0;
    assert(!dd_targets_resolve_all(&pe, result));
    assert(teleport->status == DD_TARGET_AMBIGUOUS && !teleport->function.begin_rva);
    assert(skill->status == DD_TARGET_AMBIGUOUS && !skill->function.begin_rva);

    // Drop ranged in the first function and teleport_start in the second.
    string_ref(code, SPAN, 0);
    code[3 * LEA] = code[SPAN + LEA] = 0;
    assert(dd_targets_resolve_all(&pe, result) == 2);
    assert(teleport->status == DD_TARGET_OK && teleport->function.begin_rva == TEXT);
    assert(skill->status == DD_TARGET_OK && skill->function.begin_rva == SECOND);
    code[0] = code[SPAN + 2 * LEA] = 0; // Missing shared offset and riposte respectively.
    assert(!dd_targets_resolve_all(&pe, result));
    assert(teleport->status == DD_TARGET_MISS && !teleport->function.begin_rva);
    assert(skill->status == DD_TARGET_MISS && !skill->function.begin_rva);
}

static void test_friendly_zoom_target(void)
{
    uint8_t file[FILE_SIZE] = {0};
    uint8_t *code = zoom_fixture(file, 4);
    static const char first[] = "target1_area_pos_offset_x";
    static const char last[] = "target4_drift_scalar";
    memcpy(code + BLOCK, first, sizeof(first));
    memcpy(code + BLOCK + sizeof(first), last, sizeof(last));
    string_ref(code, 2 * SPAN, 0);
    string_ref(code, 2 * SPAN + LEA, sizeof(first));

    // Two callers of the same helper. Initially only one reads both
    // consecutive float pairs from the saved skill pointer.
    static const uint8_t loads[] = {
        0x49,0x8b,0x9e,0x78,0x03,0,0, 0x49,0x8b,0xbe,0x70,0x03,0,0
    };
    for (unsigned i = 0; i < 2; ++i) {
        unsigned call = i * SPAN + sizeof(loads);
        code[call] = 0xe8;
        put32(code + call + 1, 2 * SPAN - (call + 5));
    }
    memcpy(code, loads, sizeof(loads));
    dd_pe_image pe;
    assert(dd_pe_init_file(&pe, file, sizeof(file)));
    dd_target result[DD_TARGET_COUNT];
    const dd_target *friendly = &result[DD_PERFORM_FRIENDLY_SKILL_PRESENTATION];
    assert(dd_targets_resolve_all(&pe, result) == 1);
    assert(friendly->status == DD_TARGET_OK && friendly->function.begin_rva == TEXT);

    ++code[3]; // Wrong displacement. Neither caller qualifies.
    assert(!dd_targets_resolve_all(&pe, result));
    assert(friendly->status == DD_TARGET_MISS && !friendly->function.begin_rva);
    --code[3];
    memcpy(code + SPAN, loads, sizeof(loads));
    assert(!dd_targets_resolve_all(&pe, result));
    assert(friendly->status == DD_TARGET_AMBIGUOUS && !friendly->function.begin_rva);

    code[SPAN + sizeof(loads)] = 0; // Second caller lost its edge.
    string_ref(code, 3 * SPAN, 0);
    string_ref(code, 3 * SPAN + LEA, sizeof(first));
    assert(!dd_targets_resolve_all(&pe, result));
    assert(friendly->status == DD_TARGET_AMBIGUOUS && !friendly->function.begin_rva);
    code[2 * SPAN] = 0; // Only the uncalled helper has both strings.
    assert(!dd_targets_resolve_all(&pe, result));
    assert(friendly->status == DD_TARGET_MISS && !friendly->function.begin_rva);
}

int main(void)
{
    test_zoom_targets();
    test_friendly_zoom_target();
    uint8_t file[FILE_SIZE] = {0};
    fixture(file);
    dd_pe_image pe;
    for (size_t n = 0; n < sizeof(file); ++n)
        assert(!dd_pe_init_file(&pe, file, n));
    assert(!dd_pe_init_mapped(&pe, file, sizeof(file)));
    assert(dd_pe_init_file(&pe, file, sizeof(file)));
    assert(!pe.is_mapped && pe.pdata_count == 2);
    assert(dd_pe_rva(&pe, TEXT, BLOCK) == file + HEADERS);
    assert(!dd_pe_rva(&pe, TEXT + BLOCK - 1, 2));
    assert(!dd_pe_rva(&pe, DATA + BLOCK, 1)); // Virtual zero-fill.
    assert(!dd_pe_rva(&pe, DATA, SIZE_MAX));
    assert(!dd_pe_rva(&pe, UINT32_MAX, 2));
    assert(dd_pe_find_ascii(&pe, "end", 0) == DATA + BLOCK - 4);
    assert(!dd_pe_find_ascii(&pe, "en", 0));
    assert(!dd_pe_find_ascii(&pe, "nd", 0));
    assert(!dd_pe_find_ascii(&pe, "end", DATA + BLOCK - 3));
    assert(dd_pe_find_ascii(&pe, "SpineDataFactory::LOADINGTHREAD_Build", 0) == RDATA);

    dd_pe_function first, second, owner;
    assert(dd_pe_find_function(&pe, TEXT + 23, &first) && first.begin_rva == TEXT);
    assert(!dd_pe_find_function(&pe, TEXT + 24, &owner));
    assert(dd_pe_find_function(&pe, SECOND, &second) && second.end_rva == SECOND + 16);
    const uint8_t pattern[] = {0x4c, 0, 0x05};
    assert(dd_pe_find_aob(&pe, NULL, pattern, "x?x", 0) == TEXT);
    assert(dd_pe_find_aob(&pe, &first, pattern, "x?x", TEXT + 1) == TEXT + 7);
    assert(!dd_pe_find_aob(&pe, &second, pattern, "x?x", 0));
    assert(!dd_pe_find_aob(&pe, &first, pattern, "???", first.end_rva - 2));
    assert(!dd_pe_find_aob(&pe, NULL, pattern, "x!x", 0));
    dd_pe_branch edge = {0};
    assert(dd_pe_next_branch(&pe, second, &edge));
    assert(edge.opcode == 0xe9 && edge.target_rva == TEXT);
    assert(!dd_pe_next_branch(&pe, second, &edge));
    uint32_t index = 0;
    assert(dd_pe_next_caller(&pe, SECOND, &index, &owner) && owner.begin_rva == TEXT);
    assert(!dd_pe_next_caller(&pe, SECOND, &index, &owner));

    // Two references in one owner, then a second owner, then no exact match.
    dd_target result[DD_TARGET_COUNT];
    assert(dd_targets_resolve_all(&pe, result) == 1);
    const dd_target *build = &result[DD_BUILD_SPINE_DATA];
    assert(build->status == DD_TARGET_OK && build->function.begin_rva == TEXT);
    uint8_t *other = file + HEADERS + SECOND - TEXT;
    memcpy(other, "\x48\x8d\x0d", 3);
    put32(other + 3, RDATA - (SECOND + 7));
    assert(dd_targets_resolve_all(&pe, result) == 0);
    assert(build->status == DD_TARGET_AMBIGUOUS && !build->function.begin_rva);
    file[HEADERS + BLOCK + strlen((const char *)pe.rdata.bytes)] = '!';
    assert(dd_targets_resolve_all(&pe, result) == 0);
    assert(build->status == DD_TARGET_MISS && !build->function.begin_rva);

    test_globals(&pe, file + HEADERS, first, second);
    put32(file + HEADERS + 3 * BLOCK + 4 + 12, TEXT + 1);
    assert(!dd_pe_init_file(&pe, file, sizeof(file))); // Overlapping .pdata.
    puts("scanner tests PASS");
    return 0;
}
