/* Typed indexed object schemas. The same field visitor projects an object into
 * declarations and lowers the declarations to the file writer's input.
 * References always go through the document symbol table. */
#include "objects.h"
#include "../language/literal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef nmf_ast_value_t value;
typedef nmf_ast_root_t root;
#define field nmf_ast_record_field
#define countof(a) (sizeof(a) / sizeof((a)[0]))
#define item(a, i) ((a)->as.array.items[i])
#define EACH(i, n) for (size_t i = 0; !c->error && i < (n); ++i)

enum {
    BASE = 1,
    PIN = 2,
    POUT = 3,
    OP = 4,
    LINK = 6,
    BEHAVIOR = 8,
    PORT = 9,
    SCENE = 10,
    ANIM = 15,
    KEYED = 18,
    LEVEL = 21,
    GROUP = 23,
    SOUND = 25,
    HUD = 27,
    MAT = 30,
    TEX = 31,
    MESH = 32,
    ENTITY = 33,
    PLAIN_CAMERA = 34,
    CAMERA = 35,
    POINT = 36,
    SPRITE = 37,
    LIGHT = 39,
    MODEL = 41,
    CURVE = 43,
    LOCAL = 45,
    PARAM = 46,
    TABLE = 52
};
static const char *const types[] = {
    [BASE] = "Object", [SCENE] = "Scene", [PLAIN_CAMERA] = "Camera",
    [PIN] = "ParameterIn",      [POUT] = "ParameterOut",    [OP] = "ParameterOperation",
    [LINK] = "BehaviorLink",    [BEHAVIOR] = "Behavior",    [PORT] = "BehaviorIO",
    [ANIM] = "ObjectAnimation", [KEYED] = "KeyedAnimation", [LEVEL] = "Level",
    [GROUP] = "Group",          [SOUND] = "WaveSound",      [HUD] = "Entity2D",
    [MAT] = "Material",         [TEX] = "Texture",          [MESH] = "Mesh",
    [ENTITY] = "Entity3D",      [CAMERA] = "TargetCamera",  [POINT] = "CurvePoint",
    [SPRITE] = "Sprite3D",      [LIGHT] = "TargetLight",    [MODEL] = "Object3D",
    [CURVE] = "Curve",          [LOCAL] = "ParameterLocal", [PARAM] = "Parameter",
    [TABLE] = "DataArray"};

typedef struct {
    nmf_text_t name;
    uint32_t index;
} symbol;
typedef struct relocations relocations;
typedef struct {
    const value *v;
    size_t used;
    bool array;
} scope;
typedef struct {
    nmf_buffer_t *text; /* Non-null when reading a file. */
    nmf_buffer_t binary;
    const char *error;
    char detail[180];
    const uint32_t *src;
    size_t pos, end, start;
    scope stack[16];
    unsigned depth;
    symbol *symbols;
    unsigned *classes;
    uint32_t *ids, *flags;
    size_t count;
    unsigned cls;
    relocations *saved;
    nmf_buffer_t *cell_positions;
    uint32_t attribute_refs, attribute_values, attribute_manager, mesh_ref, mesh_list;
    uint32_t manager_pos, child_pos;
    uint32_t *columns;
    size_t column_count, vertices;
    bool geometry; /* Write a mesh's faces and vertices as one `geometry` byte field. */
    /* In a parameter nested in a state chunk: its sub-chunk is not in file
     * mode and lists no IDs, so an object is the ID it had when saved. */
    bool raw_ids;
} codec;

static int cmp(const void *aa, const void *bb)
{
    const symbol *a = aa, *b = bb;
    if (a->name.size != b->name.size)
        return a->name.size < b->name.size ? -1 : 1;
    return memcmp(a->name.data, b->name.data, a->name.size);
}

static bool kind(const value *v, nmf_value_kind_t k)
{
    return v && v->kind == k;
}
static void bad(codec *c, const char *why)
{
    if (!c->error)
        c->error = why;
}
static uint32_t get(codec *c)
{
    if (c->pos >= c->end) {
        bad(c, "truncated field");
        return 0;
    }
    return c->src[c->pos++];
}
static void put(codec *c, uint32_t x)
{
    nmf_append(&c->binary, &x, 4);
    if (c->binary.failed)
        bad(c, "allocation");
    c->pos++;
}
static const value *arg(codec *c, const char *key)
{
    if (c->error)
        return NULL;
    scope *s = &c->stack[c->depth];
    size_t i = s->used++;
    if (c->text) {
        if (i)
            nmf_printf(c->text, ", ");
        if (key)
            nmf_printf(c->text, "%s: ", key);
        return NULL;
    }
    const value *v = NULL;
    if (s->array) {
        if (!key && i < s->v->as.array.count)
            v = item(s->v, i);
    } else if (key)
        v = field(s->v, key);
    if (!v)
        bad(c, key ? key : "missing array element");
    return v;
}

static void enter(codec *c, const char *key, bool array)
{
    const value *v = arg(c, key);
    if (!c->error) {
        if (c->text)
            nmf_printf(c->text, array ? "[" : "{");
        else if (!kind(v, array ? NMF_VALUE_ARRAY : NMF_VALUE_RECORD))
            bad(c, "expected list or object");
    }
    ++c->depth;
    c->stack[c->depth] = (scope){v, 0, array};
}
static void leave(codec *c)
{
    scope *s = &c->stack[c->depth--];
    if (c->error)
        return;
    if (c->text)
        nmf_printf(c->text, s->array ? "]" : "}");
    else if (s->used != (s->array ? s->v->as.array.count : s->v->as.record.count))
        bad(c, "unexpected field or wrong list length");
}

static uint32_t uint_value(codec *c, const value *v)
{
    if (!kind(v, NMF_VALUE_UNSIGNED) || v->as.unsigned_integer > UINT32_MAX) {
        bad(c, "expected uint32");
        return 0;
    }
    return (uint32_t)v->as.unsigned_integer;
}
static uint32_t integer(codec *c, const char *key)
{
    const value *v = arg(c, key);
    if (c->text) {
        uint32_t x = get(c);
        nmf_printf(c->text, "%u", x);
        return x;
    }
    uint32_t x = uint_value(c, v);
    put(c, x);
    return x;
}
static void number(codec *c, const char *key, bool real)
{
    const value *v = arg(c, key);
    if (c->error)
        return;
    if (c->text) {
        uint32_t x = get(c);
        if (real) {
            float f;
            memcpy(&f, &x, 4);
            if (!isfinite(f))
                bad(c, "non-finite real");
            else
                nmf_literal_write_float(c->text, f);
        } else
            nmf_printf(c->text, "%d", (int32_t)x);
    } else {
        double d = nmf_doc_number(v);
        if (!isfinite(d)) {
            bad(c, "expected number");
            return;
        }
        if (real) {
            float f = (float)d;
            uint32_t x;
            if (!isfinite(f))
                bad(c, "float out of range");
            memcpy(&x, &f, 4);
            put(c, x);
        } else if (d < INT32_MIN || d > INT32_MAX || d != trunc(d))
            bad(c, "expected int32");
        else
            put(c, (uint32_t)(int32_t)d);
    }
}
static void real(codec *c, const char *key)
{
    number(c, key, true);
}
static void vector(codec *c, const char *key, size_t n, bool floats)
{
    enter(c, key, true);
    EACH(i, n)
    {
        if (floats)
            real(c, NULL);
        else
            integer(c, NULL);
    }
    leave(c);
}
static nmf_guid_t guid(codec *c, const char *key)
{
    const value *v = arg(c, key);
    nmf_guid_t g = {0};
    if (c->text) {
        g.d1 = get(c);
        g.d2 = get(c);
        nmf_printf(c->text, "guid\"%08x-%08x\"", g.d1, g.d2);
    } else if (v && nmf_ast_guid(v, &g)) {
        put(c, g.d1);
        put(c, g.d2);
    } else
        bad(c, "expected GUID");
    return g;
}
static void name(nmf_buffer_t *b, unsigned type, uint32_t i)
{
    nmf_printf(b, "%s_%u", nmf_plugin_class(type) ? "plugin" : types[type], i + 1);
}
struct relocations {
    size_t origin, count, next;
    nmf_buffer_t positions;
};
static uint32_t saved_ref(codec *, relocations *, const char *);
/* An object as the ID it had when saved, 0 for none: no object of the file. */
static void raw_ref(codec *c, const char *key)
{
    const value *v = arg(c, key);
    if (c->error)
        return;
    if (c->text) {
        uint32_t id = get(c);
        if (id)
            nmf_printf(c->text, "%u", id);
        else
            nmf_printf(c->text, "none");
    } else if (kind(v, NMF_VALUE_NONE))
        put(c, 0);
    else if (kind(v, NMF_VALUE_UNSIGNED))
        put(c, uint_value(c, v));
    else
        bad(c, "a nested parameter's object is the ID it was saved with, or none");
}
static void ref(codec *c, const char *key, unsigned type)
{
    if (c->raw_ids) {
        raw_ref(c, key);
        return;
    }
    if (c->saved) {
        saved_ref(c, c->saved, key);
        return;
    }
    const value *v = arg(c, key);
    if (c->error)
        return;
    uint32_t i = UINT32_MAX;
    if (c->text)
        i = get(c);
    else if (kind(v, NMF_VALUE_REF)) {
        if (v->port) {
            bad(c, "unresolved pulse reference");
            return;
        }
        symbol target = {v->as.text, 0};
        const symbol *s = bsearch(&target, c->symbols, c->count, sizeof(symbol), cmp);
        if (!s) {
            bad(c, "unknown object");
            return;
        }
        i = s->index;
    } else if (!kind(v, NMF_VALUE_NONE)) {
        bad(c, "expected object reference");
        return;
    }
    if (i != UINT32_MAX && (i >= c->count || (type && c->classes[i] != type))) {
        bad(c, "incompatible object reference");
        return;
    }
    if (c->text) {
        if (i == UINT32_MAX)
            nmf_printf(c->text, "none");
        else {
            nmf_printf(c->text, "&");
            name(c->text, c->classes[i], i);
        }
    } else
        put(c, i);
}
static size_t list(codec *c, const char *key)
{
    enter(c, key, true);
    if (c->error)
        return 0;
    if (c->text) {
        size_t n = get(c);
        if (n > c->end - c->pos)
            bad(c, "bad element count");
        return n;
    }
    size_t n = c->stack[c->depth].v->as.array.count;
    put(c, (uint32_t)n);
    return n;
}
static size_t refs(codec *c, const char *key, unsigned type)
{
    size_t n = list(c, key);
    EACH(i, n) ref(c, NULL, type);
    leave(c);
    return n;
}
static void pair(codec *c, const char *lo, const char *hi)
{
    if (c->text) {
        uint32_t x = get(c);
        arg(c, lo);
        nmf_printf(c->text, "%u", x & 65535);
        arg(c, hi);
        nmf_printf(c->text, "%u", x >> 16);
    } else {
        uint32_t a = uint_value(c, arg(c, lo)), b = uint_value(c, arg(c, hi));
        if (a > 65535 || b > 65535)
            bad(c, "expected uint16");
        put(c, a | (b << 16));
    }
}

static unsigned digit(char x)
{
    return x <= '9' ? x - '0' : x - 'a' + 10;
}
static void unhex(nmf_buffer_t *b, nmf_text_t hex)
{
    for (size_t i = 0; i + 1 < hex.size; i += 2) {
        unsigned char x = (digit(hex.data[i]) << 4) | digit(hex.data[i + 1]);
        nmf_append(b, &x, 1);
    }
}
static void print_hex(nmf_buffer_t *b, const void *data, size_t n)
{
    nmf_arena_t a = {0};
    nmf_text_t hex = nmf_literal_encode_bytes(&a, data, n);
    if (!hex.data)
        b->failed = true;
    else {
        nmf_printf(b, "bytes\"");
        nmf_append(b, hex.data, hex.size);
        nmf_printf(b, "\"");
    }
    nmf_arena_release(&a);
}
/* Native counted strings may include a terminator and uninitialized bytes
 * in the last word. Keep the logical string and its alignment separate. */
static void string_field(codec *c, const char *key, bool buffer)
{
    const value *v = arg(c, key);
    if (c->error)
        return;
    if (c->text) {
        size_t n = get(c), words = (n + 3) / 4;
        if (c->error || words > c->end - c->pos) {
            bad(c, "string length");
            return;
        }
        const char *p = (const char *)(c->src + c->pos);
        bool terminated = n && !p[n - 1];
        nmf_text_t s = {p, n - terminated};
        size_t pad = words * 4 - n;
        uint32_t bits = 0;
        memcpy(&bits, p + n, pad);
        if (buffer || !nmf_literal_valid_utf8(s))
            print_hex(c->text, p, n);
        else if (terminated)
            nmf_literal_write_string(c->text, s);
        else if (!n)
            nmf_printf(c->text, "none");
        else {
            nmf_printf(c->text, "{text: ");
            nmf_literal_write_string(c->text, s);
            nmf_printf(c->text, "}");
        }
        if (bits)
            nmf_printf(c->text, ", padding: %u", bits);
        c->pos += words;
    } else {
        bool term = kind(v, NMF_VALUE_STRING);
        if (kind(v, NMF_VALUE_RECORD) && v->as.record.count == 1 && kind(field(v, "text"), NMF_VALUE_STRING))
            v = field(v, "text");
        bool hex = kind(v, NMF_VALUE_BYTES);
        if (!hex && !kind(v, NMF_VALUE_STRING) && !kind(v, NMF_VALUE_NONE)) {
            bad(c, "text");
            return;
        }
        size_t n = hex ? v->as.text.size / 2 : kind(v, NMF_VALUE_NONE) ? 0 : v->as.text.size + term;
        put(c, (uint32_t)n);
        if (hex)
            unhex(&c->binary, v->as.text);
        else if (n)
            nmf_append(&c->binary, v->as.text.data, n);
        size_t pad = (4 - n % 4) % 4;
        uint32_t bits = 0;
        scope *s = &c->stack[c->depth];
        if (!s->array && field(s->v, "padding")) {
            bits = uint_value(c, arg(c, "padding"));
            if (bits >> (pad * 8))
                bad(c, "padding");
        }
        nmf_append(&c->binary, &bits, pad);
        c->pos += (n + 3) / 4;
    }
}
static void fixed(codec *c, uint32_t expected)
{
    if (!c->text)
        put(c, expected);
    else if (get(c) != expected)
        bad(c, "unexpected storage format");
}
static size_t reserve(codec *c)
{
    size_t pos = c->pos;
    if (c->text)
        get(c);
    else
        put(c, 0);
    return pos;
}
static void patch(codec *c, size_t pos, uint32_t x)
{
    if (c->error || c->binary.failed)
        return;
    if (c->text) {
        if (c->src[pos] != x) {
            snprintf(c->detail, sizeof(c->detail), "at %zu: expected %u, got %u", pos, c->src[pos], x);
            bad(c, c->detail);
        }
    } else
        memcpy(c->binary.data + pos * 4, &x, 4);
}
static bool present(codec *c, const char *key)
{
    return !c->error && !c->text && field(c->stack[c->depth].v, key);
}
static void marker(codec *c, const char *key);
static void behavior(codec *c)
{
    static const struct {
        uint32_t mask;
        const char *key;
        unsigned type;
    } lanes[] = {{256, "nodes", BEHAVIOR}, {0x80000, "links", LINK}, {0x4000, "operations", OP},
                 {512, "pins", PIN},       {1024, "pouts", POUT},    {0x20000, "locals", LOCAL},
                 {2048, "inputs", PORT},   {4096, "outputs", PORT}};
    uint32_t flags = integer(c, "flags");
    if (flags & 0x8000) {
        guid(c, "prototype");
        integer(c, "version");
    }
    if (flags & 4)
        number(c, "priority", false);
    if (flags & 16)
        integer(c, "compatible_class");
    if (flags & 0x40000)
        ref(c, "target", PIN);
    /* The target reference is stored before the lane mask. Native edits
     * also set CK_STATESAVE_BEHAVIORTARGET in that mask, while legacy
     * files may omit it for the same reference. Preserve both encodings. */
    const uint32_t target_bit = 0x01000000;
    uint32_t mask = c->text ? get(c) : 0;
    if (c->text ? (mask & target_bit) != 0 : present(c, "save_target")) {
        if (!(flags & 0x40000))
            bad(c, "save_target requires a behavior target");
        marker(c, "save_target");
        mask |= target_bit;
    }
    if (!c->text) {
        EACH(i, countof(lanes)) if (present(c, lanes[i].key)) mask |= lanes[i].mask;
        put(c, mask);
    }
    if ((flags & 0x8000) && (mask & 0x84100))
        bad(c, "prototype cannot contain graph");
    EACH(i, countof(lanes)) if (mask & lanes[i].mask) refs(c, lanes[i].key, lanes[i].type);
}
/* 0 and 1 read as false and true; other words as numbers. */
static void boolean(codec *c, const char *key)
{
    const value *v = arg(c, key);
    if (c->error)
        return;
    if (c->text) {
        uint32_t x = get(c);
        if (x <= 1)
            nmf_printf(c->text, x ? "true" : "false");
        else
            nmf_printf(c->text, "%u", x);
    } else if (kind(v, NMF_VALUE_BOOL))
        put(c, v->as.boolean ? 1 : 0);
    else
        put(c, uint_value(c, v));
}
static bool finite_bits(uint32_t x)
{
    return (x & 0x7f800000u) != 0x7f800000u;
}

static void embedded(codec *c, const char *key);
static void parameter(codec *c)
{
    nmf_guid_t g = guid(c, "type");
    uint32_t mode;
    if (c->text)
        mode = get(c);
    else {
        mode = present(c, "reference")                       ? 2
               : present(c, "state")                         ? 0
               : present(c, "manager")                       ? 4
               : (present(c, "value") || present(c, "data")) ? 1
                                                             : 3;
        if (mode != 4)
            put(c, mode);
    }
    if (mode == 0)
        embedded(c, "state");
    else if (mode == 2)
        ref(c, "reference", 0);
    else if (mode == 1) {
        switch (g.d1) {
        case 0x5a5716fd:
            fixed(c, 4);
            number(c, "value", false);
            break;
        case 0x1ad52a8e:
            fixed(c, 4);
            boolean(c, "value");
            break;
        case 0x11262cf5:
            /* An angle: radians as a float, kept as bytes when not a number. */
            if (c->text ? c->end - c->pos == 2 && c->src[c->pos] == 4 && finite_bits(c->src[c->pos + 1])
                        : present(c, "value")) {
                fixed(c, 4);
                real(c, "value");
            } else
                string_field(c, "data", true);
            break;
        case 0x34517df5:
            guid(c, "value");
            break;
        case 0x47884c3f:
            if (c->text ? c->end - c->pos != 2 : present(c, "data"))
                string_field(c, "data", true);
            else {
                fixed(c, 4);
                real(c, "value");
            }
            break;
        case 0x668649c8:
            fixed(c, 24);
            vector(c, "value", 6, true);
            break;
        case 0x54b4422b:
        case 0xf3c84b4e:
            fixed(c, 4);
            real(c, "value");
            break;
        case 0x13b01b3c:
        case 0x48824eae:
            fixed(c, 12);
            vector(c, "value", 3, true);
            break;
        case 0x4efcb34a:
            fixed(c, 8);
            vector(c, "value", 2, true);
            break;
        case 0x57d42fee:
        case 0x7ab20d20:
        case 0x06c439ee:
            fixed(c, 16);
            vector(c, "value", 4, true);
            break;
        case 0x643f046e:
            fixed(c, 64);
            vector(c, "value", 16, true);
            break;
        case 0x6bd010e2:
            string_field(c, "value", false);
            break;
        default:
            /* Preserve genuine variable-length parameter buffers as data.
             * Native enum values, including unknown plugin enums, are words. */
            if (g.d1 != 0x4d082c90 &&
                (c->text ? c->pos < c->end && c->src[c->pos] == 4 : present(c, "value"))) {
                fixed(c, 4);
                integer(c, "value");
            } else
                string_field(c, "data", true);
            break;
        }
    } else if (mode != 3) {
        if (c->text && !c->error)
            --c->pos;
        c->manager_pos = (uint32_t)(c->pos - c->start);
        guid(c, "manager");
        integer(c, "index");
    }
}

static void vertices(codec *c)
{
    size_t count = integer(c, "count");
    uint32_t flags = integer(c, "flags");
    size_t length = reserve(c);
    if (!count || count > UINT16_MAX + 1u || flags > 15)
        bad(c, "vertex layout");
    vector(c, "positions", count * 3, true);
    vector(c, "colors", flags & 1 ? 1 : count, false);
    vector(c, "specular", flags & 2 ? 1 : count, false);
    if (!(flags & 4))
        vector(c, "normals", count * 3, true);
    vector(c, "uv", flags & 8 ? 2 : count * 2, true);
    patch(c, length, (uint32_t)(c->pos - length));
    c->vertices = count;
}
static void faces(codec *c, const char *key)
{
    size_t n = list(c, key);
    EACH(i, n)
    {
        enter(c, NULL, true);
        pair(c, NULL, NULL);
        pair(c, NULL, NULL);
        leave(c);
    }
    leave(c);
}
static void channels(codec *c, const char *key)
{
    size_t n = list(c, key);
    EACH(i, n)
    {
        enter(c, NULL, false);
        ref(c, "material", MAT);
        integer(c, "flags");
        integer(c, "source_blend");
        integer(c, "destination_blend");
        size_t count = list(c, "uv");
        EACH(j, count) vector(c, NULL, 2, true);
        leave(c);
        leave(c);
    }
    leave(c);
}
static void columns(codec *c, const char *key)
{
    size_t n = list(c, key);
    free(c->columns);
    c->columns = calloc(n, sizeof(uint32_t));
    if (n && !c->columns)
        bad(c, "column allocation");
    c->column_count = n;
    static const char *const labels[] = {NULL, "int", "float", "str", "Object", "Parameter"};
    EACH(i, n)
    {
        enter(c, NULL, false);
        string_field(c, "name", false);
        const value *v = arg(c, "type");
        unsigned t = 0;
        if (c->text) {
            t = get(c);
            if (t && t < countof(labels))
                nmf_printf(c->text, "%s", labels[t]);
        } else {
            for (t = 1; t < countof(labels); ++t)
                if (!strcmp(nmf_doc_word(v), labels[t]))
                    break;
            put(c, t);
        }
        if (!t || t >= countof(labels))
            bad(c, "column type");
        if (t == 5)
            guid(c, "guid");
        c->columns[i] = t;
        leave(c);
    }
    leave(c);
}
static void inline_parameter(codec *, const char *);
static void rows(codec *c, const char *key)
{
    size_t n = list(c, key);
    if (n && !c->column_count)
        bad(c, "columns must precede rows");
    EACH(i, n)
    {
        enter(c, NULL, true);
        EACH(j, c->column_count)
        {
            switch (c->columns[j]) {
            case 1:
                number(c, NULL, false);
                break;
            case 2:
                real(c, NULL);
                break;
            case 3:
                enter(c, NULL, false);
                string_field(c, "text", false);
                leave(c);
                break;
            case 4:
                ref(c, NULL, 0);
                break;
            case 5:
                if (c->saved) {
                    uint32_t offset = c->pos - c->saved->origin;
                    nmf_append(c->cell_positions, &offset, 4);
                    inline_parameter(c, NULL);
                } else
                    ref(c, NULL, 0);
                break;
            }
        }
        leave(c);
    }
    leave(c);
}

/* The editor uses persistent IDs whereas graph edges use table indices.
 * Rebuild the layout's relocation list as each saved reference is visited. */
static uint32_t saved_ref(codec *c, relocations *r, const char *key)
{
    size_t at = c->pos - r->origin;
    const value *v = arg(c, key);
    uint32_t id = 0, i = UINT32_MAX;
    bool tracked = false;
    if (c->error)
        return i;
    if (c->text) {
        id = get(c);
        if (r->count && c->src[r->next] == at) {
            tracked = true;
            r->count--;
            r->next++;
        }
        if (id)
            for (size_t j = 0; j < c->count; ++j)
                if (c->ids[j] == id) {
                    i = j;
                    break;
                }
        if (!tracked && !id)
            nmf_printf(c->text, "none");
        else if (i < c->count) {
            nmf_printf(c->text, "&");
            name(c->text, c->classes[i], i);
        } else
            nmf_printf(c->text, "%u", id);
    } else {
        if (kind(v, NMF_VALUE_REF)) {
            if (v->port) {
                bad(c, "unresolved pulse reference");
                return i;
            }
            symbol target = {v->as.text, 0};
            const symbol *s = bsearch(&target, c->symbols, c->count, sizeof(symbol), cmp);
            if (!s)
                bad(c, "missing layout object");
            else {
                i = s->index;
                id = c->ids[i];
            }
            tracked = true;
        } else if (!kind(v, NMF_VALUE_NONE)) {
            id = uint_value(c, v);
            tracked = true;
        }
        put(c, id);
    }
    if (tracked) {
        uint32_t x = at;
        nmf_append(&r->positions, &x, 4);
        if (r->positions.failed)
            bad(c, "allocation");
    }
    return i;
}
static void layout_body(codec *c, relocations *r, bool script, bool block)
{
    size_t n = list(c, "routes");
    EACH(i, n)
    {
        enter(c, NULL, false);
        integer(c, "style");
        saved_ref(c, r, "link");
        saved_ref(c, r, "from");
        number(c, "out_index", false);
        integer(c, "out_type");
        size_t points = list(c, "points");
        EACH(j, points) vector(c, NULL, 2, true);
        leave(c);
        saved_ref(c, r, "to");
        number(c, "in_index", false);
        integer(c, "in_type");
        leave(c);
    }
    leave(c);
    n = list(c, "operations");
    EACH(i, n)
    {
        enter(c, NULL, false);
        saved_ref(c, r, "operation");
        vector(c, "position", 2, true);
        leave(c);
    }
    leave(c);
    n = list(c, "comments");
    EACH(i, n)
    {
        enter(c, NULL, false);
        vector(c, "bounds", 4, true);
        string_field(c, "text", false);
        leave(c);
    }
    leave(c);
    if (block)
        return;
    const char *lanes[] = {"locals",         "shared",         "inward_inputs",
                           "outward_inputs", "inward_outputs", "outward_outputs"};
    EACH(k, (script ? 2u : 6u))
    {
        n = list(c, lanes[k]);
        EACH(i, n)
        {
            enter(c, NULL, false);
            number(c, "x", false);
            number(c, "y", false);
            leave(c);
        }
        leave(c);
        if (k < 2)
            vector(c, k ? "shared_styles" : "local_styles", n, false);
        if (k == 1) {
            enter(c, "shared_sources", true);
            EACH(j, n) saved_ref(c, r, NULL);
            leave(c);
        }
    }
}
#include "sectioned_layout.inc"

static void layout(codec *c, const char *key)
{
    size_t length = reserve(c);
    c->child_pos = (uint32_t)(length - c->start);
    if (c->text ? (!c->error && !c->src[length]) : kind(field(c->stack[0].v, key), NMF_VALUE_NONE)) {
        arg(c, key);
        if (c->text)
            nmf_printf(c->text, "none");
        c->child_pos = 0;
        return;
    }
    const value *parts = c->text ? NULL : field(c->stack[0].v, key);
    if (c->text ? c->pos < c->end && !c->src[c->pos]
                : kind(parts, NMF_VALUE_ARRAY) && parts->as.array.count && field(item(parts, 0), "sectioned")) {
        sectioned_layout(c, key, length);
        return;
    }
    fixed(c, UINT32_MAX);
    fixed(c, 0x70000);
    size_t size = reserve(c);
    fixed(c, 0);
    size_t id_count = reserve(c);
    fixed(c, 0);
    fixed(c, 0);
    relocations r = {.origin = c->pos};
    if (c->text && !c->error) {
        r.count = c->src[id_count];
        r.next = c->pos + c->src[size];
        if (r.next + r.count != c->end)
            bad(c, "layout bounds");
    }
    fixed(c, 1);
    fixed(c, 0);
    fixed(c, 21);
    size_t n = list(c, key);
    EACH(i, n)
    {
        enter(c, NULL, false);
        uint32_t node = saved_ref(c, &r, "node");
        uint32_t flags = node < c->count ? c->flags[node] : 0x8000;
        bool script = !i && (flags & 2);
        uint32_t style = integer(c, "style");
        integer(c, i ? "depth" : "index");
        vector(c, "position", 2, true);
        if (script) {
            vector(c, "start", 2, true);
            real(c, "height");
            fixed(c, 0);
            fixed(c, 0);
            integer(c, "color");
        } else {
            vector(c, "size", 2, true);
            vector(c, "expanded", 2, true);
        }
        if (!(style & 32768))
            layout_body(c, &r, script, (flags & 32768) != 0);
        leave(c);
    }
    leave(c);
    patch(c, size, (uint32_t)(c->pos - r.origin));
    patch(c, id_count, (uint32_t)r.positions.size / 4);
    EACH(i, r.positions.size / 4) fixed(c, ((uint32_t *)r.positions.data)[i]);
    free(r.positions.data);
    patch(c, length, (uint32_t)(c->pos - length - 1));
}

static void inline_parameter(codec *c, const char *key)
{
    if (c->depth > 10) {
        bad(c, "parameter nesting");
        return;
    }
    size_t length = reserve(c);
    fixed(c, POUT);
    fixed(c, 0x7000a);
    size_t size = reserve(c);
    fixed(c, 0);
    fixed(c, 0);
    fixed(c, 0);
    size_t managers = reserve(c);
    size_t origin = c->start;
    size_t saved_end = c->end;
    uint32_t previous = c->manager_pos;
    c->start = c->pos;
    c->manager_pos = 0;
    if (c->text && !c->error) {
        if (c->src[size] > saved_end - c->start)
            bad(c, "inline parameter bounds");
        else
            c->end = c->start + c->src[size];
    }
    fixed(c, 64);
    fixed(c, 0);
    bool raw = c->raw_ids;
    c->raw_ids = true;
    enter(c, key, false);
    parameter(c);
    leave(c);
    c->raw_ids = raw;
    c->end = saved_end;
    patch(c, size, (uint32_t)(c->pos - c->start));
    patch(c, managers, c->manager_pos ? 1 : 0);
    if (c->manager_pos)
        fixed(c, c->manager_pos);
    c->start = origin;
    c->manager_pos = previous;
    patch(c, length, (uint32_t)(c->pos - length - 1));
}

static void curve_keys(codec *c)
{
    size_t size = reserve(c);
    fixed(c, 14);
    fixed(c, 0x7000a);
    size_t length = reserve(c);
    fixed(c, 0);
    fixed(c, 2);
    fixed(c, 0);
    fixed(c, 0);
    fixed(c, 256);
    fixed(c, 0);
    size_t n = list(c, "keys");
    EACH(i, n) fixed(c, 0);
    size_t interpolation = reserve(c);
    EACH(i, n)
    {
        enter(c, NULL, false);
        integer(c, "flags");
        vector(c, "point", 2, true);
        vector(c, "tcb", 3, true);
        vector(c, "ease", 2, true);
        vector(c, "tangents", 4, true);
        leave(c);
    }
    leave(c);
    const value *v = arg(c, "interpolation");
    if (c->text && !c->error)
        nmf_printf(c->text, "%u", c->src[interpolation]);
    else if (!c->error)
        patch(c, interpolation, uint_value(c, v));
    patch(c, length, (uint32_t)(c->pos - length - 5));
    fixed(c, UINT32_MAX);
    fixed(c, 2);
    patch(c, size, (uint32_t)(c->pos - size - 1));
}

static void embedded(codec *c, const char *key)
{
    if (c->depth > 10) {
        bad(c, "nested state");
        return;
    }
    c->child_pos = (uint32_t)(c->pos - c->start);
    size_t size = reserve(c);
    if (c->text ? (!c->error && !c->src[size]) : kind(field(c->stack[c->depth].v, key), NMF_VALUE_NONE)) {
        arg(c, key);
        if (c->text)
            nmf_printf(c->text, "none");
        c->child_pos = 0;
        return;
    }
    enter(c, key, false);
    unsigned cls = integer(c, "class");
    fixed(c, 0x70000);
    size_t length = reserve(c);
    /* Set when the chunk holds places in the file's object table: CK2 saves
     * a Collection of objects so, and every other state here without. */
    size_t file = reserve(c);
    fixed(c, 0);
    size_t children = reserve(c);
    fixed(c, 0);
    size_t start = c->pos;
    size_t saved_end = c->end;
    if (c->text && !c->error) {
        if (c->src[length] > saved_end - start)
            bad(c, "state bounds");
        else
            c->end = start + c->src[length];
    }
    unsigned tag = integer(c, "type");
    fixed(c, 0);
    size_t listed = 0;
    nmf_buffer_t positions = {0};
    if (cls == 14 && tag == 14) {
        uint32_t at = 2;
        nmf_append(&positions, &at, 4);
        curve_keys(c);
    } else if (!cls && tag == 0x12348765) {
        size_t n = list(c, "parameters");
        EACH(i, n)
        {
            uint32_t at = c->pos - start;
            nmf_append(&positions, &at, 4);
            inline_parameter(c, NULL);
        }
        leave(c);
    } else if (!cls && tag == 0x12248768) {
        size_t n = c->text && !c->error ? (c->end - c->pos) / 2 : 0;
        enter(c, "classes", true);
        if (!c->text && !c->error)
            n = c->stack[c->depth].v->as.array.count;
        EACH(i, n)
        {
            enter(c, NULL, false);
            integer(c, "class");
            integer(c, "flags");
            leave(c);
        }
        leave(c);
    } else if (cls == 80 && tag == 80)
        listed = refs(c, "objects", 0);
    else if (cls || (tag != 0x12248766 && tag != 0x12248767))
        bad(c, "unknown parameter state");
    c->end = saved_end;
    if (positions.failed)
        bad(c, "allocation");
    patch(c, length, (uint32_t)(c->pos - start));
    patch(c, file, listed != 0);
    patch(c, children, (uint32_t)(positions.size / 4));
    EACH(i, positions.size / 4) fixed(c, ((uint32_t *)positions.data)[i]);
    free(positions.data);
    patch(c, size, (uint32_t)(c->pos - size - 1));
    leave(c);
}
/* The sub-chunk a parameter stores for `state`, as a state record of a
 * parameter writes it, in the form a parameter keeps it in memory: its
 * class, version and options packed in a word, its size, its data, then
 * where its sub-chunks start in that data. */
bool nmf_indexed_state_chunk(const value *state, nmf_buffer_t *out, const char **why)
{
    nmf_ast_field_t f = {.key = {"state", 5}, .value = (value *)state};
    const value holder = {.kind = NMF_VALUE_RECORD, .as.record = {&f, 1}};
    codec c = {0};
    c.stack[0] = (scope){&holder, 0, false};
    embedded(&c, "state");
    /* In a file: its size, class, version, data size, three counts around
     * the number of sub-chunks, the data, then the sub-chunks' places. */
    enum { HEADER = 8, CHUNKS = 0x04 };
    const uint32_t *w = (const uint32_t *)(const void *)c.binary.data;
    size_t words = c.binary.size / 4;
    if (!c.error && (words < HEADER || w[1] > 0xFF || w[2] != 0x70000 || w[4] || w[5] || w[7] ||
                     words != HEADER + (size_t)w[3] + w[6]))
        bad(&c, "a state chunk of an unknown layout");
    if (!c.error) {
        const uint32_t head[] = {w[1] << 8 | w[2] | (w[6] ? CHUNKS << 24 : 0), w[3]};
        nmf_append(out, head, sizeof(head));
        nmf_append(out, w + HEADER, w[3] * 4u);
        if (w[6]) {
            nmf_append(out, &w[6], 4);
            nmf_append(out, w + HEADER + w[3], w[6] * 4u);
        }
    }
    if (!c.error && out->failed)
        bad(&c, "allocation");
    *why = c.error;
    free(c.binary.data);
    return !c.error;
}
/* An identifier is meaningful only within its owning class. Preserve the
 * author's field order and compute the section links when serializing. */
typedef struct {
    unsigned type, tag;
    const char *key;
} section;
static const section fields[] = {{SCENE, 0x20000, "membership"},
                                 {SCENE, 0x40000, "flags"},
                                 {SCENE, 0x80000, "environment"},
                                 {PLAIN_CAMERA, 0xfc00000, "camera"},
                                 {TEX, 0x100000, "images"},
                                 {PIN, 0x800, "shared"},
                                 {PIN, 0x1000, "direct"},
                                 {PIN, 0x2000, "disabled"},
                                 {POUT, 64, "parameter"},
                                 {LOCAL, 64, "parameter"},
                                 {PARAM, 64, "parameter"},
                                 {POUT, 32, "destinations"},
                                 {LOCAL, 1024, "setting"},
                                 {LOCAL, 512, "self"},
                                 {OP, 1024, "operation"},
                                 {LINK, 32, "connection"},
                                 {PORT, 8, "flags"},
                                 {BEHAVIOR, 16, "layout"},
                                 {BEHAVIOR, 32, "behavior"},
                                 {BEHAVIOR, 0x200000, "activity"},
                                 {GROUP, 0xfffff, "members"},
                                 {TABLE, 0x1000, "columns"},
                                 {TABLE, 0x2000, "rows"},
                                 {TABLE, 0x4000, "sorting"},
                                 {MESH, 0x2000, "mesh_flags"},
                                 {MESH, 0x100000, "materials"},
                                 {MESH, 0x4000, "channels"},
                                 {MESH, 0x10000, "faces"},
                                 {MESH, 0x20000, "vertices"},
                                 {MAT, 0x1000, "surface"},
                                 {MAT, 0x10000, "effect"},
                                 {TEX, 0x10000, "files"},
                                 {TEX, 0x2ff000, "sampling"},
                                 {TEX, 0x80000, "image_format"},
                                 {TEX, 0x200000, "alpha"},
                                 {SOUND, 0x1000, "file"},
                                 {SOUND, 0x800000, "format"},
                                 {SOUND, 0x400000, "playback"},
                                 {HUD, 0x10f000, "rectangle"},
                                 {HUD, 0x200000, "material"},
                                 {MODEL, 17, "attributes"},
                                 {CAMERA, 0xfc00000, "camera"},
                                 {CAMERA, 0x10000000, "target"},
                                 {LIGHT, 0x400000, "lighting"},
                                 {LIGHT, 0x80000000, "target"},
                                 {POINT, 0x10000000, "spline"},
                                 {SPRITE, 0x400000, "sprite"},
                                 {CURVE, 0xffc00000, "curve"},
                                 {KEYED, 16, "timing"},
                                 {KEYED, 64, "length"},
                                 {KEYED, 128, "binding"},
                                 {KEYED, 256, "transition"},
                                 {KEYED, 512, "speed"},
                                 {KEYED, 0x1000, "animations"},
                                 {KEYED, 0x100000, "blend"},
                                 {ANIM, 0x4000000, "tracks"},
                                 {LEVEL, 0x20000000, "settings"},
                                 {LEVEL, 0x80000000, "scenes"},
                                 {LEVEL, 0x2000, "dependencies"},
                                 {LEVEL, 0x4000, "manager_settings"},
                                 {0, 4, "hidden"},
                                 {0, 64, "activation"},
                                 {0, 1024, "activity"},
                                 {0, 2048, "scripts"},
                                 {0, 0x100000, "transform"},
                                 {0, 0x4000, "geometry"},
                                 {0, 0x2000, "animations"}};

static void marker(codec *c, const char *key)
{
    const value *v = arg(c, key);
    if (c->text)
        nmf_printf(c->text, "true");
    else if (!kind(v, NMF_VALUE_BOOL) || !v->as.boolean)
        bad(c, "omit an unset marker");
}
static void data_array(codec *c, const char *key)
{
    size_t n = c->text ? c->end - c->pos : 0;
    if (!c->text && !c->error) {
        const value *v = field(c->stack[c->depth].v, key);
        if (kind(v, NMF_VALUE_ARRAY))
            n = v->as.array.count;
    }
    vector(c, key, n, false);
}

static void animation(codec *c, const char *key)
{
    static const struct {
        uint32_t id;
        const char *key;
        unsigned stride;
    } tracks[] = {{0x637c4301, "position", 4},
                  {0x49ed4002, "rotation", 5},
                  {0x45b52a02, "tcb_rotation", 10},
                  {0x654a3a04, "scale", 4},
                  {0x2f200b08, "scale_axis", 5}};
    enter(c, key, false);
    vector(c, "root_position", 3, true);
    vector(c, "root_extra", 4, true);
    integer(c, "flags");
    ref(c, "entity", 0);
    real(c, "length");
    for (size_t i = 0; !c->error && i < countof(tracks); ++i) {
        if (c->text ? (c->pos >= c->end || c->src[c->pos] != tracks[i].id) : !present(c, tracks[i].key))
            continue;
        fixed(c, tracks[i].id);
        size_t len = reserve(c);
        size_t n = list(c, tracks[i].key);
        EACH(j, n) vector(c, NULL, tracks[i].stride, true);
        leave(c);
        patch(c, len, (uint32_t)(c->pos - len - 1));
    }
    fixed(c, 0);
    leave(c);
}

static void manager_names(codec *c, const char *key)
{
    enter(c, key, true);
    size_t n = c->error || c->text ? 0 : c->stack[c->depth].v->as.array.count;
    for (size_t i = 0; !c->error && (c->text ? c->pos < c->end : i < n); ++i) {
        enter(c, NULL, false);
        string_field(c, "name", false);
        leave(c);
    }
    leave(c);
}

static void level_scene(codec *c, const char *key);
static void initial(codec *c);

static void scene_environment(codec *c)
{
    integer(c, "background");
    integer(c, "ambient");
    integer(c, "fog_mode");
    integer(c, "fog_color");
    real(c, "fog_start");
    real(c, "fog_end");
    real(c, "fog_density");
    ref(c, "texture", TEX);
    ref(c, "camera", 0);
}

/* Stand-alone and embedded scenes both use table indices for members.
 * The embedded scene also has a separate chunk header and trailer. */
static void scene_membership(codec *c, const char *key)
{
    enter(c, key, false);
    ref(c, "level", LEVEL);
    size_t count = reserve(c);
    size_t n = list(c, "members");
    patch(c, count, (uint32_t)n);
    EACH(i, n) ref(c, NULL, 0);
    leave(c);
    c->child_pos = (uint32_t)(c->pos - c->start);
    fixed(c, (uint32_t)(2 * n));
    enter(c, "conditions", true);
    EACH(i, n) {
        enter(c, NULL, true);
        initial(c);
        initial(c);
        leave(c);
    }
    leave(c);
    vector(c, "member_flags", n, false);
    leave(c);
}


static void visit(codec *c, const section *s)
{
    const char *key = s->key;
    unsigned tag = s->tag;
    if (!s->type) {
        switch (tag) {
        case 4:
            marker(c, key);
            break;
        case 64:
            vector(c, key, 2, false);
            break;
        case 1024:
            integer(c, key);
            break;
        case 2048:
            refs(c, key, BEHAVIOR);
            break;
        case 0x2000:
            refs(c, key, 0);
            break;
        case 0x4000:
            enter(c, key, false);
            if (c->saved)
                c->mesh_ref = c->pos - c->saved->origin;
            ref(c, "current", MESH);
            if (c->saved)
                c->mesh_list = c->pos - c->saved->origin;
            refs(c, "meshes", MESH);
            leave(c);
            break;
        case 0x100000:
            enter(c, key, false);
            integer(c, "flags");
            integer(c, "moveable_flags");
            vector(c, "matrix", 12, true);
            if (c->text ? c->pos < c->end : present(c, "parent"))
                ref(c, "parent", 0);
            leave(c);
            break;
        }
        return;
    }
    switch (s->type) {
    case SCENE:
        if (tag == 0x20000)
            scene_membership(c, key);
        else if (tag == 0x40000)
            integer(c, key);
        else {
            enter(c, key, false);
            scene_environment(c);
            leave(c);
        }
        break;
    case PIN:
        if (tag == 8192)
            marker(c, key);
        else {
            enter(c, key, false);
            guid(c, "type");
            ref(c, "source", tag == 2048 ? PIN : 0);
            leave(c);
        }
        break;
    case POUT:
    case PARAM:
    case LOCAL:
        if (tag == 64) {
            enter(c, key, false);
            parameter(c);
            leave(c);
        } else if (tag == 32)
            refs(c, key, 0);
        else
            marker(c, key);
        break;
    case OP:
        enter(c, key, false);
        guid(c, "guid");
        integer(c, "arity");
        ref(c, "left", PIN);
        ref(c, "right", PIN);
        ref(c, "result", POUT);
        leave(c);
        break;
    case LINK:
        enter(c, key, false);
        pair(c, "current_delay", "initial_delay");
        ref(c, "from", PORT);
        ref(c, "to", PORT);
        leave(c);
        break;
    case PORT:
        integer(c, key);
        break;
    case BEHAVIOR:
        if (tag == 16)
            layout(c, key);
        else if (tag == 32) {
            enter(c, key, false);
            behavior(c);
            leave(c);
        } else
            integer(c, key);
        break;
    case GROUP:
        refs(c, key, 0);
        break;
    case TABLE:
        if (tag == 4096)
            columns(c, key);
        else if (tag == 8192)
            rows(c, key);
        else {
            enter(c, key, false);
            integer(c, "order");
            integer(c, "column");
            integer(c, "key_column");
            leave(c);
        }
        break;
    case MESH:
        if (tag == 0x20000) {
            enter(c, key, false);
            vertices(c);
            leave(c);
        } else if (tag == 0x10000)
            faces(c, key);
        else if (tag == 0x4000)
            channels(c, key);
        else if (tag == 0x100000) {
            size_t n = list(c, key);
            EACH(i, n)
            {
                enter(c, NULL, false);
                ref(c, "material", MAT);
                integer(c, "padding");
                leave(c);
            }
            leave(c);
        } else
            integer(c, key);
        break;
    case MAT:
        enter(c, key, false);
        if (tag == 4096) {
            integer(c, "diffuse");
            integer(c, "ambient");
            integer(c, "specular");
            integer(c, "emissive");
            real(c, "power");
            ref(c, "texture", TEX);
            integer(c, "border");
            integer(c, "blend");
            integer(c, "flags");
        } else {
            ref(c, "parameter", PARAM);
            integer(c, "effect_id");
        }
        leave(c);
        break;
    case TEX:
        if (tag == 0x100000) {
            enter(c, key, false);
            size_t count = reserve(c);
            integer(c, "width");
            integer(c, "height");
            integer(c, "bits");
            size_t n = list(c, "slots");
            patch(c, count, (uint32_t)n);
            EACH(i, n) {
                enter(c, NULL, false);
                integer(c, "extension");
                guid(c, "reader");
                string_field(c, "data", true);
                leave(c);
            }
            leave(c);
            leave(c);
        } else if (tag == 0x10000) {
            size_t n = list(c, key);
            EACH(i, n)
            {
                enter(c, NULL, false);
                string_field(c, "path", false);
                leave(c);
            }
            leave(c);
        } else if (tag == 0x80000) {
            enter(c, key, false);
            size_t size = reserve(c);
            integer(c, "size");
            guid(c, "reader");
            integer(c, "extension");
            integer(c, "descriptor_size");
            integer(c, "flags");
            integer(c, "width");
            integer(c, "height");
            integer(c, "stride");
            integer(c, "bits");
            vector(c, "masks", 4, false);
            data_array(c, "options");
            patch(c, size, (uint32_t)((c->pos - size - 1) * 4));
            leave(c);
        } else if (tag == 0x2ff000) {
            const value *samples = c->text ? NULL : field(c->stack[c->depth].v, key);
            size_t n = c->text ? c->end - c->pos : kind(samples, NMF_VALUE_ARRAY) ? samples->as.array.count : 0;
            if (n < 1 || n > 3) bad(c, "texture sampling length");
            else vector(c, key, n, false);
        } else
            integer(c, key);
        break;
    case SOUND:
        if (tag == 0x1000) {
            enter(c, key, false);
            integer(c, "type");
            string_field(c, "path", false);
            leave(c);
        } else if (tag == 0x800000)
            integer(c, key);
        else {
            enter(c, key, false);
            integer(c, "flags");
            real(c, "priority");
            real(c, "gain");
            real(c, "pan");
            real(c, "pitch");
            vector(c, "reserved", 3, false);
            vector(c, "cone", 3, true);
            real(c, "min_distance");
            real(c, "max_distance");
            integer(c, "distance_behavior");
            ref(c, "attached", 0);
            fixed(c, 12);
            vector(c, "position", 3, true);
            fixed(c, 12);
            vector(c, "direction", 3, true);
            integer(c, "extra");
            leave(c);
        }
        break;
    case HUD:
        if (tag == 0x200000)
            ref(c, key, MAT);
        else {
            enter(c, key, false);
            unsigned f = integer(c, "flags");
            vector(c, "bounds", 4, true);
            if (f & 0x10000)
                vector(c, "uv", 4, true);
            if (f & 0x20000)
                number(c, "z_order", false);
            if (f & 0x40000)
                ref(c, "parent", HUD);
            leave(c);
        }
        break;
    case MODEL:
        enter(c, key, false);
        refs(c, "parameters", 0);
        c->manager_pos = c->pos - c->start;
        {
            size_t n = reserve(c);
            guid(c, "manager");
            size_t len = c->text && !c->error ? c->src[n] : 0;
            if (!c->text && !c->error) {
                const value *a = field(c->stack[c->depth].v, "indices");
                if (kind(a, NMF_VALUE_ARRAY))
                    len = a->as.array.count;
            }
            vector(c, "indices", len, false);
            patch(c, n, (uint32_t)len);
        }
        leave(c);
        break;
    case PLAIN_CAMERA:
    case CAMERA:
        if (tag == 0x10000000)
            ref(c, key, 0);
        else {
            enter(c, key, false);
            integer(c, "projection");
            real(c, "fov");
            real(c, "zoom");
            pair(c, "aspect_height", "aspect_width");
            real(c, "near_plane");
            real(c, "far_plane");
            leave(c);
        }
        break;
    case POINT:
        enter(c, key, false);
        ref(c, "curve", CURVE);
        integer(c, "flags");
        vector(c, "tcb", 3, true);
        vector(c, "tangents", 6, true);
        integer(c, "bias_flags");
        leave(c);
        break;
    case CURVE:
        enter(c, key, false);
        refs(c, "points", POINT);
        integer(c, "flags");
        integer(c, "steps");
        integer(c, "mode");
        leave(c);
        break;
    case SPRITE:
        enter(c, key, false);
        integer(c, "flags");
        vector(c, "shape", 8, true);
        ref(c, "material", MAT);
        leave(c);
        break;
    case LIGHT:
        if (tag == 0x80000000)
            ref(c, key, 0);
        else {
            enter(c, key, false);
            integer(c, "type");
            integer(c, "color");
            vector(c, "attenuation", 3, true);
            real(c, "range");
            leave(c);
        }
        break;
    case KEYED:
        if (tag == 4096)
            refs(c, key, ANIM);
        else if (tag == 16 || tag == 0x100000) {
            enter(c, key, false);
            integer(c, "flags");
            real(c, "value");
            leave(c);
        } else if (tag == 128) {
            enter(c, key, false);
            integer(c, "flags");
            ref(c, "entity", 0);
            leave(c);
        } else if (tag == 256)
            ref(c, key, 0);
        else
            real(c, key);
        break;
    case LEVEL:
        if (tag == 0x80000000) {
            enter(c, key, false);
            ref(c, "current", 0);
            ref(c, "level_scene", 0);
            level_scene(c, "initial");
            leave(c);
        } else if (tag == 0x2000)
            marker(c, key);
        else if (tag == 0x4000)
            manager_names(c, key);
        else {
            enter(c, key, false);
            refs(c, "places", 0);
            refs(c, "scenes", 0);
            refs(c, "objects", 0);
            leave(c);
        }
        break;
    case ANIM:
        animation(c, key);
        break;
    }
}

static const section *find_section(unsigned type, uint32_t tag, const char *key)
{
    for (size_t i = 0; i < countof(fields); ++i) {
        const section *s = fields + i;
        if (s->type != type) {
            if (s->type || type < LEVEL || type == LOCAL || type == PARAM)
                continue;
            if ((s->tag == 0x4000 || s->tag == 0x100000 || s->tag == 0x2000) &&
                (type < ENTITY || type > CURVE))
                continue;
        }
        if (key ? !strcmp(s->key, key) : s->tag == tag)
            return s;
    }
    return NULL;
}

static void scene_attributes(codec *c, const char *key)
{
    enter(c, key, false);
    c->attribute_refs = c->pos - c->saved->origin;
    size_t n = list(c, "parameters");
    EACH(i, n) ref(c, NULL, 0);
    c->attribute_values = c->pos - c->saved->origin;
    leave(c);
    fixed(c, (uint32_t)n);
    enter(c, "initial", true);
    EACH(i, n) inline_parameter(c, NULL);
    leave(c);
    c->attribute_manager = c->pos - c->saved->origin;
    fixed(c, (uint32_t)n);
    guid(c, "manager");
    vector(c, "indices", n, false);
    leave(c);
}

static bool indexed_symbol(const void *, uint32_t, nmf_buffer_t *);
static uint32_t indexed_id(const void *, nmf_text_t);

/* Scene reset data stores a memory image of selected class fields. IDs
 * here use the persistent namespace, including in nested parameter cells. */
static void initial(codec *c)
{
    size_t size = reserve(c);
    const value *v = arg(c, NULL);
    if (c->error)
        return;
    if (c->text ? !c->src[size] : kind(v, NMF_VALUE_NONE)) {
        if (c->text)
            nmf_printf(c->text, "none");
        return;
    }
    if (c->text && c->pos < c->end && nmf_plugin_class(c->src[c->pos])) {
        size_t n = c->src[size];
        if (n > c->end - c->pos ||
            !nmf_plugin_child_read(c->src+size, (n+1)*4, c->text, indexed_symbol, c))
            bad(c, "invalid plugin initial state");
        else c->pos += n;
        return;
    }
    if (!c->text && kind(v,NMF_VALUE_RECORD) && field(v,"sections")) {
        /* The child writer owns the size word already reserved above. */
        c->binary.size -= 4;
        if (!nmf_plugin_child_write(v, &c->binary, indexed_id, c))
            bad(c, "invalid plugin initial state");
        c->pos = c->binary.size / 4;
        return;
    }
    if (c->text)
        nmf_printf(c->text, "{");
    else if (!kind(v, NMF_VALUE_RECORD)) {
        bad(c, "initial fields");
        return;
    }
    c->stack[++c->depth] = (scope){v, 0, false};
    uint32_t cls = integer(c, "class");
    fixed(c, 0x7000a);
    size_t length = reserve(c);
    fixed(c, 0);
    size_t ids = reserve(c), children = reserve(c), managers = reserve(c);
    size_t origin = c->pos, prev = 0;
    size_t outer_end = c->end;
    if (c->text && !c->error) {
        size_t end = origin + c->src[length];
        if (end > outer_end)
            bad(c, "invalid initial size");
        else
            c->end = end;
    }
    c->mesh_ref = c->mesh_list = 0;
    bool attrs = false;
    relocations refs = {.origin = origin};
    nmf_buffer_t cells = {0};
    c->saved = &refs;
    c->cell_positions = &cells;
    if (c->text && !c->error) {
        refs.count = c->src[ids];
        refs.next = origin + c->src[length];
        if (refs.next + refs.count > outer_end)
            bad(c, "scene state");
    }
    for (size_t i = 1; !c->error; i++) {
        const section *s;
        uint32_t next = 0;
        if (c->text) {
            uint32_t tag = get(c);
            next = get(c);
            s = find_section(cls == ENTITY && tag == 17 ? MODEL : cls, tag, NULL);
        } else {
            if (i == v->as.record.count)
                break;
            const char *key = v->as.record.fields[i].key.data;
            s = find_section(cls == ENTITY && !strcmp(key, "attributes") ? MODEL : cls, 0, key);
            if (s) {
                if (prev)
                    patch(c, prev, (uint32_t)(c->pos - origin));
                put(c, s->tag);
                prev = reserve(c);
            }
        }
        if (!s || (cls != TABLE && cls != ENTITY && cls != HUD && cls != MAT && cls != SOUND)) {
            bad(c, "unsupported initial state");
            break;
        }
        if (s->tag == 17) {
            attrs = true;
            scene_attributes(c, s->key);
        } else
            visit(c, s);
        if (c->text && !next)
            break;
    }
    c->end = outer_end;
    c->saved = NULL;
    c->cell_positions = NULL;
    patch(c, length, (uint32_t)(c->pos - origin));
    if (attrs) {
        patch(c, ids, c->mesh_list ? 5 : 2);
        patch(c, children, 2);
        patch(c, managers, 2);
        fixed(c, UINT32_MAX);
        fixed(c, c->attribute_refs);
        if (c->mesh_list) {
            fixed(c, c->mesh_ref);
            fixed(c, UINT32_MAX);
            fixed(c, c->mesh_list);
        }
        fixed(c, UINT32_MAX);
        fixed(c, c->attribute_values);
        fixed(c, UINT32_MAX);
        fixed(c, c->attribute_manager);
    } else {
        patch(c, ids, refs.positions.size / 4);
        patch(c, children, cells.size / 4);
        patch(c, managers, 0);
        EACH(i, refs.positions.size / 4) fixed(c, ((uint32_t *)refs.positions.data)[i]);
        EACH(i, cells.size / 4) fixed(c, ((uint32_t *)cells.data)[i]);
    }
    if (cells.failed)
        bad(c, "cell offset allocation");
    free(cells.data);
    free(refs.positions.data);
    patch(c, size, (uint32_t)(c->pos - size - 1));
    leave(c);
}
static void level_scene(codec *c, const char *key)
{
    size_t size = reserve(c);
    if (c->error)
        return;
    /* A level may have no embedded initial scene. The zero length
     * has no child entry in the enclosing chunk's relocation table. */
    if (c->text ? !c->src[size] : kind(field(c->stack[c->depth].v, key), NMF_VALUE_NONE)) {
        arg(c, key);
        if (c->text)
            nmf_printf(c->text, "none");
        return;
    }
    enter(c, key, false);
    c->child_pos = size - c->start;
    fixed(c, 10);
    fixed(c, 0x7000a);
    size_t len = reserve(c);
    fixed(c, 1);
    fixed(c, 0);
    fixed(c, 2);
    fixed(c, 0);
    size_t start = c->pos;
    if (c->text ? !c->error && c->pos < c->end && c->src[c->pos] == 64 : present(c, "activation")) {
        fixed(c, 64);
        fixed(c, 4);
        vector(c, "activation", 2, false);
    }
    fixed(c, 0x20000);
    size_t section = reserve(c);
    /* The embedded scene is written with a file context. Its owner and
     * member list use table indices (zero is the first object). Only the
     * nested initial-state payloads use persistent IDs. */
    ref(c, "level", LEVEL);
    size_t count = reserve(c);
    size_t n = list(c, "members");
    patch(c, count, (uint32_t)n);
    EACH(i, n) ref(c, NULL, 0);
    leave(c);
    size_t states = c->pos - start;
    fixed(c, (uint32_t)(2 * n));
    enter(c, "conditions", true);
    EACH(i, n)
    {
        enter(c, NULL, true);
        initial(c);
        initial(c);
        leave(c);
    }
    leave(c);
    vector(c, "member_flags", n, false);
    patch(c, section, (uint32_t)(c->pos - start));
    fixed(c, 0x40000);
    fixed(c, (uint32_t)(c->pos - start + 2));
    integer(c, "flags");
    fixed(c, 0x80000);
    fixed(c, 0);
    scene_environment(c);
    patch(c, len, (uint32_t)(c->pos - start));
    fixed(c, UINT32_MAX);
    fixed(c, (uint32_t)states);
    patch(c, size, (uint32_t)(c->pos - size - 1));
    leave(c);
}

/* A mesh's geometry as bytes: the word "NMFG", the layout version 1, the
 * section count, then each section's tag, word count and words. Only the
 * faces section directly followed by the vertices section is written so. */
enum { GEOMETRY_MAGIC = 0x47464d4e, FACES = 0x10000, VERTICES = 0x20000 };

/* The faces' vertex and material indices must lie within the mesh. */
static void geometry_bounds(codec *c, const uint32_t *faces, size_t n, size_t vertices, size_t materials)
{
    size_t count = n ? faces[0] : 0;
    if (!n || count > (n - 1) / 2) {
        bad(c, "geometry: faces");
        return;
    }
    for (size_t i = 0; i < count && !c->error; ++i) {
        uint32_t a = faces[1 + 2 * i], b = faces[2 + 2 * i];
        if ((a & 65535) >= vertices || (a >> 16) >= vertices || (b & 65535) >= vertices)
            bad(c, "geometry: vertex index");
        else if ((b >> 16) >= materials)
            bad(c, "geometry: material index");
    }
}

/* Decode a section's words as text, which checks their layout. */
static size_t geometry_check(codec *c, const uint32_t *words, size_t n, unsigned tag)
{
    nmf_buffer_t scratch = {0};
    codec t = {.text = &scratch, .src = words, .end = n, .cls = MESH};
    visit(&t, find_section(MESH, tag, NULL));
    if (!t.error && t.pos != n)
        bad(&t, "unexpected field length");
    if (t.error)
        bad(c, tag == FACES ? "geometry: faces" : "geometry: vertices");
    free(scratch.data);
    return t.vertices;
}

/* Reading: faces at `at` followed by vertices become `geometry`. False
 * leaves the sections to be written field by field. */
static bool geometry_text(codec *c, size_t at, size_t limit, bool *last)
{
    size_t faces_end = c->end;
    if (faces_end + 2 > limit || c->src[faces_end] != VERTICES)
        return false;
    size_t link = c->src[faces_end + 1];
    size_t end = link ? link + 2 : 2 + (size_t)c->src[1];
    if (end < faces_end + 2 || end > limit)
        return false;
    const uint32_t *faces = c->src + at + 2, *vertices = c->src + faces_end + 2;
    size_t nf = faces_end - (at + 2), nv = end - (faces_end + 2);
    size_t count = geometry_check(c, vertices, nv, VERTICES);
    geometry_check(c, faces, nf, FACES);
    if (c->error)
        return true;
    uint32_t head[] = {GEOMETRY_MAGIC, 1, 2, FACES, (uint32_t)nf};
    uint32_t middle[] = {VERTICES, (uint32_t)nv};
    nmf_buffer_t bin = {0};
    nmf_append(&bin, head, sizeof(head));
    nmf_append(&bin, faces, nf * 4);
    nmf_append(&bin, middle, sizeof(middle));
    nmf_append(&bin, vertices, nv * 4);
    nmf_printf(c->text, "    geometry: ");
    print_hex(c->text, bin.data, bin.size);
    nmf_printf(c->text, ";\n");
    if (bin.failed)
        bad(c, "allocation");
    free(bin.data);
    c->vertices = count;
    c->pos = end;
    *last = !link;
    return true;
}

/* Writing: each section of a `geometry` field, linked like any other. */
static void geometry_lower(codec *c, const value *body, size_t *previous)
{
    const value *v = field(body, "geometry"), *materials = field(body, "materials");
    if (!kind(v, NMF_VALUE_BYTES)) {
        bad(c, "geometry: expected bytes");
        return;
    }
    nmf_buffer_t bin = {0};
    unhex(&bin, v->as.text);
    const uint32_t *w = (const uint32_t *)bin.data;
    size_t n = bin.size / 4, at = 3, vertices = 0;
    const uint32_t *faces = NULL;
    size_t face_words = 0;
    if (bin.failed || bin.size % 4 || n < 3 || w[0] != GEOMETRY_MAGIC || w[1] != 1 || w[2] != 2)
        bad(c, "geometry: expected NMFG version 1 with two sections");
    for (unsigned i = 0; i < 2 && !c->error; ++i) {
        unsigned tag = i ? VERTICES : FACES;
        if (n - at < 2 || w[at] != tag || w[at + 1] > n - at - 2) {
            bad(c, "geometry: sections");
            break;
        }
        size_t words = w[at + 1];
        const uint32_t *data = w + at + 2;
        if (i)
            vertices = geometry_check(c, data, words, tag);
        else {
            faces = data;
            face_words = words;
        }
        if (*previous)
            patch(c, *previous, (uint32_t)(c->pos - 2));
        put(c, tag);
        *previous = reserve(c);
        for (size_t k = 0; k < words && !c->error; ++k)
            put(c, data[k]);
        at += 2 + words;
    }
    if (!c->error && at != n)
        bad(c, "geometry: trailing data");
    if (!c->error) {
        geometry_check(c, faces, face_words, FACES);
        geometry_bounds(c, faces, face_words, vertices, kind(materials, NMF_VALUE_ARRAY) ? materials->as.array.count : 0);
    }
    c->vertices = vertices;
    free(bin.data);
}

static void object(codec *c, const value *body)
{
    size_t limit = c->end;
    c->start = 2;
    c->pos = c->manager_pos = c->child_pos = c->vertices = c->column_count = 0;
    c->stack[0] = (scope){body, 0, false};
    size_t header = reserve(c), length = reserve(c), previous = 0;
    unsigned storage = c->cls == MODEL ? ENTITY : c->cls, version = 10;
    if (c->cls == MESH && !c->error) {
        if (c->text) {
            version = c->src[0] & 255;
            storage = (c->src[0] >> 8) & 255;
            if (version != 10) nmf_printf(c->text, "    data_version: %u;\n", version);
            if (storage != MESH) nmf_printf(c->text, "    storage_class: %u;\n", storage);
        } else {
            if (field(body, "data_version")) version = uint_value(c, field(body, "data_version"));
            if (field(body, "storage_class")) storage = uint_value(c, field(body, "storage_class"));
        }
        if ((version != 9 && version != 10) || (storage != MESH && storage != 0))
            bad(c, "unsupported mesh storage");
    }
    for (size_t i = 0; !c->error && c->cls != BASE; ++i) {
        const section *s;
        size_t at = c->pos;
        if (c->text) {
            unsigned tag = get(c);
            size_t next = get(c);
            if (c->error || (next && (next + 2 < c->pos || next + 2 > limit))) {
                bad(c, "invalid section link");
                break;
            }
            c->end = next ? next + 2 : 2 + (size_t)c->src[1];
            if (c->end < c->pos || c->end > limit) {
                bad(c, "invalid field size");
                break;
            }
            s = find_section(c->cls, tag, NULL);
        } else {
            if (i == body->as.record.count)
                break;
            const char *key = body->as.record.fields[i].key.data;
            if (!strcmp(key, "id") || !strcmp(key, "name"))
                continue;
            if (c->cls == MESH && (!strcmp(key, "data_version") || !strcmp(key, "storage_class"))) continue;
            if (c->cls == MESH && !strcmp(key, "geometry")) {
                geometry_lower(c, body, &previous);
                continue;
            }
            s = find_section(c->cls, 0, key);
            if (s) {
                if (previous)
                    patch(c, previous, (uint32_t)(at - 2));
                put(c, s->tag);
                previous = reserve(c);
            }
        }
        if (!s) {
            bad(c, "unsupported class field");
            break;
        }
        bool last = false;
        if (c->text && c->geometry && c->cls == MESH && s->tag == FACES && geometry_text(c, at, limit, &last)) {
            if (c->error)
                break;
            c->end = limit;
            if (last)
                break;
            continue;
        }
        if (c->text) {
            nmf_printf(c->text, "    ");
            c->stack[0].used = 0;
        }
        visit(c, s);
        if (c->text) {
            nmf_printf(c->text, ";\n");
            if (c->pos != c->end)
                bad(c, "unexpected field length");
        }
        if (c->error) {
            char reason[180];
            snprintf(reason, sizeof(reason), "%s: %s", s->key, c->error);
            snprintf(c->detail, sizeof(c->detail), "%s", reason);
            c->error = c->detail;
            break;
        }
        if (c->text) {
            c->end = limit;
            if (!c->src[at + 1])
                break;
        }
    }
    if (c->error)
        return;
    if (c->cls == BASE ? (!c->text && body->as.record.count != 2) : c->pos <= 2) {
        bad(c, "invalid or empty object");
        return;
    }
    patch(c, length, (uint32_t)(c->pos - 2));
    uint32_t h = 0x08070000 | (storage << 8) | version;
    if (c->child_pos) {
        h |= 0x04000000;
        fixed(c, c->cls == SCENE ? 2 : 1);
        if (c->cls == SCENE) fixed(c, UINT32_MAX);
        fixed(c, c->child_pos);
    }
    if (c->manager_pos) {
        h |= 0x02000000;
        if (c->cls == MODEL) {
            fixed(c, 2);
            fixed(c, UINT32_MAX);
        } else
            fixed(c, 1);
        fixed(c, c->manager_pos);
    }
    patch(c, header, h);
    if (c->text && c->pos != limit)
        bad(c, "unexpected trailing data");
}

static bool setup(codec *c, size_t count)
{
    c->count = count;
    c->symbols = calloc(count, sizeof(symbol));
    c->ids = calloc(count, sizeof(uint32_t));
    c->flags = calloc(count, sizeof(uint32_t));
    c->classes = calloc(count, sizeof(unsigned));
    return count && c->ids && c->flags && c->classes && c->symbols;
}
static void cleanup(codec *c)
{
    free(c->columns);
    free(c->symbols);
    free(c->ids);
    free(c->flags);
    free(c->classes);
    free(c->binary.data);
}
static void decode(codec *c, const value *v)
{
    c->binary.size = 0;
    unhex(&c->binary, v->as.text);
    c->src = (const uint32_t *)c->binary.data;
    c->end = c->binary.size / 4;
    if (c->binary.failed || c->binary.size % 4 || c->end < 2)
        bad(c, "invalid object data");
}

static void attributes(codec *c, const char *key, size_t count, bool categories)
{
    enter(c, key, true);
    EACH(i, count)
    {
        bool active;
        if (c->text)
            active = get(c) != 0;
        else {
            const value *xs = c->stack[c->depth].v;
            active = !kind(item(xs, i), NMF_VALUE_NONE);
            put(c, active);
        }
        if (!active) {
            arg(c, NULL);
            if (c->text)
                nmf_printf(c->text, "none");
        } else {
            enter(c, NULL, false);
            string_field(c, "name", false);
            if (!categories) {
                guid(c, "parameter_type");
                number(c, "category", false);
                integer(c, "compatible_class");
            }
            integer(c, "flags");
            leave(c);
        }
    }
    leave(c);
}
static size_t array_length(codec *c, const char *key)
{
    const value *a = field(c->stack[c->depth].v, key);
    if (!kind(a, NMF_VALUE_ARRAY)) {
        bad(c, "expected list");
        return 0;
    }
    return a->as.array.count;
}
static void manager(codec *c, const value *v)
{
    nmf_guid_t g = {0};
    if (!field(v, "guid") || !nmf_ast_guid(field(v, "guid"), &g)) {
        bad(c, "manager guid");
        return;
    }
    c->stack[0] = (scope){v, 1, false};
    if (c->text) {
        decode(c, field(v, "chunk"));
        nmf_printf(c->text, "        {guid: guid\"%08x-%08x\"", g.d1, g.d2);
    }
    c->pos = 0;
    unsigned cls = g.d1 == 0x3d242466 ? 82 : g.d1 == 0x466a0fac ? 83 : g.d1 == 0x89ce7b32 ? 1 : 0;
    fixed(c, 0x08070000 | (cls << 8));
    size_t size = reserve(c);
    fixed(c, cls == 1 ? 128 : cls ? cls : g.d1);
    fixed(c, 0);
    if (cls == 82) {
        size_t cats = c->text ? get(c) : array_length(c, "categories");
        size_t attrs = c->text ? get(c) : array_length(c, "attributes");
        if (!c->text) {
            put(c, (uint32_t)cats);
            put(c, (uint32_t)attrs);
        }
        attributes(c, "categories", cats, true);
        attributes(c, "attributes", attrs, false);
    } else if (cls == 83) {
        size_t n = list(c, "messages");
        EACH(i, n)
        {
            enter(c, NULL, false);
            string_field(c, "name", false);
            leave(c);
        }
        leave(c);
    } else if (cls == 1) {
        real(c, "frame_rate");
        real(c, "behavior_rate");
        real(c, "max_delta_rate");
        real(c, "time_scale");
        integer(c, "limits");
        real(c, "min_delta");
    } else if (g.d1 == 0x58d621ae)
        integer(c, "value");
    else
        bad(c, "unsupported manager");
    patch(c, size, (uint32_t)(c->pos - 2));
    if (c->text) {
        nmf_printf(c->text, "},\n");
        if (c->pos != c->end)
            bad(c, "remaining manager fields");
    } else if (c->stack[0].used != v->as.record.count)
        bad(c, "unknown manager field");
}

static void document(codec *c, const value *doc)
{
    static const char *keys[] = {"format", "engine", "mode", "max_id", "product", "build"};
    nmf_buffer_t *out = c->text;
    nmf_printf(out, "document {\n");
    EACH(i, countof(keys)) nmf_printf(out, "    %s: %u;\n", keys[i], uint_value(c, field(doc, keys[i])));
    const value *compression = field(doc, "compression");
    nmf_printf(out, "    compression: [");
    EACH(i, 4) nmf_printf(out, "%s%u", i ? ", " : "", uint_value(c, item(compression, i)));
    const value *managers = field(doc, "managers"), *plugins = field(doc, "plugins");
    nmf_printf(out, "];\n    managers: [\n");
    EACH(i, managers->as.array.count) manager(c, item(managers, i));
    nmf_printf(out, "    ];\n    plugins: [\n");
    EACH(i, plugins->as.array.count)
    {
        const value *group = item(plugins, i), *guids = field(group, "guids");
        nmf_printf(out, "        {category: %u, guids: [", uint_value(c, field(group, "category")));
        EACH(j, guids->as.array.count)
        nmf_printf(out, "%sguid\"%s\"", j ? ", " : "", item(guids, j)->as.text.data);
        nmf_printf(out, "]},\n");
    }
    const value *files = field(doc, "files");
    nmf_printf(out, "    ];\n    files: [");
    EACH(i, files->as.array.count)
    {
        const value *file = item(files, i);
        c->binary.size = 0;
        unhex(&c->binary, field(file, "name")->as.text);
        nmf_text_t name = {c->binary.data ? c->binary.data : "", c->binary.size};
        nmf_printf(out, "\n        {name: ");
        if (nmf_literal_valid_utf8(name))
            nmf_literal_write_string(out, name);
        else
            print_hex(out, name.data, name.size);
        nmf_printf(out, ", data: bytes\"%s\"},", field(file, "data")->as.text.data);
    }
    nmf_printf(out, "%s];\n}\n", files->as.array.count ? "\n    " : "");
}

static bool indexed_symbol(const void *context, uint32_t id, nmf_buffer_t *text)
{
    const codec *c = context;
    for (size_t i = 0; i < c->count; ++i)
        if (c->ids[i] == id) {
            nmf_printf(text, "&");
            name(text, c->classes[i], (uint32_t)i);
            return true;
        }
    return false;
}

static uint32_t indexed_id(const void *context, nmf_text_t target)
{
    const codec *c = context;
    symbol key = {target, 0};
    const symbol *s = bsearch(&key, c->symbols, c->count, sizeof(symbol), cmp);
    return s ? c->ids[s->index] : 0;
}

bool nmf_indexed_project(const value *doc, nmf_buffer_t *text, bool geometry, char *why, size_t capacity)
{
    const value *rs = field(doc, "records");
    codec state = {.text = text, .geometry = geometry}, *c = &state;
    size_t index = 0;
    if (!setup(c, rs->as.array.count))
        bad(c, "allocation");
    EACH(i, c->count)
    {
        const value *r = item(rs, i);
        unsigned type = uint_value(c, field(r, "class"));
        index = i;
        if (nmf_plugin_class(type) && type <= UINT8_MAX) {
            bool first = true;
            for (size_t k = 0; k < i; ++k)
                if (c->classes[k] == type) { first = false; break; }
            if (first)
                nmf_printf(text, "@[class: %u] extern class Plugin_%u: Object { sections: Sections; }\n", type, type);
        } else if (type >= countof(types) || !types[type]) {
            bad(c, "unknown class");
            break;
        }
        c->classes[i] = type;
        c->ids[i] = uint_value(c, field(r, "id"));
        if (type == BEHAVIOR) {
            decode(c, field(r, "chunk"));
            for (size_t k = 2; k + 2 < c->end;) {
                if (c->src[k] == 32)
                    c->flags[i] = c->src[k + 2];
                size_t next = 2 + (size_t)c->src[k + 1];
                if (next <= k)
                    break;
                k = next;
            }
        }
    }
    EACH(i, c->count)
    {
        index = i;
        const value *r = item(rs, i);
        c->cls = c->classes[i];
        nmf_printf(text, "object ");
        name(text, c->cls, i);
        if (nmf_plugin_class(c->cls)) nmf_printf(text, ": Plugin_%u", c->cls);
        else nmf_printf(text, ": %s", types[c->cls]);
        nmf_printf(text, " {\n    id: %u;\n    name: ", c->ids[i]);
        c->binary.size = 0;
        unhex(&c->binary, field(r, "name")->as.text);
        nmf_text_t str = {c->binary.data ? c->binary.data : "", c->binary.size};
        if (nmf_literal_valid_utf8(str))
            nmf_literal_write_string(text, str);
        else
            print_hex(text, str.data, str.size);
        nmf_printf(text, ";\n");
        decode(c, field(r, "chunk"));
        if (nmf_plugin_class(c->cls)) {
            nmf_printf(text, "    ");
            if (!nmf_plugin_project(c->cls, c->binary.data, c->binary.size, text, indexed_symbol, c))
                bad(c, "unsupported plugin layout");
            nmf_printf(text, ";\n");
        } else object(c, NULL);
        nmf_printf(text, "}\n\n");
    }
    if (!c->error)
        document(c, doc);
    if (c->error)
        snprintf(why, capacity, "object %zu (class %u): %s", index + 1, c->cls, c->error);
    cleanup(c);
    return !c->error && !text->failed;
}

static bool assign(value *rec, nmf_arena_t *arena, size_t index, const char *key, value v)
{
    nmf_ast_field_t *f = rec->as.record.fields + index;
    f->key = (nmf_text_t){key, strlen(key)};
    f->value = nmf_arena_alloc(arena, sizeof(value));
    if (!f->value)
        return false;
    *f->value = v;
    return true;
}
static value literal(uint32_t x)
{
    return (value){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = x};
}
static value encoded(nmf_arena_t *a, const void *bytes, size_t n)
{
    return (value){.kind = NMF_VALUE_BYTES, .as.text = nmf_literal_encode_bytes(a, bytes, n)};
}

static void lower_files(codec *c, nmf_arena_t *mem, value *v)
{
    const value *files = field(v, "files");
    if (!kind(files, NMF_VALUE_ARRAY) || !files->as.array.count)
        return; /* nmf_records_valid checks the required metadata fields. */
    size_t n = files->as.array.count;
    value **output = nmf_arena_alloc(mem, n * sizeof(*output));
    if (!output)
        return;
    EACH(i, n)
    {
        const value *file = item(files, i), *name = field(file, "name"), *data = field(file, "data");
        if (!kind(file, NMF_VALUE_RECORD) || file->as.record.count != 2 ||
            (!kind(name, NMF_VALUE_STRING) && !kind(name, NMF_VALUE_BYTES)) || !kind(data, NMF_VALUE_BYTES)) {
            bad(c, "invalid attachment");
            return;
        }
        value *a = output[i] = nmf_arena_alloc(mem, sizeof(value));
        if (!a) return;
        a->kind = NMF_VALUE_RECORD;
        a->as.record.count = 2;
        a->as.record.fields = nmf_arena_alloc(mem, 2 * sizeof(nmf_ast_field_t));
        value stored = kind(name, NMF_VALUE_BYTES) ? *name : encoded(mem, name->as.text.data, name->as.text.size);
        if (!a->as.record.fields || !assign(a, mem, 0, "name", stored) || !assign(a, mem, 1, "data", *data))
            return;
    }
    for (size_t i = 0; i < v->as.record.count; ++i)
        if (v->as.record.fields[i].value == files) {
            assign(v, mem, i, "files", (value){.kind = NMF_VALUE_ARRAY, .as.array = {output, n}});
            break;
        }
}

static void lower_managers(codec *c, nmf_arena_t *mem, value *v)
{
    const value *ms = field(v, "managers");
    if (!kind(ms, NMF_VALUE_ARRAY)) {
        bad(c, "managers");
        return;
    }
    size_t n = ms->as.array.count;
    value **output = nmf_arena_alloc(mem, n * sizeof(value *));
    if (!output)
        return;
    EACH(i, n)
    {
        const value *m = item(ms, i);
        c->binary.size = 0;
        manager(c, m);
        if (c->error)
            break;
        value *a = output[i] = nmf_arena_alloc(mem, sizeof(value));
        if (!a)
            return;
        a->kind = NMF_VALUE_RECORD;
        a->as.record.count = 2;
        a->as.record.fields = nmf_arena_alloc(mem, 2 * sizeof(nmf_ast_field_t));
        if (!a->as.record.fields || !assign(a, mem, 0, "guid", *field(m, "guid")) ||
            !assign(a, mem, 1, "chunk", encoded(mem, c->binary.data, c->binary.size)))
            return;
    }
    for (size_t i = 0; i < v->as.record.count; ++i)
        if (v->as.record.fields[i].value == ms) {
            assign(v, mem, i, "managers", (value){.kind = NMF_VALUE_ARRAY, .as.array = {output, n}});
            break;
        }
}

static const root *resolve_symbol(codec *c, const value *v, const root **objects)
{
    if (!kind(v, NMF_VALUE_REF) || v->port)
        return NULL;
    symbol target = {v->as.text, 0};
    const symbol *s = bsearch(&target, c->symbols, c->count, sizeof(symbol), cmp);
    return s ? objects[s->index] : NULL;
}

/* Check non-local properties after field shapes and reference classes
 * have been validated by the schema visitor. */
static void validate(codec *c, const root *r, const root **objects)
{
    const value *v = r->as.object.fields;
    if (c->cls == MESH) {
        const value *fs = field(v, "faces"), *ms = field(v, "materials");
        if (!fs)
            return;
        EACH(i, fs->as.array.count)
        {
            const value *face = item(fs, i);
            EACH(j, 4)
            {
                size_t bound = j < 3 ? c->vertices : (ms ? ms->as.array.count : 0);
                if (uint_value(c, item(face, j)) >= bound)
                    bad(c, j < 3 ? "vertex index" : "material index");
            }
        }
    } else if (c->cls == GROUP || c->cls == SCENE) {
        bool scene = c->cls == SCENE;
        const value *membership = scene ? field(v,"membership") : v;
        const value *members = membership ? field(membership, "members") : NULL;
        if (scene) {
            const value *env = field(v,"environment");
            const root *camera = env ? resolve_symbol(c,field(env,"camera"),objects) : NULL;
            if (camera && camera->as.object.class_id != PLAIN_CAMERA && camera->as.object.class_id != CAMERA)
                bad(c,"invalid scene camera");
        }
        if (!members)
            return;
        bool *seen = calloc(c->count, sizeof(bool));
        if (!seen)
            bad(c, "allocation");
        EACH(i, members->as.array.count)
        {
            const value *member = item(members, i);
            if (!kind(member, NMF_VALUE_REF) || member->port) {
                bad(c, scene ? "invalid scene member" : "invalid group member");
                break;
            }
            symbol target = {member->as.text, 0};
            const symbol *s = bsearch(&target, c->symbols, c->count, sizeof(symbol), cmp);
            if (!s || seen[s->index] || objects[s->index] == r || (c->classes[s->index] < ANIM && !(scene && c->classes[s->index] == BEHAVIOR)) ||
                c->classes[s->index] == LOCAL || c->classes[s->index] == PARAM)
                bad(c, scene ? "invalid or duplicate scene member" : "invalid or duplicate group member");
            else
                seen[s->index] = true;
        }
        free(seen);
    } else if (c->cls == TABLE) {
        const value *cols = field(v, "columns"), *rs = field(v, "rows");
        if (!cols || !rs)
            return;
        EACH(j, cols->as.array.count)
        {
            const value *required = field(item(cols, j), "guid");
            if (!required)
                continue;
            EACH(i, rs->as.array.count)
            {
                const value *cell = item(item(rs, i), j);
                if (kind(cell, NMF_VALUE_NONE))
                    continue;
                const root *p = resolve_symbol(c, cell, objects);
                const value *actual = p ? field(field(p->as.object.fields, "parameter"), "type") : NULL;
                if (!kind(actual, NMF_VALUE_GUID) || !nmf_text_equal(required->as.text, actual->as.text))
                    bad(c, "column parameter type");
            }
        }
    } else if (c->cls == LINK) {
        const value *link = field(v, "connection");
        const value *from = field(link, "from"), *to = field(link, "to");
        if (!kind(from, NMF_VALUE_REF) || from->port || !kind(to, NMF_VALUE_REF) || to->port)
            bad(c, "link requires both endpoints");
    } else if (c->cls == POUT) {
        const value *destinations = field(v, "destinations");
        if (kind(destinations, NMF_VALUE_ARRAY)) {
            EACH(i, destinations->as.array.count)
            {
                const root *p = resolve_symbol(c, item(destinations, i), objects);
                if (p && p->as.object.class_id != LOCAL && p->as.object.class_id != POUT &&
                    p->as.object.class_id != PARAM)
                    bad(c, "output destination must be a parameter");
            }
        }
    } else if (c->cls == PIN) {
        const value *src = field(v, "direct");
        if (src && field(v, "shared"))
            bad(c, "conflicting parameter sources");
        const root *p = resolve_symbol(c, field(src, "source"), objects);
        if (p && p->as.object.class_id != LOCAL && p->as.object.class_id != POUT &&
            p->as.object.class_id != PARAM)
            bad(c, "direct source must be a parameter");
    }
}

/* Groups may share children, but a Behavior has exactly one containment
 * path when hosted. Transform parents, unlike targets, must also be acyclic.
 * Visit the three relations independently of pulse and data connections. */
static const symbol *binding(codec *c, const value *ref)
{
    if (!kind(ref, NMF_VALUE_REF) || ref->port)
        return NULL;
    symbol key = {ref->as.text, 0};
    return bsearch(&key, c->symbols, c->count, sizeof(symbol), cmp);
}

static bool entity_class(unsigned id)
{
    return id == ENTITY || id == MODEL || id == PLAIN_CAMERA || id == CAMERA || id == LIGHT || id == POINT ||
           id == SPRITE || id == CURVE;
}

static void validate_ownership(codec *c, const root **objects)
{
    size_t *parent = calloc(c->count, sizeof(*parent));
    size_t *incoming = calloc(c->count, sizeof(*incoming));
    size_t *queue = calloc(c->count, sizeof(*queue));
    unsigned char *seen = calloc(c->count, 1);
    if (!parent || !incoming || !queue || !seen)
        bad(c, "allocation");
    EACH(i, c->count)
    {
        const value *v = objects[i]->as.object.fields;
        unsigned cls = c->classes[i];
        const value *lists[] = {field(v, "scripts"), field(field(v, "behavior"), "nodes")};
        EACH(k, countof(lists)) {
            const value *xs = lists[k];
            if (!kind(xs, NMF_VALUE_ARRAY)) continue;
            EACH(j, xs->as.array.count) {
                const symbol *child = binding(c, item(xs,j));
                if (!child || parent[child->index])
                    bad(c, "missing or multiply owned behavior");
                else
                    parent[child->index] = i + 1;
            }
        }
        const symbol *p = binding(c, field(field(v, cls == HUD ? "rectangle" : "transform"), "parent"));
        if (p) {
            if (cls != HUD && !entity_class(c->classes[p->index]))
                bad(c, "invalid entity parent");
            parent[i] = p->index + 1;
        }
        if (cls == CAMERA || cls == LIGHT) {
            const symbol *target = binding(c, field(v, "target"));
            if (target && (target->index == i || !entity_class(c->classes[target->index])))
                bad(c, "invalid entity target");
        }
        const value *members = cls == GROUP ? field(v,"members") : NULL;
        if (members)
            EACH(j, members->as.array.count) {
                const symbol *child = binding(c,item(members,j));
                if (child && c->classes[child->index] == GROUP)
                    ++incoming[child->index];
            }
    }
    size_t end = 0;
    EACH(i, c->count)
    {
        if (c->classes[i] == GROUP && !incoming[i])
            queue[end++] = i;
        size_t at = i;
        while (!seen[at] && parent[at]) {
            seen[at] = 1;
            at = parent[at] - 1;
        }
        if (seen[at] == 1) bad(c, "cycle in behavior or entity hierarchy");
        for (at = i; seen[at] == 1; at = parent[at] - 1)
            seen[at] = 2;
    }
    EACH(i, end)
    {
        const value *xs = field(objects[queue[i]]->as.object.fields, "members");
        if (!xs) continue;
        EACH(j, xs->as.array.count) {
            const symbol *child = binding(c,item(xs,j));
            if (child && c->classes[child->index] == GROUP && !--incoming[child->index])
                queue[end++] = child->index;
        }
    }
    EACH(i, c->count) if (incoming[i]) bad(c, "cycle in groups");
    free(parent);
    free(incoming);
    free(queue);
    free(seen);
}

/* Only the expanded tree receives the lowered document. Keep the source
 * tree intact for printing, analysis and renaming. */
static void lower(nmf_static_t *st, nmf_ast_t *a, root *doc)
{
    nmf_arena_t *mem = st->arena;
    value *body = doc->as.object.fields;
    unsigned version = (unsigned)field(body, "format")->as.unsigned_integer;
    if (body->as.record.count != 10 || a->root_count < 2) {
        nmf_static_fail(st, doc->span, "Invalid v%u document metadata", version);
        return;
    }
    codec state = {0}, *c = &state;
    root *r = doc;
    if (!setup(c, a->root_count - 1))
        bad(c, "allocation");
    const root **objects = calloc(c->count, sizeof(*objects));
    if (!objects)
        bad(c, "allocation");
    size_t j = 0;
    EACH(i, a->root_count)
    {
        r = a->roots[i];
        if (r == doc)
            continue;
        if (r->kind != NMF_ROOT_OBJECT) {
            bad(c, "expected native object declaration");
            break;
        }
        unsigned t = r->as.object.class_id;
        if (!t && !r->as.object.type.qualifier.text.size) {
            for (t = 1; t < countof(types); ++t)
                if (types[t] && nmf_text_is(r->as.object.type.name.text, types[t])) break;
        }
        if (!(nmf_plugin_class(t) && t <= UINT8_MAX) && (t >= countof(types) || !types[t])) {
            bad(c, "unknown class");
            break;
        }
        r->as.object.class_id = t;
        objects[j] = r;
        c->classes[j] = t;
        c->symbols[j] = (symbol){r->name.text, (uint32_t)j};
        c->ids[j] = uint_value(c, field(r->as.object.fields, "id"));
        if (t == BEHAVIOR)
            c->flags[j] = uint_value(c, field(field(r->as.object.fields, "behavior"), "flags"));
        ++j;
    }
    if (!c->error)
        qsort(c->symbols, c->count, sizeof(symbol), cmp);
    EACH(i, c->count) if (i && !cmp(c->symbols + i, c->symbols + i - 1)) bad(c, "duplicate symbol");
    value rs = {.kind = NMF_VALUE_ARRAY, .as.array.count = c->count};
    rs.as.array.items = nmf_arena_alloc(mem, c->count * sizeof(value *));
    if (!rs.as.array.items)
        bad(c, "allocation");
    j = 0;
    EACH(i, a->root_count)
    {
        r = a->roots[i];
        if (r == doc)
            continue;
        c->cls = c->classes[j];
        const value *fields = r->as.object.fields;
        const value *str = field(fields, "name");
        if (!kind(str, NMF_VALUE_STRING) && !kind(str, NMF_VALUE_BYTES)) {
            bad(c, "name");
            break;
        }
        c->binary.size = 0;
        if (nmf_plugin_class(c->cls)) {
            if (fields->as.record.count != 3 ||
                !nmf_plugin_sections(c->cls, field(fields, "sections"), &c->binary, indexed_id, c))
                bad(c, "invalid plugin sections");
        } else {
            object(c, fields);
            if (!c->error) validate(c, r, objects);
        }
        if (c->error)
            break;
        value *x = item(&rs, j) = nmf_arena_alloc(mem, sizeof(value));
        if (!x) {
            bad(c, "allocation");
            break;
        }
        x->kind = NMF_VALUE_RECORD;
        x->as.record.count = 5;
        x->as.record.fields = nmf_arena_alloc(mem, 5 * sizeof(nmf_ast_field_t));
        if (!x->as.record.fields || !assign(x, mem, 0, "index", literal((uint32_t)j)) ||
            !assign(x, mem, 1, "id", literal(c->ids[j])) || !assign(x, mem, 2, "class", literal(c->cls)) ||
            !assign(x, mem, 3, "name",
                    kind(str, NMF_VALUE_BYTES) ? *str : encoded(mem, str->as.text.data, str->as.text.size)) ||
            !assign(x, mem, 4, "chunk", encoded(mem, c->binary.data, c->binary.size)) || mem->failed)
            bad(c, "allocation");
        ++j;
    }
    if (!c->error)
        validate_ownership(c, objects);
    if (!c->error) {
        r = doc;
        value *v = nmf_arena_alloc(mem, sizeof(value));
        if (v) {
            v->kind = NMF_VALUE_RECORD;
            v->as.record.count = 11;
            v->as.record.fields = nmf_arena_alloc(mem, 11 * sizeof(nmf_ast_field_t));
            if (v->as.record.fields) {
                memcpy(v->as.record.fields, body->as.record.fields, 10 * sizeof(nmf_ast_field_t));
                lower_managers(c, mem, v);
                lower_files(c, mem, v);
                if (c->error || mem->failed || !assign(v, mem, 10, "records", rs) || !nmf_records_valid(v))
                    bad(c, "metadata or duplicate id");
                else {
                    doc->as.object.fields = v;
                    a->roots[0] = doc;
                    a->root_count = 1;
                }
            }
        }
    }
    free(objects);
    if (c->error)
        nmf_static_fail(st, r->span, "Invalid v%u object '%s': %s", version,
                        r->name.text.data ? r->name.text.data : "document", c->error);
    cleanup(c);
}

/* Detached record tables also carry a format, but bypass typed lowering. */
static const value *indexed_format(const root *r)
{
    if (r->kind != NMF_ROOT_DOCUMENT || field(r->as.object.fields, "records"))
        return NULL;
    return field(r->as.object.fields, "format");
}

static bool supported_format(const value *format)
{
    return format && format->kind == NMF_VALUE_UNSIGNED &&
           (format->as.unsigned_integer == 8 || format->as.unsigned_integer == 9);
}

bool nmf_has_indexed_document(const nmf_ast_t *a)
{
    for (size_t i = 0; i < a->root_count; ++i)
        if (supported_format(indexed_format(a->roots[i])))
            return true;
    return false;
}

/* Return whether this codec handled the document, including diagnostics. */
bool nmf_indexed_lower(nmf_static_t *st, nmf_ast_t *a, const nmf_sources_t *sources)
{
    for (size_t i = 0; i < a->root_count; ++i) {
        root *r = a->roots[i];
        const value *format = indexed_format(r);
        if (!format)
            continue;
        if (!supported_format(format)) {
            nmf_static_fail(st, format->span, "Expected indexed document format 8 or 9");
            return true;
        }

        bool has_scripts = field(r->as.object.fields, "script_bindings") || field(r->as.object.fields, "layout");
        for (size_t j = 0; !has_scripts && j < a->root_count; ++j)
            has_scripts = a->roots[j]->kind == NMF_ROOT_SCRIPT;
        root **scripts = NULL;
        size_t count = 0;
        if (has_scripts && !nmf_indexed_restore_scripts(st, a, sources, r, &scripts, &count))
            return true;

        lower(st, a, r);
        if (!count || st->failed || st->arena->failed)
            return true;
        root **roots = nmf_static_alloc(st, (count + 1) * sizeof(*roots));
        if (!roots)
            return true;
        roots[0] = r;
        memcpy(roots + 1, scripts, count * sizeof(*roots));
        a->roots = roots;
        a->root_count = count + 1;
        return true;
    }
    return false;
}
