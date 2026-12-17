#include "pe_scanner.h"

#include <limits.h>

#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

// File-backed and memory-mapped AMD64 PE32+ images share the same header
// and section-table offsets. Read fields independently of host struct packing.
enum {
    DOS_MZ_MAGIC = 0x5a4d, DOS_HEADER_SIZE = 64, DOS_PE_OFFSET = 0x3c,
    PE_SIGNATURE = 0x4550, PE_MACHINE_AMD64 = 0x8664, PE32_PLUS_MAGIC = 0x20b,

    // COFF field offsets are relative to the PE signature.
    PE_MACHINE_OFFSET = 4, PE_SECTION_COUNT_OFFSET = 6, PE_TIMESTAMP_OFFSET = 8,
    PE_OPTIONAL_HEADER_SIZE_OFFSET = 20,
    PE_PREFIX_SIZE = 24, // PE signature and COFF header, before the optional header.

    OPT_IMAGE_BASE_LOW_OFFSET = 24, OPT_IMAGE_BASE_HIGH_OFFSET = 28,
    OPT_SIZE_OF_IMAGE_OFFSET = 56, OPT_SIZE_OF_HEADERS_OFFSET = 60,
    OPT_DIRECTORY_COUNT_OFFSET = 108, OPT_DIRECTORIES_OFFSET = 112,
    DIRECTORY_SIZE = 8, DIRECTORY_SIZE_OFFSET = 4,
    EXCEPTION_DIRECTORY_INDEX = 3,
    EXCEPTION_DIRECTORY_OFFSET = OPT_DIRECTORIES_OFFSET + EXCEPTION_DIRECTORY_INDEX * DIRECTORY_SIZE
};

// IMAGE_SECTION_HEADER fields, relative to each section table entry.
enum {
    SECTION_HEADER_SIZE = 40, SECTION_NAME_SIZE = 8,
    SECTION_VIRTUAL_SIZE_OFFSET = 8, SECTION_RVA_OFFSET = 12,
    SECTION_RAW_SIZE_OFFSET = 16, SECTION_RAW_PTR_OFFSET = 20
};

// Each RUNTIME_FUNCTION is the triple BeginAddress, EndAddress, UnwindData.
enum {
    RUNTIME_FUNCTION_SIZE = 3 * sizeof(uint32_t),
    RUNTIME_FUNCTION_END_OFFSET = 4, RUNTIME_FUNCTION_UNWIND_OFFSET = 8,
    UNWIND_HEADER_SIZE = 4, UNWIND_CODE_SIZE = 2,
    UNWIND_FLAGS_OFFSET = 0, UNWIND_CODE_COUNT_OFFSET = 2,
    UNWIND_CHAININFO_MASK = 0x20 // UNW_FLAG_CHAININFO in the packed version/flags byte.
};

// x64 RIP-relative LEA and rel32 CALL/JMP encodings.
enum {
    RIP_LEA_SIZE = 7, RIP_LEA_DISP_OFFSET = 3,
    REL32_BRANCH_SIZE = 5, REL32_BRANCH_DISP_OFFSET = 1
};

// Read little-endian fields without alignment, aliasing or packing assumptions.
static uint16_t u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t u32(const uint8_t *p)
{
    return u16(p) | ((uint32_t)u16(p + 2) << 16);
}

static bool fits(size_t total, size_t offset, size_t size)
{
    return offset <= total && size <= total - offset;
}

static bool contains(const dd_pe_section *s, uint32_t rva, size_t size)
{
    return rva >= s->rva && fits(s->size, rva - s->rva, size);
}

static bool named(const uint8_t *header, const char *name)
{
    for (size_t i = 0; i < SECTION_NAME_SIZE; ++i) {
        if (header[i] != (uint8_t)name[i])
            return false;
        if (!header[i])
            return true;
    }
    return true;
}

static void section_view(const dd_pe_image *image, const uint8_t *header, dd_pe_section *s)
{
    s->virtual_size = u32(header + SECTION_VIRTUAL_SIZE_OFFSET);
    s->rva = u32(header + SECTION_RVA_OFFSET);
    s->raw_size = u32(header + SECTION_RAW_SIZE_OFFSET);
    s->raw_offset = u32(header + SECTION_RAW_PTR_OFFSET);
    s->size = s->virtual_size ? s->virtual_size : s->raw_size;
    if (!image->is_mapped && s->size > s->raw_size)
        s->size = s->raw_size;
    s->bytes = s->size ? image->base + (image->is_mapped ? s->rva : s->raw_offset) : NULL;
}

const uint8_t *dd_pe_rva(const dd_pe_image *image, uint32_t rva, size_t size)
{
    if (!size || !fits(image->size_of_image, rva, size))
        return NULL;
    if (fits(image->size_of_headers, rva, size))
        return image->base + rva;

    for (unsigned i = 0; i < image->section_count; ++i) {
        dd_pe_section s;
        section_view(image, image->section_table + i * SECTION_HEADER_SIZE, &s);
        if (contains(&s, rva, size))
            return s.bytes + (rva - s.rva);
    }
    return NULL;
}

static dd_pe_function function_at(const dd_pe_image *image, uint32_t index)
{
    const uint8_t *entry = image->runtime_functions + index * RUNTIME_FUNCTION_SIZE;
    return (dd_pe_function){u32(entry), u32(entry + RUNTIME_FUNCTION_END_OFFSET)};
}

static bool init(dd_pe_image *image, const uint8_t *base, size_t size, bool mapped)
{
    if (!image || !base || size < DOS_HEADER_SIZE || u16(base) != DOS_MZ_MAGIC)
        return false;
    size_t pe = u32(base + DOS_PE_OFFSET);
    if (pe < DOS_HEADER_SIZE || !fits(size, pe, PE_PREFIX_SIZE) ||
        u32(base + pe) != PE_SIGNATURE || u16(base + pe + PE_MACHINE_OFFSET) != PE_MACHINE_AMD64)
        return false;

    size_t optional_size = u16(base + pe + PE_OPTIONAL_HEADER_SIZE_OFFSET);
    if (optional_size < EXCEPTION_DIRECTORY_OFFSET + DIRECTORY_SIZE ||
        !fits(size, pe + PE_PREFIX_SIZE, optional_size))
        return false;
    const uint8_t *opt = base + pe + PE_PREFIX_SIZE;
    if (u16(opt) != PE32_PLUS_MAGIC ||
        u32(opt + OPT_DIRECTORY_COUNT_OFFSET) <= EXCEPTION_DIRECTORY_INDEX ||
        u32(opt + OPT_DIRECTORY_COUNT_OFFSET) >
            (optional_size - OPT_DIRECTORIES_OFFSET) / DIRECTORY_SIZE)
        return false;

    image->base = base;
    image->is_mapped = mapped;
    image->timestamp = u32(base + pe + PE_TIMESTAMP_OFFSET);
    image->image_base = u32(opt + OPT_IMAGE_BASE_LOW_OFFSET) |
                        ((uint64_t)u32(opt + OPT_IMAGE_BASE_HIGH_OFFSET) << 32);
    image->size_of_image = u32(opt + OPT_SIZE_OF_IMAGE_OFFSET);
    image->size_of_headers = u32(opt + OPT_SIZE_OF_HEADERS_OFFSET);
    image->section_count = u16(base + pe + PE_SECTION_COUNT_OFFSET);
    image->section_table = opt + optional_size;
    if (image->size_of_headers > size || image->size_of_headers > image->size_of_image ||
        (mapped && image->size_of_image > size) ||
        !fits(image->size_of_headers, pe + PE_PREFIX_SIZE + optional_size,
              image->section_count * SECTION_HEADER_SIZE))
        return false;

    dd_pe_section *sections[] = {&image->text, &image->rdata, &image->data, &image->pdata};
    static const char *const names[] = {".text", ".rdata", ".data", ".pdata"};
    _Static_assert(ARRAY_COUNT(names) == ARRAY_COUNT(sections), "one name per required section");
    _Static_assert(ARRAY_COUNT(sections) < sizeof(unsigned) * CHAR_BIT, "section mask capacity");
    const unsigned required = (1u << ARRAY_COUNT(sections)) - 1;
    unsigned found = 0;
    uint32_t end = image->size_of_headers;
    for (unsigned i = 0; i < image->section_count; ++i) {
        const uint8_t *h = image->section_table + i * SECTION_HEADER_SIZE;
        uint32_t va = u32(h + SECTION_RVA_OFFSET), raw = u32(h + SECTION_RAW_SIZE_OFFSET);
        uint32_t span = u32(h + SECTION_VIRTUAL_SIZE_OFFSET)
                            ? u32(h + SECTION_VIRTUAL_SIZE_OFFSET) : raw;
        if (va < end || !fits(image->size_of_image, va, span) ||
            (!mapped && raw && (u32(h + SECTION_RAW_PTR_OFFSET) < image->size_of_headers ||
                                !fits(size, u32(h + SECTION_RAW_PTR_OFFSET), raw))))
            return false;
        end = va + span;
        for (unsigned j = 0; j < ARRAY_COUNT(sections); ++j) {
            if (!named(h, names[j]))
                continue;
            if (found & (1u << j))
                return false;
            section_view(image, h, sections[j]);
            found |= 1u << j;
        }
    }
    if (found != required || !image->text.size)
        return false;

    // The exception directory can be a subrange of .pdata. File padding isn't code.
    uint32_t table = u32(opt + EXCEPTION_DIRECTORY_OFFSET);
    uint32_t bytes = u32(opt + EXCEPTION_DIRECTORY_OFFSET + DIRECTORY_SIZE_OFFSET);
    if (!bytes || bytes % RUNTIME_FUNCTION_SIZE || !contains(&image->pdata, table, bytes))
        return false;
    image->runtime_functions = image->pdata.bytes + (table - image->pdata.rva);
    image->pdata_count = bytes / RUNTIME_FUNCTION_SIZE;
    end = 0;
    for (uint32_t i = 0; i < image->pdata_count; ++i) {
        dd_pe_function fn = function_at(image, i);
        if (fn.begin_rva < end || fn.begin_rva >= fn.end_rva || fn.end_rva > image->size_of_image)
            return false;
        end = fn.end_rva;
    }
    return true;
}

bool dd_pe_init_file(dd_pe_image *image, const void *base, size_t size)
{
    return init(image, base, size, false);
}

bool dd_pe_init_mapped(dd_pe_image *image, const void *base, size_t size)
{
    return init(image, base, size, true);
}

static uint32_t function_index(const dd_pe_image *image, uint32_t rva)
{
    uint32_t lo = 0, hi = image->pdata_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        dd_pe_function fn = function_at(image, mid);
        if (rva < fn.begin_rva)
            hi = mid;
        else if (rva >= fn.end_rva)
            lo = mid + 1;
        else
            return mid;
    }
    return image->pdata_count;
}

bool dd_pe_find_function(const dd_pe_image *image, uint32_t rva, dd_pe_function *out)
{
    uint32_t i = function_index(image, rva);
    if (i == image->pdata_count)
        return false;
    *out = function_at(image, i);
    return true;
}

bool dd_pe_chain_parent(const dd_pe_image *image, dd_pe_function part, dd_pe_function *out)
{
    uint32_t i = function_index(image, part.begin_rva);
    if (i == image->pdata_count || function_at(image, i).begin_rva != part.begin_rva)
        return false;
    uint32_t unwind = u32(image->runtime_functions + i * RUNTIME_FUNCTION_SIZE +
                          RUNTIME_FUNCTION_UNWIND_OFFSET);
    const uint8_t *info = dd_pe_rva(image, unwind, UNWIND_HEADER_SIZE);
    if (!info || !(info[UNWIND_FLAGS_OFFSET] & UNWIND_CHAININFO_MASK))
        return false;
    // Unwind codes are padded to an even count.
    size_t offset = UNWIND_HEADER_SIZE +
                    ((info[UNWIND_CODE_COUNT_OFFSET] + 1u) & ~1u) * UNWIND_CODE_SIZE;
    info = dd_pe_rva(image, unwind, offset + RUNTIME_FUNCTION_SIZE);
    if (!info)
        return false;
    uint32_t parent = u32(info + offset);
    return parent != part.begin_rva && dd_pe_find_function(image, parent, out) &&
           out->begin_rva == parent &&
           out->end_rva == u32(info + offset + RUNTIME_FUNCTION_END_OFFSET);
}

static bool literal_at(const uint8_t *p, size_t available, const char *literal)
{
    for (size_t i = 0; i < available; ++i) {
        if (p[i] != (uint8_t)literal[i])
            return false;
        if (!p[i])
            return true;
    }
    return false;
}

uint32_t dd_pe_find_ascii(const dd_pe_image *image, const char *literal, uint32_t from_rva)
{
    if (!literal || !*literal)
        return 0;
    const dd_pe_section *sections[] = {&image->rdata, &image->data};
    uint32_t first = 0;
    for (unsigned i = 0; i < ARRAY_COUNT(sections); ++i) {
        const dd_pe_section *s = sections[i];
        uint32_t start = from_rva > s->rva ? from_rva - s->rva : 0;
        for (uint32_t j = start; j < s->size; ++j) {
            if (s->bytes[j] == (uint8_t)*literal && (!j || !s->bytes[j - 1]) &&
                literal_at(s->bytes + j, s->size - j, literal)) {
                if (!first || s->rva + j < first)
                    first = s->rva + j;
                break;
            }
        }
    }
    return first;
}

static const uint8_t *code(const dd_pe_image *image, dd_pe_function fn)
{
    if (fn.end_rva <= fn.begin_rva ||
        !contains(&image->text, fn.begin_rva, fn.end_rva - fn.begin_rva))
        return NULL;
    return image->text.bytes + (fn.begin_rva - image->text.rva);
}

uint32_t dd_pe_find_aob(const dd_pe_image *image, const dd_pe_function *scope,
                        const uint8_t *pattern, const char *mask, uint32_t from_rva)
{
    dd_pe_function fn = {image->text.rva, image->text.rva + image->text.size};
    if (scope)
        fn = *scope;
    const uint8_t *p = code(image, fn);
    if (!p || !pattern || !mask || !*mask)
        return 0;
    size_t n = 0;
    while (mask[n]) {
        if (mask[n] != 'x' && mask[n] != '?')
            return 0;
        ++n;
    }
    uint32_t size = fn.end_rva - fn.begin_rva;
    uint32_t start = from_rva > fn.begin_rva ? from_rva - fn.begin_rva : 0;
    for (uint32_t i = start; fits(size, i, n); ++i) {
        size_t j = 0;
        while (j < n && (mask[j] == '?' || pattern[j] == p[i + j]))
            ++j;
        if (j == n)
            return fn.begin_rva + i;
    }
    return 0;
}

// Compute in 64 bits so a negative or overflowing displacement cannot wrap into .text.
uint32_t dd_pe_rel32(uint32_t next, const uint8_t *disp)
{
    uint32_t raw = u32(disp);
    int64_t target = (int64_t)next + raw;
    if (raw & 0x80000000u)
        target -= INT64_C(0x100000000);
    return target > 0 && target <= UINT32_MAX ? (uint32_t)target : 0;
}

uint32_t dd_pe_string_refs(const dd_pe_image *image, dd_pe_function fn,
                           const char *const *strings, size_t count)
{
    const uint8_t *p = code(image, fn);
    uint32_t size = fn.end_rva - fn.begin_rva;
    if (!p || size < RIP_LEA_SIZE || count > sizeof(uint32_t) * CHAR_BIT)
        return 0;
    uint32_t hits = 0;
    for (uint32_t i = 0; i <= size - RIP_LEA_SIZE; ++i) {
        // REX.W LEA reg,[RIP+disp32]. The reference itself fixes the string
        // start, including suffixes shared by the linker's string pool.
        if (p[i + 1] != 0x8d || (p[i] & 0xf8) != 0x48 || (p[i + 2] & 0xc7) != 5)
            continue;
        uint32_t rva = dd_pe_rel32(fn.begin_rva + i + RIP_LEA_SIZE, p + i + RIP_LEA_DISP_OFFSET);
        const dd_pe_section *s = &image->rdata;
        if (!contains(s, rva, 1)) {
            s = &image->data;
            if (!contains(s, rva, 1))
                continue;
        }
        uint32_t offset = rva - s->rva;
        const uint8_t *str = s->bytes + offset;
        for (size_t j = 0; j < count; ++j) {
            if (*str && *str == (uint8_t)*strings[j] &&
                literal_at(str, s->size - offset, strings[j]))
                hits |= UINT32_C(1) << j;
        }
    }
    return hits;
}

uint32_t dd_pe_next_xrefs(const dd_pe_image *image, const char *const *strings,
                          size_t count, uint32_t *index, dd_pe_function *out)
{
    while (*index < image->pdata_count) {
        *out = function_at(image, (*index)++);
        uint32_t hits = dd_pe_string_refs(image, *out, strings, count);
        if (hits)
            return hits;
    }
    return 0;
}

bool dd_pe_next_branch(const dd_pe_image *image, dd_pe_function fn, dd_pe_branch *branch)
{
    const uint8_t *p = code(image, fn);
    uint32_t size = fn.end_rva - fn.begin_rva;
    if (!p || size < REL32_BRANCH_SIZE || branch->site_rva >= fn.end_rva)
        return false;
    uint32_t start = branch->site_rva < fn.begin_rva ? 0 : branch->site_rva - fn.begin_rva + 1;
    for (uint32_t i = start; i <= size - REL32_BRANCH_SIZE; ++i) {
        if (p[i] != 0xe8 && p[i] != 0xe9)
            continue;
        uint32_t target = dd_pe_rel32(fn.begin_rva + i + REL32_BRANCH_SIZE,
                                      p + i + REL32_BRANCH_DISP_OFFSET);
        if (!contains(&image->text, target, 1) ||
            (p[i] == 0xe9 && target >= fn.begin_rva && target < fn.end_rva))
            continue;
        branch->site_rva = fn.begin_rva + i;
        branch->target_rva = target;
        branch->opcode = p[i];
        return true;
    }
    return false;
}

bool dd_pe_calls(const dd_pe_image *image, dd_pe_function fn, uint32_t target_rva)
{
    dd_pe_branch branch = {0};
    while (dd_pe_next_branch(image, fn, &branch)) {
        if (branch.target_rva == target_rva)
            return true;
    }
    return false;
}

bool dd_pe_next_caller(const dd_pe_image *image, uint32_t target_rva,
                       uint32_t *index, dd_pe_function *out)
{
    while (*index < image->pdata_count) {
        *out = function_at(image, (*index)++);
        if (dd_pe_calls(image, *out, target_rva))
            return true;
    }
    return false;
}
