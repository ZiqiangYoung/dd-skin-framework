#include "art_parser.h"

#include <float.h>

typedef enum { END, INVALID, RECORD, FIELD, VALUE, QUOTED } token_type;
typedef struct {
    token_type type;
    const char *start, *end;
} token;

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool comment(const char *p, const char *end)
{
    return end - p >= 2 && p[0] == '/' && p[1] == '/';
}

static bool value_token(token t)
{
    return t.type == VALUE || t.type == QUOTED;
}

static bool escaped(const char *p, const char *end)
{
    return *p == '\\' && p + 1 < end && (p[1] == '"' || p[1] == '\\');
}

// Only quoted strings decode \" and \\. Keep other backslashes literally.
// A // comment may touch the preceding token, but never starts inside quotes.
static token next_token(const char **cursor, const char *end)
{
    const char *p = *cursor;
    for (;;) {
        while (p < end && (unsigned char)*p <= ' ')
            ++p;
        if (!comment(p, end))
            break;
        while (p < end && *p != '\n' && *p != '\r')
            ++p;
    }
    if (p == end)
        return (token){END, end, end};

    if (*p == '"') {
        const char *start = ++p;
        while (p < end && *p != '"' && *p != '\n' && *p != '\r' && *p) {
            if (escaped(p, end))
                ++p;
            ++p;
        }
        if (p == end || *p != '"')
            return (token){INVALID, start, p};
        *cursor = p + 1;
        if (*cursor < end && (unsigned char)**cursor > ' ' && !comment(*cursor, end))
            return (token){INVALID, start, p};
        return (token){QUOTED, start, p};
    }

    const char *start = p;
    while (p < end && (unsigned char)*p > ' ' && *p != '"' && *p != ':' && !comment(p, end))
        ++p;
    if (p == start || (p < end && *p == '"') || (*start == '.' && p == start + 1))
        return (token){INVALID, start, p};
    const char *after = p;
    while (after < end && (*after == ' ' || *after == '\t'))
        ++after;
    if (after < end && *after == ':') {
        if (*start == '.')
            return (token){INVALID, start, p};
        *cursor = after + 1;
        return (token){RECORD, start, p};
    }
    *cursor = p;
    bool key = *start == '.' && p - start > 1 && !digit(start[1]);
    return (token){key ? FIELD : VALUE, start, p};
}

static bool equals(token t, const char *name)
{
    const char *p = t.start;
    while (p < t.end && *name && *p == *name) {
        ++p;
        ++name;
    }
    return p == t.end && !*name;
}

static bool skill_kind(token t, dd_art_skill_kind *kind)
{
    if (equals(t, "combat_skill"))
        *kind = DD_ART_COMBAT;
    else if (equals(t, "riposte_skill"))
        *kind = DD_ART_RIPOSTE;
    else if (equals(t, "combat_move_skill"))
        *kind = DD_ART_MOVE;
    else
        return false;
    return true;
}

static void begin_skill(dd_art_skill *s, dd_art_skill_kind kind)
{
    // Every record starts with explicit removals.
    s->kind = kind;
    s->has_level = false;
    s->level = 0;
    s->id = s->anim = s->fx = "";
    s->targfx = s->targheadfx = s->targchestfx = "";
    s->misstargfx = s->misstargheadfx = s->misstargchestfx = "";
    s->has_area_pos_offset = s->has_target_area_pos_offset = false;
    s->area_pos_offset[0] = s->area_pos_offset[1] = 0;
    s->target_area_pos_offset[0] = s->target_area_pos_offset[1] = 0;
}

// Locale-independent decimal with optional sign, fraction and exponent.
static bool number(token t, float *out)
{
    const char *p = t.start;
    bool negative = p < t.end && *p == '-';
    if (p < t.end && (negative || *p == '+'))
        ++p;
    double value = 0, scale = 1;
    bool fraction = false, any = false;
    while (p < t.end) {
        if (*p == '.' && !fraction) {
            fraction = true;
        } else if (digit(*p)) {
            any = true;
            if (fraction)
                scale *= 0.1;
            else
                value *= 10;
            value += (*p - '0') * scale;
        } else {
            break;
        }
        ++p;
    }
    if (p < t.end && (*p == 'e' || *p == 'E')) {
        ++p;
        bool minus = p < t.end && *p == '-';
        if (p < t.end && (minus || *p == '+'))
            ++p;
        if (p == t.end || !digit(*p))
            return false;
        unsigned exponent = 0;
        while (p < t.end && digit(*p)) {
            exponent = exponent * 10 + (*p++ - '0');
            if (exponent > DBL_MAX_10_EXP)
                return false;
        }
        for (unsigned i = 0; i < exponent; ++i)
            value *= minus ? 0.1 : 10;
    }
    if (!any || p != t.end || value > FLT_MAX)
        return false;
    *out = (float)(negative ? -value : value);
    return true;
}

static bool set_level(dd_art_skill *s, token t)
{
    uint32_t level = 0;
    if (t.start == t.end)
        return false;
    for (const char *p = t.start; p < t.end; ++p) {
        if (!digit(*p) || level > (UINT32_MAX - (*p - '0')) / 10)
            return false;
        level = level * 10 + (*p - '0');
    }
    s->level = level;
    s->has_level = true;
    return true;
}

static bool set_offset(dd_art_skill *s, bool target, token first, token second)
{
    float x, y;
    if (!value_token(second) || !number(first, &x) || !number(second, &y))
        return false;
    float *xy = target ? s->target_area_pos_offset : s->area_pos_offset;
    xy[0] = x;
    xy[1] = y;
    if (target)
        s->has_target_area_pos_offset = true;
    else
        s->has_area_pos_offset = true;
    return true;
}

static const char **string_field(dd_skin_art_table *art, dd_art_skill *s, token record, token key)
{
    if (s) {
        if (equals(key, ".id")) return &s->id;
        if (equals(key, ".anim")) return &s->anim;
        if (equals(key, ".fx")) return &s->fx;
        if (equals(key, ".targfx")) return &s->targfx;
        if (equals(key, ".targheadfx")) return &s->targheadfx;
        if (equals(key, ".targchestfx")) return &s->targchestfx;
        if (equals(key, ".misstargfx")) return &s->misstargfx;
        if (equals(key, ".misstargheadfx")) return &s->misstargheadfx;
        if (equals(key, ".misstargchestfx")) return &s->misstargchestfx;
    } else if (equals(record, "act_out_display")) {
        if (equals(key, ".attack_friendly_anim")) return &art->attack_friendly_anim;
        if (equals(key, ".attack_friendly_fx")) return &art->attack_friendly_fx;
        if (equals(key, ".attack_friendly_targchestfx")) return &art->attack_friendly_targchestfx;
        if (equals(key, ".attack_friendly_sfx")) return &art->attack_friendly_sfx;
    } else if (equals(record, "commonfx") && equals(key, ".deathfx")) {
        return &art->deathfx;
    }
    return NULL;
}

static char decoded(token *value)
{
    if (value->type == QUOTED && escaped(value->start, value->end))
        ++value->start;
    return *value->start++;
}

static bool same_id(token a, token b)
{
    while (a.start < a.end && b.start < b.end) {
        if (decoded(&a) != decoded(&b))
            return false;
    }
    return a.start == a.end && b.start == b.end;
}

// Only inspect already validated records. This keeps failures allocation-free
// with an allocate-only API. Compare the final .id, including decoded escapes.
static bool repeated(const char *p, const char *end, dd_art_skill_kind kind, token id)
{
    bool match = false, equal = false;
    for (;;) {
        token t = next_token(&p, end);
        if (t.type == RECORD || t.type == END) {
            if (equal || t.type == END)
                return equal;
            dd_art_skill_kind other;
            match = skill_kind(t, &other) && other == kind;
        } else if (match && t.type == FIELD && equals(t, ".id")) {
            equal = same_id(next_token(&p, end), id);
        }
    }
}

// The first pass validates and sizes the table. The second copies the same
// fields into its trailing storage. Unknown fields may have lists of values.
static const char *records(const char *text, const char *end, dd_skin_art_table *art, char *strings)
{
    const char *p = text;
    token record = next_token(&p, end);
    art->has_act_out_display = false;
    art->skill_count = 0;
    while (record.type != END) {
        if (record.type != RECORD)
            return "invalid Art record or quoting";
        dd_art_skill scratch, *s = NULL;
        dd_art_skill_kind kind;
        token id = {END, text, text};
        if (skill_kind(record, &kind)) {
            s = strings ? &art->skills[art->skill_count] : &scratch;
            begin_skill(s, kind);
        } else if (equals(record, "act_out_display")) {
            art->has_act_out_display = true;
        }
        token key = next_token(&p, end);
        if (key.type != FIELD)
            return "expected Art field after record name";
        while (key.type == FIELD) {
            token value = next_token(&p, end);
            if (!value_token(value))
                return "missing Art field value or malformed quotes";
            const char **field = string_field(art, s, record, key);
            if (field) {
                if (s && field == &s->id)
                    id = value;
                if (strings) {
                    *field = strings;
                    while (value.start < value.end)
                        *strings++ = decoded(&value);
                    *strings++ = '\0';
                }
            } else if (s && equals(key, ".level")) {
                if (!set_level(s, value))
                    return "invalid Art .level";
            } else if (s && (equals(key, ".area_pos_offset") || equals(key, ".target_area_pos_offset"))) {
                if (!set_offset(s, equals(key, ".target_area_pos_offset"), value, next_token(&p, end)))
                    return "invalid Art position offset";
            } else {
                do {
                    key = next_token(&p, end);
                } while (value_token(key));
                continue;
            }
            key = next_token(&p, end);
            if (value_token(key))
                return "extra Art field value";
        }
        if (s) {
            if (id.start == id.end)
                return "missing or empty Art skill .id";
            if (!strings && repeated(text, record.start, kind, id))
                return "duplicate Art skill (kind, id), including multiple levels";
            ++art->skill_count;
        }
        record = key;
    }
    return NULL;
}

const dd_skin_art_table *dd_art_parse_ex(const char *text, size_t size,
                                         dd_art_allocate allocate, void *context,
                                         const char **error)
{
    const char *ignored;
    if (!error)
        error = &ignored;
    *error = "invalid Art input";
    if (!text || !allocate || size > PTRDIFF_MAX)
        return NULL;
    const char *end = text + size;
    // Skip an optional UTF-8 BOM (EF BB BF).
    if (size >= 3 && (unsigned char)text[0] == 0xef && (unsigned char)text[1] == 0xbb &&
        (unsigned char)text[2] == 0xbf)
        text += 3;
    for (const char *p = text; p < end; ++p) {
        if ((unsigned char)*p < ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            return NULL;
    }

    dd_skin_art_table scratch;
    *error = records(text, end, &scratch, NULL);
    if (*error)
        return NULL;
    // Each copied value has at least one delimiter or quote for its terminator.
    size_t bytes = sizeof(dd_skin_art_table) + size + 1;
    size_t count = scratch.skill_count;
    if (count > (SIZE_MAX - bytes) / sizeof(dd_art_skill)) {
        *error = "Art table too large";
        return NULL;
    }
    dd_skin_art_table *art = allocate(context, bytes + count * sizeof(dd_art_skill));
    if (!art) {
        *error = "Art allocation failed";
        return NULL;
    }
    art->attack_friendly_anim = art->attack_friendly_fx = "";
    art->attack_friendly_targchestfx = art->attack_friendly_sfx = art->deathfx = "";
    *error = records(text, end, art, (char *)(art->skills + count));
    return *error ? NULL : art;
}

const dd_skin_art_table *dd_art_parse(const char *text, size_t size,
                                      dd_art_allocate allocate, void *context)
{
    return dd_art_parse_ex(text, size, allocate, context, NULL);
}

static const dd_art_skill *lookup(const dd_skin_art_table *art, const char *skill_id,
                                  const dd_art_skill_kind *kind)
{
    if (!art || !skill_id)
        return NULL;
    const dd_art_skill *found = NULL;
    for (size_t i = 0; i < art->skill_count; ++i) {
        const dd_art_skill *s = &art->skills[i];
        if (kind && s->kind != *kind)
            continue;
        const char *a = s->id, *b = skill_id;
        while (*a && *a == *b) {
            ++a;
            ++b;
        }
        if (*a == *b) {
            if (found)
                return NULL;
            found = s;
        }
    }
    return found;
}

const dd_art_skill *dd_art_find_skill_of_kind(const dd_skin_art_table *art,
                                               const char *skill_id, dd_art_skill_kind kind)
{
    return lookup(art, skill_id, &kind);
}

const dd_art_skill *dd_art_find_skill(const dd_skin_art_table *art, const char *skill_id)
{
    return lookup(art, skill_id, NULL);
}
