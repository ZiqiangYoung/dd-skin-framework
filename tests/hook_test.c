// Only functions in this process are patched. Byte fixtures make the exact
// instruction boundaries independent of optimization and compiler version.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "hook.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s (hook error %d, win32 %lu)\n", __LINE__, #x, \
            (int)dd_hook_last_error(), GetLastError()); exit(1); \
} } while (0)

typedef int (*unary)(int);
static void *original;
static unsigned calls;

static int detour(int x)
{
    ++calls;
    return ((unary)original)(x) + 1000;
}

static __declspec(noinline) int ordinary(int x)
{
    return (13 * x) ^ 0x123456;
}

static DWORD protection(const void *p)
{
    MEMORY_BASIC_INFORMATION info;
    CHECK(VirtualQuery(p, &info, sizeof(info)));
    return info.Protect;
}

static void test_ordinary(void)
{
    unary volatile invoke = ordinary;
    uint8_t saved[20];
    memcpy(saved, (void *)ordinary, sizeof(saved));
    DWORD prot = protection((void *)ordinary);
    int expected = invoke(7);
    dd_hook *h = dd_hook_install((void *)ordinary, (void *)detour, &original);
    CHECK(h && original && dd_hook_last_error() == DD_HOOK_OK);
    CHECK(protection((void *)ordinary) == prot && protection(original) == PAGE_EXECUTE_READ);
    calls = 0;
    CHECK(invoke(7) == expected + 1000 && calls == 1);
    CHECK(((unary)original)(7) == expected && calls == 1);
    void *unused = NULL;
    CHECK(!dd_hook_install((void *)ordinary, (void *)detour, &unused));
    CHECK(dd_hook_last_error() == DD_HOOK_CONFLICT && !unused);
    CHECK(dd_hook_remove(h));
    CHECK(!memcmp((void *)ordinary, saved, sizeof(saved)) && protection((void *)ordinary) == prot);
    CHECK(invoke(7) == expected && calls == 1);
    CHECK(!dd_hook_remove(h) && dd_hook_last_error() == DD_HOOK_INVALID);
    puts("ordinary, trampoline and restore PASS");
}

typedef double (*mixed)(int64_t, double, uint64_t, float, int64_t, double, int, float);
static void *mixed_original;

static __declspec(noinline) double mixed_args(int64_t a, double b, uint64_t c, float d,
                                            int64_t e, double f, int g, float h)
{
    return (double)a + 2 * b + (double)c * 3 + 4 * d + (double)e * 5 + 6 * f + 7 * g + 8 * h;
}

static double mixed_detour(int64_t a, double b, uint64_t c, float d,
                           int64_t e, double f, int g, float h)
{
    CHECK(a == -INT64_C(0x123456789) && b == 2.25 && c == UINT64_C(0x23456789a) && d == -3.5f);
    CHECK(e == INT64_C(0x3456789ab) && f == 8.125 && g == -77 && h == 0.75f);
    ++calls;
    return ((mixed)mixed_original)(a, b, c, d, e, f, g, h) + 1.5;
}

static double invoke_mixed(void)
{
    mixed volatile invoke = mixed_args;
    return invoke(-INT64_C(0x123456789), 2.25, UINT64_C(0x23456789a), -3.5f,
                  INT64_C(0x3456789ab), 8.125, -77, 0.75f);
}

static void test_abi(void)
{
    double expected = invoke_mixed();
    calls = 0;
    dd_hook *h = dd_hook_install((void *)mixed_args, (void *)mixed_detour, &mixed_original);
    CHECK(h && invoke_mixed() == expected + 1.5 && calls == 1);
    CHECK(dd_hook_remove(h) && invoke_mixed() == expected && calls == 1);
    puts("Win64 ABI integer, XMM and stack PASS");
}

static void put_rel32(uint8_t *field, const uint8_t *next, const uint8_t *dest)
{
    int32_t disp = (int32_t)(dest - next);
    memcpy(field, &disp, sizeof(disp));
}

static void verify_jump(const uint8_t *stub, const void *dest)
{
    void *address;
    CHECK(!memcmp(stub, "\xff\x25\0\0\0\0", 6));
    memcpy(&address, stub + 6, sizeof(address));
    CHECK(address == dest);
}

static void check_function(uint8_t *code, unsigned stolen, int x, int expected)
{
    uint8_t saved[24];
    memcpy(saved, code, sizeof(saved));
    unary volatile invoke = (unary)code;
    CHECK(invoke(x) == expected);
    calls = 0;
    dd_hook *h = dd_hook_install(code, (void *)detour, &original);
    CHECK(h && code[0] == 0xe9);
    for (unsigned i = 5; i < stolen; ++i)
        CHECK(code[i] == 0x90);
    CHECK(!memcmp(saved + stolen, code + stolen, sizeof(saved) - stolen));
    int32_t rel;
    memcpy(&rel, code + 1, sizeof(rel));
    verify_jump((uint8_t *)((uintptr_t)code + 5 + rel), (void *)detour);
    verify_jump((uint8_t *)original + stolen, code + stolen);
    CHECK(protection(code) == PAGE_EXECUTE_READ && protection(original) == PAGE_EXECUTE_READ);
    CHECK(invoke(x) == expected + 1000 && calls == 1);
    CHECK(((unary)original)(x) == expected && calls == 1);
    CHECK(dd_hook_remove(h));
    CHECK(invoke(x) == expected && calls == 1 && !memcmp(saved, code, sizeof(saved)));
    CHECK(protection(code) == PAGE_EXECUTE_READ);
}

static void seal(uint8_t *code, size_t size)
{
    DWORD ignored;
    CHECK(VirtualProtect(code, size, PAGE_EXECUTE_READ, &ignored));
    CHECK(FlushInstructionCache(GetCurrentProcess(), code, size));
}

#define EMIT(dst, bytes) memcpy((dst), (bytes), sizeof(bytes) - 1)

static void test_relative(uint8_t *page, size_t size)
{
    // Place the constant between users to exercise both signs of disp32.
    uint8_t *mov = page, *data = page + 32, *lea = page + 64, *cmp = page + 96;
    uint8_t *call = page + 128, *jmp = page + 160, *helper = page + 192;
    uint8_t *jcc = page + 224, *short_jmp = page + 256, *short_jcc = page + 288;
    uint8_t *with_stack = page + 320, *addr32 = page + 352;
    uint8_t *upper = page + 384, *lower = page + 416;
    *data = 37;
    EMIT(mov, "\x8b\x05....\x03\xc1\xc3");
    put_rel32(mov + 2, mov + 6, data);
    EMIT(lea, "\x48\x8d\x05....\x8b\x00\x03\xc1\xc3");
    put_rel32(lea + 3, lea + 7, data);
    // CMP [rip+disp32],imm8: RIP points past the immediate.
    EMIT(cmp, "\x83\x3d....\x25\x0f\x94\xc0\x0f\xb6\xc0\x03\xc1\xc3");
    put_rel32(cmp + 2, cmp + 7, data);
    EMIT(helper, "\x8d\x41\x17\xc3");
    EMIT(call, "\xe8....\x83\xc0\x07\xc3");
    put_rel32(call + 1, call + 5, helper);
    EMIT(with_stack, "\x48\x83\xec\x28\xe8....\x48\x83\xc4\x28\xc3");
    put_rel32(with_stack + 5, with_stack + 9, helper);
    *jmp = 0xe9;
    put_rel32(jmp + 1, jmp + 5, helper);
    EMIT(jcc, "\x85\xc9\x0f\x84....\x8b\xc1\xc3");
    put_rel32(jcc + 4, jcc + 8, helper);
    EMIT(short_jmp, "\xeb\x01\x90\x8d\x41\x03\xc3");
    EMIT(short_jcc, "\x31\xc0\x74\x00\x90\x8d\x41\x04\xc3");
    // LEA computes the address without dereferencing it. At signed limits
    // the allocator must place the trampoline on the correct side.
    EMIT(addr32, "\x67\x8d\x05....\xc3");
    put_rel32(addr32 + 3, addr32 + 7, data);
    EMIT(upper, "\x8d\x05\xff\xff\xff\x7f\xc3");
    EMIT(lower, "\x8d\x05\x00\x00\x00\x80\xc3");
    seal(page, size);

    check_function(mov, 6, 5, 42);
    check_function(lea, 7, 6, 43);
    check_function(cmp, 7, 6, 7);
    check_function(addr32, 7, 0, (int)(uintptr_t)data);
    check_function(upper, 6, 0, (int)((uintptr_t)upper + 6 + INT32_MAX));
    check_function(lower, 6, 0, (int)((uintptr_t)lower + 6 + INT32_MIN));
    puts("RIP-relative MOV, LEA, immediate, EIP and disp32 limits PASS");
    check_function(call, 5, 7, 37);
    check_function(with_stack, 9, 3, 26);
    check_function(jmp, 5, 8, 31);
    check_function(jcc, 8, 0, 23);
    check_function(jcc, 8, 8, 8);
    check_function(short_jmp, 6, 9, 12);
    check_function(short_jcc, 5, 10, 14);
    puts("E8, E9, near and internal short branches, far detour PASS");

    void *second = NULL;
    dd_hook *a = dd_hook_install(mov, (void *)detour, &original);
    dd_hook *b = dd_hook_install(lea, (void *)detour, &second);
    CHECK(a && b && original != second);
    MEMORY_BASIC_INFORMATION one, two;
    CHECK(VirtualQuery(original, &one, sizeof(one)) && VirtualQuery(second, &two, sizeof(two)));
    CHECK(one.AllocationBase == two.AllocationBase);
    CHECK(dd_hook_remove(a) && ((unary)second)(11) == 48);
    CHECK(dd_hook_install(mov, (void *)detour, &original));
    CHECK(dd_hook_remove_all() && dd_hook_remove_all());
    CHECK(((unary)mov)(11) == 48 && ((unary)lea)(11) == 48);
    CHECK(VirtualQuery(second, &two, sizeof(two)) && two.State == MEM_FREE);
    puts("shared page, remove and remove_all PASS");
}

// Inspect data-only prologues without executing ISA extensions or changing
// the calling thread's stack/register state.
static void test_boundaries(uint8_t *page, size_t size)
{
    // Keep fixture prologues and batch functions disjoint. Assert the documented
    // capacity independently by trying to install one extra hook.
    enum { FIXTURE_STRIDE = 32, BATCH_STRIDE = 16, EXPECTED_CAPACITY = 64 };
    static const struct {
        unsigned len;
        uint8_t bytes[20];
    } valid[] = {
        {5, {0x48,0x89,0x5c,0x24,0x18}},
        {6, {0x40,0x53,0x48,0x83,0xec,0x20}},
        {9, {0x40,0x53,0x48,0x81,0xec,0x30,0x02,0,0}},
        {8, {0x0f,0x29,0xb4,0x24,0xd0,0,0,0}},
        {8, {0x0f,0x10,0x04,0x25,0x34,0x12,0,0}},
        {5, {0x66,0x0f,0x38,0x00,0xc1}},
        {6, {0x66,0x0f,0x3a,0x0f,0xc1,0x01}},
        {6, {0xf3,0x0f,0x1e,0xfa,0x41,0x55}},
        {5, {0x66,0xf7,0xc1,0x01,0x02}},
        {10,{0x49,0xb8,1,2,3,4,5,6,7,8}},
        {19,{0x90,0x90,0x90,0x90,0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x0f,0x1f,0x84,0x00,0,0,0,0}}
    };
    static const struct {
        dd_hook_error error;
        uint8_t bytes[20];
    } bad[] = {
        {DD_HOOK_UNSAFE_BRANCH, {0xeb,0x20,0x90,0x90,0x90}},
        {DD_HOOK_UNSAFE_BRANCH, {0x75,0x03,0x90,0x90,0x90}},
        {DD_HOOK_UNSAFE_BRANCH, {0x74,0x01,0x48,0x8b,0xc1}},
        {DD_HOOK_UNSAFE_BRANCH, {0xe9,0xfc,0xff,0xff,0xff}},
        {DD_HOOK_UNSAFE_BRANCH, {0xff,0xe0,0x90,0x90,0x90}},
        {DD_HOOK_UNSAFE_REFERENCE, {0x8b,0x05,0xfa,0xff,0xff,0xff}},
        {DD_HOOK_DECODE, {0xc3,0xcc,0xcc,0xcc,0xcc}},
        {DD_HOOK_DECODE, {0xc5,0xf8,0x77,0x90,0x90}},
        {DD_HOOK_DECODE, {0xc7,0xf8,0,0,0,0}},
        {DD_HOOK_DECODE, {0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x66,
                          0x66,0x66,0x66,0x66,0x66,0x66,0x66,0x90}}
    };
    for (size_t i = 0; i < ARRAYSIZE(valid); ++i)
        memcpy(page + i * FIXTURE_STRIDE, valid[i].bytes, sizeof(valid[i].bytes));
    uint8_t *invalid = page + ARRAYSIZE(valid) * FIXTURE_STRIDE;
    for (size_t i = 0; i < ARRAYSIZE(bad); ++i)
        memcpy(invalid + i * FIXTURE_STRIDE, bad[i].bytes, sizeof(bad[i].bytes));
    uint8_t *batch = invalid + ARRAYSIZE(bad) * FIXTURE_STRIDE;
    for (unsigned i = 0; i <= EXPECTED_CAPACITY; ++i)
        EMIT(batch + i * BATCH_STRIDE, "\xb8\x2a\0\0\0\xc3");
    EMIT(page + size - 5, "\x48\x8b\x05\0\0");
    seal(page, size);
    for (size_t i = 0; i < ARRAYSIZE(valid); ++i) {
        uint8_t *code = page + i * FIXTURE_STRIDE;
        dd_hook *h = dd_hook_install(code, (void *)detour, &original);
        CHECK(h && !memcmp(original, valid[i].bytes, valid[i].len));
        verify_jump((uint8_t *)original + valid[i].len, code + valid[i].len);
        CHECK(dd_hook_remove(h) && !memcmp(code, valid[i].bytes, sizeof(valid[i].bytes)));
    }
    for (size_t i = 0; i < ARRAYSIZE(bad); ++i) {
        uint8_t *code = invalid + i * FIXTURE_STRIDE;
        CHECK(!dd_hook_install(code, (void *)detour, &original));
        CHECK(dd_hook_last_error() == bad[i].error && !memcmp(code, bad[i].bytes, sizeof(bad[i].bytes)));
    }
    CHECK(!dd_hook_install(page + size - 5, (void *)detour, &original));
    CHECK(dd_hook_last_error() == DD_HOOK_DECODE);
    CHECK(!dd_hook_install(NULL, (void *)detour, &original) && dd_hook_last_error() == DD_HOOK_INVALID);
    CHECK(dd_hook_remove_all());
    puts("instruction boundaries, unsafe branches and truncated page PASS");

    for (unsigned i = 0; i < EXPECTED_CAPACITY; ++i) {
        CHECK(dd_hook_install(batch + i * BATCH_STRIDE, (void *)detour, &original));
        CHECK(((unary)original)(1) == 42);
    }
    CHECK(!dd_hook_install(batch + EXPECTED_CAPACITY * BATCH_STRIDE, (void *)detour, &original));
    CHECK(dd_hook_last_error() == DD_HOOK_CAPACITY);
    // Removal must not overwrite somebody else's edit or discard its own
    // recovery state. Other entries should still be restored.
    DWORD old;
    CHECK(VirtualProtect(batch, 1, PAGE_EXECUTE_READWRITE, &old));
    batch[0] = 0xcc;
    seal(batch, 1);
    CHECK(!dd_hook_remove_all() && dd_hook_last_error() == DD_HOOK_CONFLICT);
    CHECK(batch[0] == 0xcc);
    for (unsigned i = 1; i <= EXPECTED_CAPACITY; ++i)
        CHECK(((unary)(batch + i * BATCH_STRIDE))(1) == 42);
    CHECK(VirtualProtect(batch, 1, PAGE_EXECUTE_READWRITE, &old));
    batch[0] = 0xe9;
    seal(batch, 1);
    CHECK(dd_hook_remove_all() && ((unary)batch)(1) == 42);
    puts("capacity and conflicting patch recovery PASS");
}

int main(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    size_t size = info.dwPageSize;
    uint8_t *arena = NULL;
    for (uintptr_t addr = UINT64_C(1) << 40; !arena && addr >= (UINT64_C(1) << 32); addr >>= 1) {
        uintptr_t dest = (uintptr_t)detour;
        if ((addr > dest ? addr - dest : dest - addr) > UINT64_C(0x80000000) + 3 * size)
            arena = VirtualAlloc((void *)addr, size * 3, MEM_RESERVE, PAGE_NOACCESS);
    }
    CHECK(arena && VirtualAlloc(arena, size * 2, MEM_COMMIT, PAGE_READWRITE) == arena);
    test_ordinary();
    test_abi();
    test_relative(arena, size);
    test_boundaries(arena + size, size); // The third page stays inaccessible.
    CHECK(VirtualFree(arena, 0, MEM_RELEASE));
    puts("hook tests PASS");
    return 0;
}
