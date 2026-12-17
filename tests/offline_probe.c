#include "targets.h"
#include "game_abi.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    uint8_t *bytes = NULL;
    if (!fseek(file, 0, SEEK_END)) {
        long length = ftell(file);
        if (length > 0 && !fseek(file, 0, SEEK_SET)) {
            *size = (size_t)length;
            bytes = malloc(*size);
            if (bytes && fread(bytes, 1, *size, file) != *size) {
                free(bytes);
                bytes = NULL;
            }
        }
    }
    fclose(file);
    return bytes;
}

// Check the field accesses independently of the string-based entry rules.
// These are instruction displacements, independent of the image load address.
#define DISP32(x) (uint8_t)(x), (uint8_t)((x) >> 8), (uint8_t)((x) >> 16), (uint8_t)((x) >> 24)

static bool check_portraits(const dd_pe_image *pe, const dd_target *t)
{
    // HeroUIAssets::Load formats the class filename once. For each palette
    // R8 = begin + (EDI << 9), R9 = filename, then GetTexture(path, 0).
    static const char *const formats[] = {
        "%s_portrait_roster.png", "%s%s", "heroes/%s/%s_portrait_roster.png"
    };
    static const uint8_t begin[] = {0x48,0x8b,0x8e, DISP32(DD_ABI_CLASS_PALETTES)};
    static const uint8_t index[] = {0x44,0x8b,0xc7, 0x49,0xc1,0xe0,9, 0x4c,0x03,0xc1, 0x4c,0x8d,0x8d};
    _Static_assert(DD_ABI_DIRECTORY_CAP == (1 << 9), "portrait directory stride");
    dd_pe_function load = t[DD_LOAD_HERO_UI].function;
    uint32_t site = dd_pe_find_aob(pe, &load, begin, "xxxxxxx", 0);
    if (!site || !dd_pe_find_aob(pe, &load, index, "xxxxxxxxxxxxx", site) ||
        dd_pe_string_refs(pe, load, formats, 3) != 7 ||
        !dd_pe_calls(pe, load, t[DD_GET_TEXTURE].function.begin_rva))
        return false;

    // The native texture finalizer creates a 4x4 placeholder on a miss.
    static const char *const warning[] = {"Could not open file '%s', creating placeholder texture.\n"};
    static const uint8_t dimensions[] = {0xc7,0x43,0x14, DISP32(4), 0xc7,0x43,0x18, DISP32(4)};
    dd_pe_function finalize;
    uint32_t cursor = 0;
    while (dd_pe_next_xrefs(pe, warning, 1, &cursor, &finalize))
        if (dd_pe_find_aob(pe, &finalize, dimensions, "xxxxxxxxxxxxxx", 0))
            return true;
    return false;
}

static bool check_zoom_offsets(const dd_pe_image *pe, dd_pe_function fn)
{
    // RDI holds the skill. Each scalar load or sum is immediately stored
    // with MOVSS. Check both axes and all four non-null target branches.
    for (unsigned axis = 0; axis < 2; ++axis) {
        unsigned delta = axis * sizeof(float);
        const uint8_t performer[] = {
            0xf3,0x0f,0x10,0x87, DISP32(DD_ABI_SKILL_AREA_POS_OFFSET + delta), 0xf3,0x0f,0x11
        };
        const uint8_t defending[] = {
            0xf3,0x0f,0x10,0x80, DISP32(DD_ABI_CLASS_DEFENDING_AREA_POS_OFFSET + delta),
            0xf3,0x0f,0x58,0x87, DISP32(DD_ABI_SKILL_TARGET_AREA_POS_OFFSET + delta), 0xf3,0x0f,0x11
        };
        uint32_t site = dd_pe_find_aob(pe, &fn, performer, "xxxxxxxxxxx", 0);
        if (!site)
            return false;
        for (unsigned i = 0; i < 4; ++i) {
            site = dd_pe_find_aob(pe, &fn, defending, "xxxxxxxxxxxxxxxxxxx", site + 1);
            if (!site)
                return false;
        }
    }
    return true;
}

static bool check_act_out(const dd_pe_image *pe, dd_pe_function fn)
{
    // The callback gets the performer's class in R15 and addresses both FX.
    static const uint8_t get_class[] = {
        0x48,0x8b,0x4e,DD_ABI_ACT_OUT_PERFORMER, 0x48,0x8b,0x01,
        0xff,0x50,DD_ABI_VT_GET_ACTOR_CLASS, 0x4c,0x8b,0xf8
    };
    static const uint8_t fx[] = {0x49,0x8d,0x9f, DISP32(DD_ABI_CLASS_ACT_OUT_FX)};
    static const uint8_t chest[] = {0x49,0x8d,0x9f, DISP32(DD_ABI_CLASS_ACT_OUT_TARGCHESTFX)};
    if (!dd_pe_find_aob(pe, &fn, get_class, "xxxxxxxxxxxxx", 0) ||
        !dd_pe_find_aob(pe, &fn, fx, "xxxxxxx", 0) ||
        !dd_pe_find_aob(pe, &fn, chest, "xxxxxxx", 0))
        return false;

    // The animation is read by Hero refresh. Check all three destinations
    // in the act_out_display parser, where the field names are available.
    static const char *const names[] = {
        "attack_friendly_anim", "attack_friendly_fx", "attack_friendly_targchestfx"
    };
    static const uint8_t fields[][7] = {
        {0x4c,0x8d,0x89, DISP32(DD_ABI_CLASS_ACT_OUT_ANIM)},
        {0x4c,0x8d,0x8b, DISP32(DD_ABI_CLASS_ACT_OUT_FX)},
        {0x4c,0x8d,0x8b, DISP32(DD_ABI_CLASS_ACT_OUT_TARGCHESTFX)}
    };
    uint32_t index = 0, hits;
    dd_pe_function parser;
    while ((hits = dd_pe_next_xrefs(pe, names, 3, &index, &parser))) {
        if (hits == 7 && dd_pe_find_aob(pe, &parser, fields[0], "xxxxxxx", 0) &&
            dd_pe_find_aob(pe, &parser, fields[1], "xxxxxxx", 0) &&
            dd_pe_find_aob(pe, &parser, fields[2], "xxxxxxx", 0))
            return true;
    }
    return false;
}

static bool check_campaign_offsets(const dd_pe_image *pe, const dd_target *t)
{
    // Both loops address applied_ugcs[i] as begin + (i + 2*i) * 64.
    _Static_assert(DD_ABI_APPLIED_UGC_SIZE == (3 << 6), "applied UGC stride");
    static const uint8_t mount_index[] = {
        0x4b,0x8d,0x14,0x76, 0x48,0xc1,0xe2,6, 0x48,0x03,0x96, DISP32(DD_ABI_APPLIED_UGCS)
    };
    static const uint8_t unmount_index[] = {
        0x48,0x8d,0x14,0x40, 0x48,0xc1,0xe2,6, 0x49,0x03,0x96, DISP32(DD_ABI_APPLIED_UGCS)
    };
    static const uint8_t root[] = {0x4c,0x8d,0x78,DD_ABI_MOD_ROOT}; // R15
    static const uint8_t tree[] = {0x49,0x8d,0x8d, DISP32(DD_ABI_VFS_TREE_ROOT)}; // [R13+root]
    static const uint8_t add[] = {
        0x4d,0x8b,0xcd, 0x4d,0x8b,0xc7, 0x48,0x8b,0x0d,0,0,0,0, 0xe8,0,0,0,0
    };
    // The command copies R8 into a 256-byte buffer and stores R9 separately.
    static const uint8_t save[] = {0x49,0x8b,0xe9, 0x4d,0x8b,0xf8, 0x48,0x8b,0xd9};
    static const uint8_t device[] = {0xc6,0x47,DD_ABI_ADD_CMD_DEVICE_ID,1};
    static const uint8_t copy[] = {
        0x4d,0x8b,0xc7, 0xba, DISP32(DD_ABI_ADD_CMD_ROOT_CAP), 0x48,0x8d,0x4f,DD_ABI_ADD_CMD_ROOT,
        0xff,0x15,0,0,0,0, 0x48,0x89,0x6f,DD_ABI_ADD_CMD_VFS_TREE
    };
    dd_pe_function mount = t[DD_MOUNT_CAMPAIGN_MODS].function;
    dd_pe_function unmount = t[DD_UNMOUNT_CAMPAIGN_MODS].function;
    dd_pe_function command = t[DD_STORAGE_ADD_ALT_DIR].function;
    uint32_t call = dd_pe_find_aob(pe, &mount, add, "xxxxxxxxx????x????", 0);
    uint32_t next = call + sizeof(add);
    return call && dd_pe_rel32(next, dd_pe_rva(pe, next - 4, 4)) == command.begin_rva &&
           dd_pe_find_aob(pe, &mount, mount_index, "xxxxxxxxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &unmount, unmount_index, "xxxxxxxxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &mount, root, "xxxx", 0) &&
           dd_pe_find_aob(pe, &mount, tree, "xxxxxxx", 0) &&
           dd_pe_find_aob(pe, &command, save, "xxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &command, device, "xxxx", 0) &&
           dd_pe_find_aob(pe, &command, copy, "xxxxxxxxxxxxxx????xxxx", 0);
}

static bool check_storage_offsets(const dd_pe_image *pe, const dd_target *t)
{
    // R8/R9D select the entry for enumeration. ResolveFile keeps its
    // StorageDevice in RSI and writes through the saved R9 in R13.
    enum {
        BEGIN = DD_ABI_STORAGE_DEVICE_ALT_DIRS + DD_ABI_VECTOR_BEGIN,
        END = DD_ABI_STORAGE_DEVICE_ALT_DIRS + DD_ABI_VECTOR_END
    };
    static const uint8_t find_vector[] = {0x49,0x8b,0x48,BEGIN, 0x41,0x8b,0xd1, 0x49,0x8b,0x40,END};
    static const uint8_t resolve_vector[] = {0x48,0x8b,0x4e,BEGIN, 0x33,0xdb, 0x48,0x8b,0x46,END};
    static const uint8_t find_tree[] = {0x48,0x8b,0x8f, DISP32(DD_ABI_ALT_DIR_VFS_TREE)};
    static const uint8_t other_device[] = {0x48,0x8b,0x8f, DISP32(DD_ABI_ALT_DIR_DEVICE)};
    static const uint8_t find_files[] = {
        0x4d,0x8b,0x17, 0x49,0x8b,0xcf, 0x41,0xff,0x52,DD_ABI_STORAGE_VT_FIND_FILES
    };
    static const uint8_t lookup[] = {
        0x48,0x8b,0x8b, DISP32(DD_ABI_ALT_DIR_VFS_TREE), 0x48,0x85,0xc9, 0x74,0,
        0x48,0x81,0xc1, DISP32(DD_ABI_VFS_TREE_ROOT), 0x49,0x8b,0xd6, 0xe8,0,0,0,0,
        0x33,0xdb, 0x48,0x85,0xc0, 0x74,0, 0x8b,0x18
    };
    static const uint8_t get_size[] = {
        0x48,0x8b,0x06, 0x49,0x8d,0x95, DISP32(DD_ABI_RESOLVE_DEVICE_PATH),
        0x48,0x8b,0xce, 0xff,0x50,DD_ABI_STORAGE_VT_GET_FILE_SIZE
    };
    static const uint8_t result[] = {
        0x49,0x8b,0xcd, 0xff,0x15,0,0,0,0, 0x4c,0x8d,0x46,DD_ABI_STORAGE_DEVICE_NAME,
        0x41,0x89,0x9d, DISP32(DD_ABI_RESOLVE_FILE_SIZE),
        0x49,0x8d,0x8d, DISP32(DD_ABI_RESOLVE_DEVICE_NAME), 0xba, DISP32(DD_ABI_RESOLVE_DEVICE_CAP)
    };
    _Static_assert(DD_ABI_ALT_DIR_PATH == 0 && DD_ABI_VFS_FILE_SIZE == 0 &&
                   DD_ABI_RESOLVE_REQUEST_PATH == 0, "inline paths and file size at base");
    _Static_assert(DD_ABI_ALT_DIR_SIZE == DD_ABI_ALT_DIR_DEVICE + DD_ABI_WIN64_POINTER_SIZE &&
                   DD_ABI_RESOLVE_RESULT_SIZE == 2 * DD_ABI_DIRECTORY_CAP +
                                                 DD_ABI_RESOLVE_DEVICE_CAP + sizeof(uint32_t),
                   "storage record extents");
    dd_pe_function find = t[DD_STORAGE_FIND_FILES_ALT_DIR].function;
    dd_pe_function resolve = t[DD_STORAGE_RESOLVE_FILE].function;
    return dd_pe_find_aob(pe, &find, find_vector, "xxxxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &find, find_tree, "xxxxxxx", 0) &&
           dd_pe_find_aob(pe, &find, other_device, "xxxxxxx", 0) &&
           dd_pe_find_aob(pe, &find, find_files, "xxxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &resolve, resolve_vector, "xxxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &resolve, lookup, "xxxxxxxxxxx?" "xxxxxxxxxxx????" "xxxxxx?xx", 0) &&
           dd_pe_calls(pe, resolve, t[DD_VFS_TREE_LOOKUP].function.begin_rva) &&
           dd_pe_find_aob(pe, &resolve, get_size, "xxxxxxxxxxxxxxxx", 0) &&
           dd_pe_find_aob(pe, &resolve, result, "xxxxx????xxxx" "xxxxxxx" "xxxxxxx" "xxxxx", 0);
}

#undef DISP32

// Test the resolver's five-byte whitelist in both directions. Mutate only
// our private copy. A RET in the entry must prevent publishing a hook target.
static bool check_hook_prefixes(const dd_pe_image *pe, uint8_t *buffer, const dd_target *targets)
{
    static const struct {
        dd_target_id id;
        const char *label;
        uint8_t bytes[5];
    } entries[] = {
        // Four pushes (2+1+1+1).
        {DD_UNLOAD_CAMPAIGN, "unload", {0x40,0x55,0x53,0x56,0x57}},
        {DD_MOUNT_CAMPAIGN_MODS, "mount_mods", {0x40,0x55,0x53,0x56,0x57}},
        {DD_UNMOUNT_CAMPAIGN_MODS, "unmount_mods", {0x40,0x55,0x53,0x56,0x57}},
        {DD_STORAGE_RESOLVE_FILE, "resolve_file", {0x40,0x53,0x55,0x56,0x57}},
        // One MOV [rsp+disp8],rbx.
        {DD_STORAGE_ADD_ALT_DIR, "add_alt_dir", {0x48,0x89,0x5c,0x24,0x18}},
        {DD_STORAGE_FIND_FILES_ALT_DIR, "find_files_alt_dir", {0x48,0x89,0x5c,0x24,0x08}},
        {DD_VFS_TREE_LOOKUP, "vfs_tree_lookup", {0x48,0x89,0x5c,0x24,0x20}}
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); ++i) {
        dd_target_id id = entries[i].id;
        dd_pe_function fn = targets[id].function;
        uint32_t rva = fn.begin_rva;
        size_t size = sizeof(entries[i].bytes);
        bool pass = targets[id].status == DD_TARGET_OK && fn.end_rva - rva >= size &&
                    !memcmp(buffer + rva, entries[i].bytes, size);
        if (pass) {
            buffer[rva] = 0xc3;
            dd_target changed[DD_TARGET_COUNT];
            dd_targets_resolve_all(pe, changed);
            buffer[rva] = entries[i].bytes[0];
            pass = changed[id].status == DD_TARGET_MISS &&
                   !changed[id].function.begin_rva && !changed[id].function.end_rva;
        }
        printf("[probe] %s_hook_prefix=%s\n", entries[i].label, pass ? "PASS" : "FAIL");
        ok = ok && pass;
    }
    return ok;
}

// The derived vptr store in AddAlternateDirectory precedes zeroing the
// tree pointer. Rebase just its locator, then break that RTTI link.
static bool check_command_rebase(const dd_pe_image *pe, uint8_t *buffer, const dd_target *t)
{
    static const uint8_t init[] = {
        0x48,0x8d,0x05,0,0,0,0, 0x48,0x89,0x07, 0x48,0x89,0x4f,DD_ABI_ADD_CMD_VFS_TREE
    };
    dd_pe_function add = t[DD_STORAGE_ADD_ALT_DIR].function;
    uint32_t site = dd_pe_find_aob(pe, &add, init, "xxx????xxxxxxx", 0);
    if (!site)
        return false;
    uint32_t table = dd_pe_rel32(site + 7, buffer + site + 3);
    uint64_t va;
    if (table < sizeof(va) || !dd_pe_rva(pe, table - sizeof(va), sizeof(va)))
        return false;
    uint8_t *slot = buffer + table - sizeof(va);
    memcpy(&va, slot, sizeof(va));
    if (va - pe->image_base - pe->rdata.rva >= pe->rdata.size)
        return false;
    uint64_t rebased = (uintptr_t)buffer + (va - pe->image_base);
    memcpy(slot, &rebased, sizeof(rebased));
    dd_target changed[DD_TARGET_COUNT];
    dd_targets_resolve_all(pe, changed);
    uint32_t mount = t[DD_MOUNT_CAMPAIGN_MODS].function.begin_rva;
    bool ok = changed[DD_STORAGE_ADD_ALT_DIR].function.begin_rva == add.begin_rva &&
              changed[DD_MOUNT_CAMPAIGN_MODS].function.begin_rva == mount;
    memset(slot, 0, sizeof(va));
    dd_targets_resolve_all(pe, changed);
    memcpy(slot, &va, sizeof(va));
    return ok && changed[DD_STORAGE_ADD_ALT_DIR].status == DD_TARGET_MISS &&
           changed[DD_MOUNT_CAMPAIGN_MODS].status == DD_TARGET_MISS &&
           changed[DD_UNMOUNT_CAMPAIGN_MODS].status == DD_TARGET_OK;
}

// In the private copy, give both applied_ugcs loops the same Add callee.
// The callee remains unique, but neither loop may be published as Mount.
static bool check_campaign_conflict(const dd_pe_image *pe, uint8_t *buffer, const dd_target *t)
{
    static const uint8_t remove[] = {
        0x4c,0x8d,0x46,DD_ABI_MOD_ROOT, 0x48,0x8b,0x0d,0,0,0,0, 0xe8,0,0,0,0
    };
    dd_pe_function unmount = t[DD_UNMOUNT_CAMPAIGN_MODS].function;
    uint32_t site = dd_pe_find_aob(pe, &unmount, remove, "xxxxxxx????x????", 0);
    uint32_t add = t[DD_STORAGE_ADD_ALT_DIR].function.begin_rva;
    if (!site || !add)
        return false;
    uint32_t next = site + sizeof(remove), disp = add - next, saved;
    uint8_t *field = buffer + next - sizeof(disp);
    memcpy(&saved, field, sizeof(saved));
    memcpy(field, &disp, sizeof(disp));
    dd_target changed[DD_TARGET_COUNT];
    dd_targets_resolve_all(pe, changed);
    memcpy(field, &saved, sizeof(saved));
    return changed[DD_MOUNT_CAMPAIGN_MODS].status == DD_TARGET_AMBIGUOUS &&
           !changed[DD_MOUNT_CAMPAIGN_MODS].function.begin_rva &&
           changed[DD_UNMOUNT_CAMPAIGN_MODS].status == DD_TARGET_MISS &&
           changed[DD_STORAGE_ADD_ALT_DIR].function.begin_rva == add;
}

// Simulate loader relocation for the six absolute callback method VAs.
// Also ensure a corrupt invoke slot cannot be mistaken for the Hero callback.
static bool check_step_rebase(const dd_pe_image *pe, uint8_t *buffer, const dd_target *targets,
                              const dd_global *table)
{
    // Independently pin the expected Win64 vtable layout in this fixture.
    enum { METHOD_COUNT = 6, INVOKE_INDEX = 2 };
    if (table->status != DD_TARGET_OK ||
        !dd_pe_rva(pe, table->rva, METHOD_COUNT * sizeof(uint64_t)))
        return false;
    uint8_t *slots = buffer + table->rva;
    for (unsigned i = 0; i < METHOD_COUNT; ++i) {
        uint64_t va;
        memcpy(&va, slots + i * sizeof(va), sizeof(va));
        if (va - pe->image_base - pe->text.rva >= pe->text.size)
            return false;
        va = (uintptr_t)buffer + (va - pe->image_base);
        memcpy(slots + i * sizeof(va), &va, sizeof(va));
    }
    dd_global result[DD_GLOBAL_COUNT];
    dd_globals_resolve_all(pe, targets, result);
    if (result[DD_HERO_STEP_VTABLE].status != DD_TARGET_OK ||
        result[DD_HERO_STEP_VTABLE].rva != table->rva)
        return false;
    memset(slots + INVOKE_INDEX * sizeof(uint64_t), 0, sizeof(uint64_t));
    dd_globals_resolve_all(pe, targets, result);
    return result[DD_HERO_STEP_VTABLE].status == DD_TARGET_MISS && !result[DD_HERO_STEP_VTABLE].rva;
}

// Exercise the DLL's view with a zero-filled, non-executable copy of the
// headers and the four scanned sections. No imports or game code run.
static bool check_mapped(const dd_pe_image *raw, const dd_target *expected,
                         const dd_global *globals, bool *safety)
{
    uint8_t *buffer = calloc(1, raw->size_of_image);
    if (!buffer)
        return false;
    memcpy(buffer, raw->base, raw->size_of_headers);
    const dd_pe_section *sections[] = {&raw->text, &raw->rdata, &raw->data, &raw->pdata};
    for (size_t i = 0; i < sizeof(sections) / sizeof(*sections); ++i) {
        const dd_pe_section *s = sections[i];
        if (s->size)
            memcpy(buffer + s->rva, s->bytes, s->size);
    }

    dd_pe_image mapped;
    bool ok = dd_pe_init_mapped(&mapped, buffer, raw->size_of_image) &&
              mapped.timestamp == raw->timestamp && mapped.size_of_image == raw->size_of_image &&
              mapped.image_base == raw->image_base && mapped.pdata_count == raw->pdata_count;
    if (ok) {
        dd_target actual[DD_TARGET_COUNT];
        dd_targets_resolve_all(&mapped, actual);
        for (unsigned i = 0; i < DD_TARGET_COUNT; ++i) {
            if (actual[i].status != expected[i].status ||
                actual[i].function.begin_rva != expected[i].function.begin_rva ||
                actual[i].function.end_rva != expected[i].function.end_rva) {
                fprintf(stderr, "Mapped view differs for %s\n", actual[i].name);
                ok = false;
            }
        }
        dd_global mapped_globals[DD_GLOBAL_COUNT];
        dd_globals_resolve_all(&mapped, actual, mapped_globals);
        for (unsigned i = 0; i < DD_GLOBAL_COUNT; ++i) {
            if (mapped_globals[i].status != globals[i].status || mapped_globals[i].rva != globals[i].rva) {
                fprintf(stderr, "Mapped view differs for %s\n", globals[i].name);
                ok = false;
            }
        }
        bool prefix = check_hook_prefixes(&mapped, buffer, actual);
        bool campaign = check_campaign_offsets(&mapped, actual);
        bool storage = check_storage_offsets(&mapped, actual);
        bool command = check_command_rebase(&mapped, buffer, actual);
        bool conflict = check_campaign_conflict(&mapped, buffer, actual);
        printf("[probe] campaign_offsets=%s storage_offsets=%s command_rtti_rebase=%s campaign_conflict=%s\n",
               campaign ? "PASS" : "FAIL", storage ? "PASS" : "FAIL",
               command ? "PASS" : "FAIL", conflict ? "PASS" : "FAIL");
        bool rebase = check_step_rebase(&mapped, buffer, actual, &mapped_globals[DD_HERO_STEP_VTABLE]);
        printf("[probe] step_vtable_rebase=%s\n", rebase ? "PASS" : "FAIL");
        bool portraits = check_portraits(&mapped, actual);
        printf("[probe] palette_portraits=%s\n", portraits ? "PASS" : "FAIL");
        bool teleport = check_zoom_offsets(&mapped, actual[DD_START_TELEPORT_ZOOM].function);
        bool skill = check_zoom_offsets(&mapped, actual[DD_START_SKILL_ZOOM].function);
        bool act_out = check_act_out(&mapped, actual[DD_PLAY_FRIENDLY_ATTACK_FX].function);
        printf("[probe] teleport_offsets=%s skill_offsets=%s act_out_fields=%s\n",
               teleport ? "PASS" : "FAIL", skill ? "PASS" : "FAIL", act_out ? "PASS" : "FAIL");
        *safety = prefix && campaign && storage && command && conflict &&
                  rebase && portraits && teleport && skill && act_out;
    }
    free(buffer);
    return ok;
}

static bool probe(const char *path)
{
    size_t size = 0;
    uint8_t *bytes = read_file(path, &size);
    if (!bytes) {
        fprintf(stderr, "Cannot read %s\n", path);
        return false;
    }
    dd_pe_image image;
    if (!dd_pe_init_file(&image, bytes, size)) {
        fprintf(stderr, "Invalid or unsupported AMD64 PE32+ image: %s\n", path);
        free(bytes);
        return false;
    }

    printf("[probe] file=%s\n", path);
    printf("[probe] timestamp=0x%" PRIx32 " size_of_image=0x%" PRIx32
           " pdata_count=%" PRIu32 " image_base=0x%" PRIx64 "\n",
           image.timestamp, image.size_of_image, image.pdata_count, image.image_base);
    dd_target targets[DD_TARGET_COUNT];
    unsigned resolved = dd_targets_resolve_all(&image, targets);
    for (unsigned i = 0; i < DD_TARGET_COUNT; ++i) {
        const dd_target *t = &targets[i];
        uint32_t rva = t->function.begin_rva;
        printf("[%s] %s rva=0x%" PRIx32 " va=0x%" PRIx64 " size=0x%" PRIx32 "\n",
               dd_target_status_name(t->status), t->name, rva,
               rva ? image.image_base + rva : 0, t->function.end_rva - rva);
    }
    dd_global globals[DD_GLOBAL_COUNT];
    unsigned found = dd_globals_resolve_all(&image, targets, globals);
    for (unsigned i = 0; i < DD_GLOBAL_COUNT; ++i) {
        const dd_global *g = &globals[i];
        printf("[%s] %s rva=0x%" PRIx32 " va=0x%" PRIx64 "\n",
               dd_target_status_name(g->status), g->name, g->rva,
               g->rva ? image.image_base + g->rva : 0);
    }
    bool safety = false;
    bool mapped = check_mapped(&image, targets, globals, &safety);
    bool pass = mapped && safety && resolved == DD_TARGET_COUNT && found == DD_GLOBAL_COUNT;
    printf("[probe] mapped_consistency=%s\n", mapped ? "PASS" : "FAIL");
    printf("[probe] summary resolved=%u/%u globals=%u/%u status=%s\n",
           resolved, DD_TARGET_COUNT, found, DD_GLOBAL_COUNT, pass ? "PASS" : "FAIL");
    free(bytes);
    return pass;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "Usage: %s Darkest.exe [Darkest.exe ...]\n", argv[0]);
        return 2;
    }
    bool ok = true;
    for (int i = 1; i < argc; ++i) {
        if (!probe(argv[i]))
            ok = false;
    }
    return ok ? 0 : 1;
}
