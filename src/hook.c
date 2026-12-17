#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "hook.h"
#include <stdint.h>

// A patch can cover up to four bytes followed by one maximal instruction.
// E9 rel32 occupies five bytes. The absolute jump is FF 25 + disp32 and
// an eight-byte pointer. The 64 slots fit one 4 KiB page. Each handle owns
// the same slot index on whichever nearby page satisfies its displacements.
enum {
    ENTRY = 5, MAX_INSN = 15, MAX_STOLEN = ENTRY - 1 + MAX_INSN,
    ABS_JMP = 14, SLOT = 64, RELAY = SLOT - ABS_JMP, CAPACITY = 64
};
_Static_assert(sizeof(uintptr_t) == 8, "x64 only");
_Static_assert(MAX_STOLEN + ABS_JMP <= RELAY, "trampoline overlaps relay");

struct dd_hook {
    uint8_t *target, *page;
    unsigned len;
    uint8_t original[MAX_STOLEN];
};

static dd_hook hooks[CAPACITY];
static dd_hook_error last_error;

dd_hook_error dd_hook_last_error(void)
{
    return last_error;
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, unsigned n)
{
    for (unsigned i = 0; i < n; ++i)
        dst[i] = src[i];
}

static int64_t signed32(const uint8_t *p)
{
    return p[0] + (p[1] << 8) + (p[2] << 16) + ((int64_t)p[3] << 24) -
           ((p[3] & 0x80) ? INT64_C(0x100000000) : 0);
}

static void put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}

typedef enum { NONE, RIP32, EIP32, BRANCH32, BRANCH8 } relative_kind;
typedef struct {
    unsigned len, disp;
    relative_kind kind;
    bool indirect_jump;
} instruction;

// Length decoder for legacy/REX x64 prologues. Reject unhandled encodings
// (including VEX, EVEX, XOP and XBEGIN) instead of guessing a length.
static bool decode(const uint8_t *p, size_t available, instruction *out)
{
    unsigned n = 0, limit = available < MAX_INSN ? (unsigned)available : MAX_INSN;
    bool op16 = false, addr32 = false, wide = false;
    uint8_t op;
    for (;;) {
        if (n == limit)
            return false;
        op = p[n++];
        if (op >= 0x40 && op <= 0x4f) {
            wide = (op & 8) != 0;
            continue;
        }
        if (op == 0x66)
            op16 = true;
        else if (op == 0x67)
            addr32 = true;
        else if (op != 0xf0 && op != 0xf2 && op != 0xf3 && op != 0x26 && op != 0x2e &&
                 op != 0x36 && op != 0x3e && op != 0x64 && op != 0x65)
            break;
        wide = false; // Only a REX immediately before the opcode is effective.
    }

    unsigned operand = op16 && !wide ? 2 : 4;
    unsigned imm = 0;
    bool modrm = false;
    out->kind = NONE;
    out->disp = 0;
    out->indirect_jump = false;
    if (op == 0x0f) {
        if (n == limit)
            return false;
        uint8_t sub = p[n++];
        if (sub == 0x38 || sub == 0x3a) {
            if (n == limit)
                return false;
            ++n; // Third opcode byte. Both maps use ModRM, 3A adds imm8.
            modrm = true;
            imm = sub == 0x3a;
        } else if (sub >= 0x80 && sub <= 0x8f) {
            out->kind = BRANCH32;
            imm = 4;
        } else if ((sub >= 0x10 && sub <= 0x1f) || (sub >= 0x28 && sub <= 0x2f) ||
                   (sub >= 0x40 && sub <= 0x76) || (sub >= 0x7c && sub <= 0x7f) ||
                   (sub >= 0x90 && sub <= 0x9f) || sub == 0xa3 || sub == 0xa4 ||
                   sub == 0xa5 || (sub >= 0xab && sub <= 0xc7 && sub != 0xb9) ||
                   (sub >= 0xd0 && sub <= 0xfe)) {
            modrm = true;
            imm = (sub >= 0x70 && sub <= 0x73) || sub == 0xa4 || sub == 0xac ||
                  sub == 0xba || sub == 0xc2 || (sub >= 0xc4 && sub <= 0xc6);
        } else if (sub < 0xc8 || sub > 0xcf) { // BSWAP has no ModRM.
            return false;
        }
    } else if (op <= 0x3d && (op & 7) <= 5) {
        modrm = (op & 7) <= 3;
        if (!modrm)
            imm = (op & 1) ? operand : 1;
    } else if ((op >= 0x70 && op <= 0x7f) || op == 0xeb) {
        out->kind = BRANCH8;
        imm = 1;
    } else if (op == 0xe8 || op == 0xe9) {
        out->kind = BRANCH32;
        imm = 4;
    } else if (op >= 0xb0 && op <= 0xbf) {
        imm = op < 0xb8 ? 1 : wide ? 8 : operand;
    } else if ((op >= 0x50 && op <= 0x5f) || (op >= 0x90 && op <= 0x99) ||
               (op >= 0x9c && op <= 0x9f) || (op >= 0xa4 && op <= 0xa7) ||
               (op >= 0xaa && op <= 0xaf)) {
        // Register push/pop, NOP, XCHG, flag and string instructions.
    } else {
        switch (op) {
        case 0x68: imm = op16 ? 2 : 4; break;
        case 0x6a: case 0xa8: imm = 1; break;
        case 0xa9: imm = operand; break;
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: imm = addr32 ? 4 : 8; break;
        case 0x69: case 0x81: case 0xc7:
            modrm = true; imm = operand; break;
        case 0x6b: case 0x80: case 0x83: case 0xc0: case 0xc1: case 0xc6:
            modrm = true; imm = 1; break;
        case 0x63: case 0x84: case 0x85: case 0x86: case 0x87:
        case 0x88: case 0x89: case 0x8a: case 0x8b: case 0x8d: case 0x8f:
        case 0xd0: case 0xd1: case 0xd2: case 0xd3:
        case 0xf6: case 0xf7: case 0xfe: case 0xff:
            modrm = true; break;
        default: return false; // Includes RET, INT3 and LOOP/JRCXZ.
        }
    }

    if (modrm) {
        if (n == limit)
            return false;
        uint8_t m = p[n++], mod = m >> 6, reg = (m >> 3) & 7, rm = m & 7;
        if (((op == 0x8f || op == 0xc6 || op == 0xc7) && reg != 0) ||
            (op == 0xfe && reg > 1) || (op == 0xff && (reg == 3 || reg == 5 || reg == 7)))
            return false;
        if ((op == 0xf6 || op == 0xf7) && reg <= 1)
            imm = op == 0xf6 ? 1 : operand;
        out->indirect_jump = op == 0xff && reg == 4;

        if (mod != 3 && rm == 4) {
            if (n == limit)
                return false;
            uint8_t sib = p[n++];
            if (mod == 0 && (sib & 7) == 5)
                n += 4; // No base. SIB disp32 is never RIP-relative.
        } else if (mod == 0 && rm == 5) {
            out->kind = addr32 ? EIP32 : RIP32;
            out->disp = n;
            n += 4;
        }
        if (mod == 1)
            ++n;
        if (mod == 2)
            n += 4;
    }
    if (out->kind == BRANCH8 || out->kind == BRANCH32)
        out->disp = n;
    out->len = n + imm;
    return out->len <= limit;
}

// Never decode across an unreadable page or patch two protection regions.
static size_t code_span(const void *p)
{
    MEMORY_BASIC_INFORMATION region;
    if (!VirtualQuery(p, &region, sizeof(region)) || region.State != MEM_COMMIT ||
        (region.Protect & PAGE_GUARD) || !(region.Protect & (PAGE_EXECUTE_READ |
         PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return 0;
    return region.RegionSize - ((uintptr_t)p - (uintptr_t)region.BaseAddress);
}

// Only the last stolen instruction can contain a disp32, since any such
// instruction already spans at least the five bytes needed for the patch.
typedef struct {
    unsigned offset; // Zero when copying verbatim.
    int64_t displacement;
    bool wrap32;
} fixup;

static dd_hook_error analyze(dd_hook *h, fixup *fix)
{
    size_t available = code_span(h->target);
    uint32_t starts = 0, destinations = 0;
    h->len = 0;
    while (h->len < ENTRY) {
        unsigned start = h->len;
        instruction insn;
        if (start >= available || !decode(h->target + start, available - start, &insn))
            return DD_HOOK_DECODE;
        starts |= 1u << start;
        h->len += insn.len;
        if (insn.indirect_jump && h->len < ENTRY)
            return DD_HOOK_UNSAFE_BRANCH; // No fallthrough into a neighboring function.
        if (insn.kind == NONE)
            continue;

        unsigned offset = start + insn.disp;
        const uint8_t *field = h->target + offset;
        if (insn.kind == BRANCH8) {
            int dest = (int)h->len + field[0] - (field[0] >= 128 ? 256 : 0);
            if (dest < 0 || dest >= ENTRY)
                return DD_HOOK_UNSAFE_BRANCH;
            destinations |= 1u << dest;
            continue;
        }
        int64_t disp = signed32(field);
        int64_t dest = h->len + disp;
        if (insn.kind == EIP32) {
            // With address-size override the effective address wraps at 32 bits.
            uintptr_t base = (uintptr_t)h->target;
            uintptr_t address = (uint32_t)(base + dest);
            if (address - base < h->len)
                return DD_HOOK_UNSAFE_REFERENCE;
        } else if (dest >= 0 && dest < h->len) {
            if (insn.kind != BRANCH32)
                return DD_HOOK_UNSAFE_REFERENCE;
            if (dest >= ENTRY || !(starts & (1u << dest)))
                return DD_HOOK_UNSAFE_BRANCH;
            continue; // The destination moves together with this branch.
        }
        *fix = (fixup){offset, disp, insn.kind == EIP32};
    }
    if (destinations & ~starts)
        return DD_HOOK_UNSAFE_BRANCH;
    copy_bytes(h->original, h->target, h->len);
    return DD_HOOK_OK;
}

static bool fits32(int64_t value)
{
    return value >= INT32_MIN && value <= INT32_MAX;
}

static uintptr_t slot_address(const dd_hook *h, uintptr_t page)
{
    return page + (uintptr_t)(h - hooks) * SLOT;
}

static int64_t slot_delta(const dd_hook *h, uintptr_t page)
{
    return (int64_t)slot_address(h, page) - (int64_t)(uintptr_t)h->target;
}

static bool reachable(const dd_hook *h, const fixup *fix, uintptr_t page)
{
    int64_t delta = slot_delta(h, page);
    return fits32(delta + RELAY - ENTRY) &&
           (!fix->offset || fix->wrap32 || fits32(fix->displacement - delta));
}

static uint8_t *reserve_page(dd_hook *h, const fixup *fix)
{
    for (unsigned i = 0; i < CAPACITY; ++i) {
        uint8_t *page = hooks[i].page;
        if (page && reachable(h, fix, (uintptr_t)page))
            return page;
    }

    SYSTEM_INFO info;
    GetSystemInfo(&info);
    uintptr_t step = info.dwAllocationGranularity;
    uintptr_t center = (uintptr_t)h->target & ~(step - 1);
    uintptr_t low = (uintptr_t)info.lpMinimumApplicationAddress;
    uintptr_t high = (uintptr_t)info.lpMaximumApplicationAddress;
    // Search both sides. A nearby page on just one side can still overflow
    // a relocated reference whose original displacement is close to INT32_MAX.
    for (uintptr_t d = step; d <= UINT64_C(0x80000000) + step; d += step) {
        uintptr_t addresses[] = {center - d, center + d};
        for (unsigned i = 0; i < ARRAYSIZE(addresses); ++i) {
            uintptr_t addr = addresses[i];
            if (addr < low || addr > high || !reachable(h, fix, addr))
                continue;
            uint8_t *page = VirtualAlloc((void *)addr, SLOT * CAPACITY,
                                         MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
            if (page)
                return page;
        }
    }
    return NULL;
}

static void release_slot(dd_hook *h)
{
    uint8_t *page = h->page;
    h->page = NULL;
    h->target = NULL;
    for (unsigned i = 0; i < CAPACITY; ++i) {
        if (hooks[i].page == page)
            return;
    }
    VirtualFree(page, 0, MEM_RELEASE);
}

static void absolute_jump(uint8_t *dst, uintptr_t address)
{
    // JMP [RIP+0] consumes six bytes, followed by the low and high DWORDs.
    dst[0] = 0xff;
    dst[1] = 0x25;
    put32(dst + 2, 0);
    put32(dst + 6, (uint32_t)address);
    put32(dst + 10, (uint32_t)(address >> 32));
}

static uint8_t *trampoline(const dd_hook *h)
{
    return (uint8_t *)slot_address(h, (uintptr_t)h->page);
}

static dd_hook_error build_slot(dd_hook *h, const fixup *fix, void *detour)
{
    uint8_t *code = trampoline(h);
    DWORD old;
    if (!VirtualProtect(code, SLOT, PAGE_EXECUTE_READWRITE, &old))
        return DD_HOOK_PROTECTION;
    copy_bytes(code, h->original, h->len);
    if (fix->offset) {
        int64_t disp = fix->displacement - slot_delta(h, (uintptr_t)h->page);
        put32(code + fix->offset, (uint32_t)disp);
    }
    absolute_jump(code + h->len, (uintptr_t)h->target + h->len);
    absolute_jump(code + RELAY, (uintptr_t)detour);
    DWORD ignored;
    if (!VirtualProtect(code, SLOT, PAGE_EXECUTE_READ, &ignored)) {
        VirtualProtect(code, SLOT, old, &ignored);
        return DD_HOOK_PROTECTION;
    }
    if (!FlushInstructionCache(GetCurrentProcess(), code, SLOT))
        return DD_HOOK_FLUSH;
    return DD_HOOK_OK;
}

static dd_hook_error patch_entry(dd_hook *h, bool install)
{
    uint8_t patch[MAX_STOLEN];
    patch[0] = 0xe9;
    put32(patch + 1, (uint32_t)(slot_delta(h, (uintptr_t)h->page) + RELAY - ENTRY));
    for (unsigned i = ENTRY; i < h->len; ++i)
        patch[i] = 0x90;

    const uint8_t *before = install ? h->original : patch;
    const uint8_t *after = install ? patch : h->original;
    if (code_span(h->target) < h->len)
        return DD_HOOK_PROTECTION;
    for (unsigned i = 0; i < h->len; ++i) {
        if (h->target[i] != before[i])
            return DD_HOOK_CONFLICT;
    }

    DWORD old, ignored;
    if (!VirtualProtect(h->target, h->len, PAGE_EXECUTE_READWRITE, &old))
        return DD_HOOK_PROTECTION;
    copy_bytes(h->target, after, h->len);
    BOOL flushed = FlushInstructionCache(GetCurrentProcess(), h->target, h->len);
    if (flushed && VirtualProtect(h->target, h->len, old, &ignored))
        return DD_HOOK_OK;

    // Still writable. Keep the entry and the handle in their pre-call state.
    copy_bytes(h->target, before, h->len);
    FlushInstructionCache(GetCurrentProcess(), h->target, h->len);
    VirtualProtect(h->target, h->len, old, &ignored);
    return flushed ? DD_HOOK_PROTECTION : DD_HOOK_FLUSH;
}

static dd_hook *fail(dd_hook_error error)
{
    last_error = error;
    return NULL;
}

dd_hook *dd_hook_install(void *target, void *detour, void **out_trampoline)
{
    if (!target || !detour || !out_trampoline || target == detour)
        return fail(DD_HOOK_INVALID);
    uintptr_t address = (uintptr_t)target;
    dd_hook *h = NULL;
    for (unsigned i = 0; i < CAPACITY; ++i) {
        dd_hook *other = &hooks[i];
        if (!other->page) {
            if (!h)
                h = other;
        } else if (address - (uintptr_t)other->target < other->len ||
                   address - (uintptr_t)other->page < SLOT * CAPACITY) {
            return fail(DD_HOOK_CONFLICT);
        }
    }
    if (!h)
        return fail(DD_HOOK_CAPACITY);

    h->target = target;
    fixup fix = {0};
    dd_hook_error error = analyze(h, &fix);
    if (error != DD_HOOK_OK)
        return fail(error);
    if ((uintptr_t)detour - address < h->len)
        return fail(DD_HOOK_INVALID);
    for (unsigned i = 0; i < CAPACITY; ++i) {
        if (hooks[i].page && (uintptr_t)hooks[i].target - address < h->len)
            return fail(DD_HOOK_CONFLICT);
    }

    h->page = reserve_page(h, &fix);
    if (!h->page)
        return fail(DD_HOOK_NO_NEAR_PAGE);
    error = build_slot(h, &fix, detour);
    if (error == DD_HOOK_OK)
        error = patch_entry(h, true);
    if (error != DD_HOOK_OK) {
        release_slot(h);
        return fail(error);
    }
    *out_trampoline = trampoline(h);
    last_error = DD_HOOK_OK;
    return h;
}

bool dd_hook_remove(dd_hook *h)
{
    last_error = DD_HOOK_INVALID;
    for (unsigned i = 0; i < CAPACITY; ++i) {
        if (h == &hooks[i] && h->page) {
            last_error = patch_entry(h, false);
            if (last_error == DD_HOOK_OK)
                release_slot(h);
            break;
        }
    }
    return last_error == DD_HOOK_OK;
}

bool dd_hook_remove_all(void)
{
    dd_hook_error error = DD_HOOK_OK;
    for (unsigned i = 0; i < CAPACITY; ++i) {
        if (hooks[i].page && !dd_hook_remove(&hooks[i]))
            error = last_error;
    }
    last_error = error;
    return error == DD_HOOK_OK;
}
