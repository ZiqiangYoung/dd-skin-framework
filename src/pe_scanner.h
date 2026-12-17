#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t rva, virtual_size;
    uint32_t raw_offset, raw_size;
    uint32_t size; // Bytes available in this view, excluding file alignment padding.
    const uint8_t *bytes;
} dd_pe_section;

typedef struct {
    const uint8_t *base;
    bool is_mapped;
    uint32_t timestamp, size_of_image, size_of_headers;
    uint64_t image_base; // Preferred base. The actual load address is base in mapped mode.
    const uint8_t *section_table;
    uint16_t section_count;
    dd_pe_section text, rdata, data, pdata;
    const uint8_t *runtime_functions;
    uint32_t pdata_count;
} dd_pe_image;

typedef struct {
    uint32_t begin_rva, end_rva; // Half-open RUNTIME_FUNCTION interval.
} dd_pe_function;

typedef struct {
    uint32_t site_rva, target_rva;
    uint8_t opcode;
} dd_pe_branch;

// The caller owns the read-only buffer. Use the file length or the mapped image span.
bool dd_pe_init_file(dd_pe_image *image, const void *base, size_t size);
bool dd_pe_init_mapped(dd_pe_image *image, const void *base, size_t size);
const uint8_t *dd_pe_rva(const dd_pe_image *image, uint32_t rva, size_t size);
bool dd_pe_find_function(const dd_pe_image *image, uint32_t rva, dd_pe_function *out);
bool dd_pe_chain_parent(const dd_pe_image *image, dd_pe_function part, dd_pe_function *out);

// Searches return zero on exhaustion. Start at from_rva (inclusive), then last hit + 1.
uint32_t dd_pe_find_ascii(const dd_pe_image *image, const char *literal, uint32_t from_rva);
// scope == NULL selects .text. Each mask character consumes one byte ('x' or '?').
uint32_t dd_pe_find_aob(const dd_pe_image *image, const dd_pe_function *scope,
                        const uint8_t *pattern, const char *mask, uint32_t from_rva);

// Match up to 32 exact NUL-terminated strings at RIP-relative LEA destinations.
// Bit i identifies strings[i]. Start *index at zero to iterate distinct .pdata owners.
uint32_t dd_pe_string_refs(const dd_pe_image *image, dd_pe_function fn,
                           const char *const *strings, size_t count);
uint32_t dd_pe_next_xrefs(const dd_pe_image *image, const char *const *strings,
                          size_t count, uint32_t *index, dd_pe_function *out);

// Signed displacement at disp (four readable bytes), relative to next_rva.
// Returns zero if the result is not a positive 32-bit RVA.
uint32_t dd_pe_rel32(uint32_t next_rva, const uint8_t *disp);

// Byte scans, not a full decoder. Start site_rva / *index at zero. Branches include
// E8 to leaf functions and E9 outside the current interval. Callers are deduplicated.
bool dd_pe_next_branch(const dd_pe_image *image, dd_pe_function fn, dd_pe_branch *branch);
bool dd_pe_calls(const dd_pe_image *image, dd_pe_function fn, uint32_t target_rva);
bool dd_pe_next_caller(const dd_pe_image *image, uint32_t target_rva,
                       uint32_t *index, dd_pe_function *out);
