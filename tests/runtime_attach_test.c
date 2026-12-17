// Resolve an isolated copy of the PE as data. Only the short entry
// prefixes are copied to private executable memory. No game code is called.
#include "skin_game.h"
#include "hook.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s (win32 %lu)\n", __LINE__, #x, GetLastError()); \
    return 1; \
} } while (0)

static bool executable_read_only(const void *site)
{
    MEMORY_BASIC_INFORMATION info;
    return VirtualQuery(site, &info, sizeof(info)) && info.Protect == PAGE_EXECUTE_READ;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    bool retry = !strcmp(argv[2], "retry");
    bool fail = retry || !strcmp(argv[2], "fail");
    CHECK(fail || !strcmp(argv[2], "on") || !strcmp(argv[2], "off"));
    const WCHAR *relative = !strcmp(argv[1], "_windows") ?
        L"测试 Game\\_windows\\win64\\Darkest.exe" :
        L"测试 Game\\_windowsnosteam\\win64\\Darkest.exe";
    WCHAR path[MAX_PATH];
    DWORD length = GetFullPathNameW(relative, ARRAYSIZE(path), path, NULL);
    CHECK(length && length < ARRAYSIZE(path));
    FILE *file = _wfopen(path, L"rb");
    CHECK(file && !fseek(file, 0, SEEK_END));
    long size = ftell(file);
    CHECK(size > 0 && !fseek(file, 0, SEEK_SET));
    uint8_t *raw = malloc((size_t)size);
    CHECK(raw && fread(raw, 1, (size_t)size, file) == (size_t)size);
    fclose(file);

    dd_pe_image pe;
    dd_target targets[DD_TARGET_COUNT];
    dd_global globals[DD_GLOBAL_COUNT];
    CHECK(dd_pe_init_file(&pe, raw, (size_t)size));
    CHECK(dd_targets_resolve_all(&pe, targets) == DD_TARGET_COUNT);
    CHECK(dd_globals_resolve_all(&pe, targets, globals) == DD_GLOBAL_COUNT);

    static const dd_target_id ids[] = {
        DD_LOAD_RESOURCES, DD_SET_PALETTE, DD_INIT_SPINE_SPRITES, DD_UPDATE_PREVIEW,
        DD_PLAY_ANIMATION, DD_PLAY_FX_ON_SPRITE, DD_PLAY_TARGET_FX,
        DD_START_TELEPORT_ZOOM, DD_START_SKILL_ZOOM, DD_PERFORM_FRIENDLY_SKILL_PRESENTATION,
        DD_PLAY_FRIENDLY_ATTACK_FX, DD_PLAY_SKILL_FX,
        DD_SETUP_DEAD_HERO, DD_SETUP_PRISONER, DD_GET_SPINE_DATA, DD_SET_OVERRIDE_DIR,
        DD_MOUNT_CAMPAIGN_MODS, DD_UNMOUNT_CAMPAIGN_MODS, DD_STORAGE_ADD_ALT_DIR,
        DD_STORAGE_FIND_FILES_ALT_DIR, DD_STORAGE_RESOLVE_FILE, DD_UNLOAD_CAMPAIGN
    };
    _Static_assert(ARRAYSIZE(ids) == 22, "runtime hook coverage");
    const unsigned last = ARRAYSIZE(ids) - 1;
    CHECK(ids[last] == DD_UNLOAD_CAMPAIGN);
    uint8_t *base = VirtualAlloc(NULL, pe.size_of_image, MEM_RESERVE, PAGE_NOACCESS);
    CHECK(base);
    uint8_t *sites[ARRAYSIZE(ids)], saved[ARRAYSIZE(ids)][24];
    for (unsigned i = 0; i < ARRAYSIZE(ids); ++i) {
        uint32_t rva = targets[ids[i]].function.begin_rva;
        sites[i] = base + rva;
        CHECK(VirtualAlloc(sites[i], sizeof(saved[i]), MEM_COMMIT, PAGE_READWRITE));
        const void *src = dd_pe_rva(&pe, rva, sizeof(saved[i]));
        CHECK(src);
        memcpy(saved[i], src, sizeof(saved[i]));
        memcpy(sites[i], saved[i], sizeof(saved[i]));
        if (fail && i == last)
            sites[i][0] = 0xc3; // Fail the last install after all mount and storage hooks.
        DWORD old;
        CHECK(VirtualProtect(sites[i], sizeof(saved[i]), PAGE_EXECUTE_READ, &old));
    }
    dd_skin_log_open(path);
    dd_skin_runtime_init(path, base, targets, globals);
    if (fail) {
        // Inspect the runtime's rollback before any test-side removal or repair.
        for (unsigned i = 0; i < last; ++i) {
            CHECK(executable_read_only(sites[i]));
            CHECK(!memcmp(sites[i], saved[i], sizeof(saved[i])));
        }
        CHECK(executable_read_only(sites[last]) && sites[last][0] == 0xc3);
        CHECK(!memcmp(sites[last] + 1, saved[last] + 1, sizeof(saved[last]) - 1));
        DWORD old;
        CHECK(VirtualProtect(sites[last], 1, PAGE_READWRITE, &old));
        sites[last][0] = saved[last][0];
        CHECK(VirtualProtect(sites[last], 1, PAGE_EXECUTE_READ, &old));
        CHECK(FlushInstructionCache(GetCurrentProcess(), sites[last], 1));
        if (retry)
            dd_skin_runtime_init(path, base, targets, globals);
    }
    dd_skin_log_close();
    if (retry || !strcmp(argv[2], "on")) {
        const dd_target_id native[] = {
            DD_VECTOR512_PUSH_BACK, DD_LOAD_HERO_UI, DD_GET_TEXTURE, DD_CYCLE_PALETTE,
            DD_SERIALIZE_HERO, DD_DESERIALIZE_HERO
        };
        for (size_t i = 0; i < ARRAYSIZE(native); ++i)
            CHECK(entry[native[i]] == base + targets[native[i]].function.begin_rva);
        puts("native palette vector, portraits, cycling and save routines PASS");
    }
    for (unsigned i = 0; i < ARRAYSIZE(ids); ++i) {
        CHECK(executable_read_only(sites[i]));
        if (retry || !strcmp(argv[2], "on"))
            CHECK(sites[i][0] == 0xe9 && memcmp(sites[i], saved[i], sizeof(saved[i])));
        else
            CHECK(!memcmp(sites[i], saved[i], sizeof(saved[i])));
    }
    CHECK(dd_hook_remove_all());
    for (unsigned i = 0; i < ARRAYSIZE(ids); ++i) {
        CHECK(!memcmp(sites[i], saved[i], sizeof(saved[i])));
        CHECK(executable_read_only(sites[i]));
    }
    if (retry)
        printf("%s rollback, reinstall and restore %zu prologues and protections PASS\n",
               argv[1], ARRAYSIZE(ids));
    CHECK(VirtualFree(base, 0, MEM_RELEASE));
    free(raw);
    puts("runtime attach PASS");
    return 0;
}
