/* Libraries generated from the original's export (nmf/export.h): its
 * parameter types and building blocks as `extern type` and `extern block`
 * declarations. Each declaration is put together as text, parsed and
 * written again by the printer, so that a library is canonical text; what
 * the language cannot yet write of the original is left out, with a
 * comment before where it would have been saying what and why. */
#include "nmf/export.h"

/* All declarations emitted from the public catalog tables form the
 * generated interface. Comments about omitted records remain comments. */
#define PUBLIC_EXTERN "export extern "

#include "ast.h"
#include "catalog_header.h"
#include "literal.h"
#include "block_effects.h"
#include "setting_slots.h"
#include "../model/angle.h"
#include "../model/ascii.h"
#include "../model/common.h"
#include "../model/json.h"
#include "../model/member_text.h"
#include "../model/original_values.h"
#include "../model/behavior_flags.h"
#include "../model/parameter_types.h"
#include "../model/set.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The original's type flags (CKPARAMETERTYPE_*) and behavior flags. */
enum { VARIABLE_SIZE = 0x01, FLAGS_BODY = 0x08, STRUCT_BODY = 0x10, ENUM_BODY = 0x20,
       NO_ENDIAN = 0x80 };
enum { BEHAVIORAL_OBJECT = 19, TARGETABLE = 0x40000 };


/* Names the libraries of types have, which no DLL's library may take. */
static const char *const type_libraries[] = {"standard", "types"};

typedef struct type {
    nmf_guid_t guid;
    const char *original; /* Its name in the export. */
    char *name;           /* As the libraries write it. */
    const nmf_word_t *word;
    uint32_t size, flags;
    int class_id;
    nmf_guid_t derives, saver;
    const char *category;
    yyjson_val *values, *members;
    bool shared;           /* Another type has its name, or it has none. */
    const char *undeclarable; /* Why it cannot be declared yet; NULL when it can. */
    bool written;          /* Declared in its library: a slot can name it. */
} type_t;

typedef struct block {
    yyjson_val *x;
    const char *name;
    size_t dll; /* The DLL's number. */
    bool shared; /* Another block of its DLL has its name, or it has none. */
} block_t;

typedef struct dll {
    const char *name; /* As the export writes it. */
    char *library;
} dll_t;

typedef struct layout {
    nmf_guid_t block;
    yyjson_val *locals;
} layout_t;

struct nmf_library_set {
    nmf_library_text_t *items;
    size_t count, capacity;
};

typedef struct generating {
    type_t *types;
    size_t type_count;
    block_t *blocks;
    size_t block_count;
    dll_t *dlls; /* As many as blocks at most, so that it never moves. */
    size_t dll_count;
    layout_t *layouts;
    size_t layout_count;
    /* Indexes: types by guid and by the class they refer to, layouts by
     * block, blocks and DLLs by name. */
    nmf_set_t type_guids, type_names, classes, layout_guids, block_names, dll_names, library_names;
    yyjson_doc *docs[6];
    nmf_library_set_t *set;
    nmf_status_t failed; /* The first error, or NMF_OK. */
    nmf_diagnostic_t *d;
} generating_t;

static void fail(generating_t *g, nmf_status_t status, const char *what, const char *about)
{
    if (!g->failed)
        g->failed = nmf_core_error(g->d, status, "E_FLOW_LIBRARY: %s%s%s", what,
                                   about ? ": " : "", about ? about : "");
}
static void out_of_memory(generating_t *g)
{
    fail(g, NMF_OUT_OF_MEMORY, "allocation failed", NULL);
}
/* Add a key to an index, false when memory ran out; `*there` is the equal
 * key already there, or the key. */
static bool indexed(generating_t *g, nmf_set_t *set, uint64_t hash, const void *key,
                    const void **there)
{
    *there = nmf_set_add(set, hash, key);
    if (!*there)
        out_of_memory(g);
    return *there != NULL;
}

/* ---- Reading the export ------------------------------------------------ */

static nmf_guid_t guid_of(yyjson_val *v)
{
    if (!yyjson_is_arr(v) || yyjson_arr_size(v) != 2)
        return (nmf_guid_t){0};
    return (nmf_guid_t){(uint32_t)yyjson_get_uint(yyjson_arr_get(v, 0)),
                        (uint32_t)yyjson_get_uint(yyjson_arr_get(v, 1))};
}
static bool none(nmf_guid_t g)
{
    return !g.d1 && !g.d2;
}
static const char *text_of(yyjson_val *o, const char *key)
{
    yyjson_val *v = yyjson_obj_get(o, key);
    return yyjson_is_str(v) ? yyjson_get_str(v) : NULL;
}
static const char *name_of(yyjson_val *o)
{
    return text_of(o, "name") ? text_of(o, "name") : "";
}
static uint64_t number_of(yyjson_val *o, const char *key)
{
    yyjson_val *v = yyjson_obj_get(o, key);
    return yyjson_is_int(v) ? yyjson_get_uint(v) : 0;
}

static yyjson_val *array_of(generating_t *g, size_t at, const nmf_source_t *source, bool needed)
{
    if (!source->text || !source->size) {
        if (needed)
            fail(g, NMF_INVALID_ARGUMENT,
                 "the export has no table of parameter types or of building blocks", NULL);
        return NULL;
    }
    g->docs[at] = yyjson_read(source->text, source->size, 0);
    yyjson_val *root = yyjson_doc_get_root(g->docs[at]);
    if (!yyjson_is_arr(root)) {
        fail(g, NMF_INVALID_ARGUMENT, "a table of the export is not a JSON array", NULL);
        return NULL;
    }
    return root;
}

/* A guid the operation export writes as "0xD1-0xD2"; zero for none. */
static nmf_guid_t text_guid(yyjson_val *v)
{
    unsigned d1 = 0, d2 = 0;
    const char *text = yyjson_get_str(v);
    if (!text || sscanf(text, "0x%x-0x%x", &d1, &d2) != 2)
        return (nmf_guid_t){0, 0};
    return (nmf_guid_t){d1, d2};
}

static bool same_type_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const type_t *)a)->guid, ((const type_t *)b)->guid);
}
static bool same_type_class(const void *a, const void *b)
{
    return ((const type_t *)a)->class_id == ((const type_t *)b)->class_id;
}
static bool same_type_name(const void *a, const void *b)
{
    return !strcmp(((const type_t *)a)->original, ((const type_t *)b)->original);
}
static bool same_layout(const void *a, const void *b)
{
    return nmf_guid_equal(((const layout_t *)a)->block, ((const layout_t *)b)->block);
}
static bool same_block_name(const void *a, const void *b)
{
    const block_t *x = a, *y = b;
    return x->dll == y->dll && !strcmp(x->name, y->name);
}
static bool same_dll(const void *a, const void *b)
{
    return !strcmp(((const dll_t *)a)->name, ((const dll_t *)b)->name);
}
static bool same_library(const void *a, const void *b)
{
    return !strcmp(*(const char *const *)a, *(const char *const *)b);
}
static uint64_t hash_class(int class_id)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, &class_id, sizeof(class_id)));
}

static const char *undeclarable(const type_t *t);

static const type_t *type_of_guid(const generating_t *g, nmf_guid_t guid)
{
    const type_t key = {.guid = guid};
    return nmf_set_find(&g->type_guids, nmf_hash_guid(guid), &key);
}
/* The first type the export lists under a name. */
static const type_t *type_of_name(const generating_t *g, const char *original)
{
    const type_t key = {.original = original};
    return nmf_set_find(&g->type_names, nmf_hash_string(original), &key);
}

/* The types and the names they are written with: the language's word, the
 * original's name, or for a name more than one type has, or none, the name
 * with the guid. */
static void read_types(generating_t *g, yyjson_val *table)
{
    size_t n = yyjson_arr_size(table);
    if (!(g->types = calloc(n ? n : 1, sizeof(*g->types)))) {
        out_of_memory(g);
        return;
    }
    nmf_set_t names = {.same = same_type_name};
    yyjson_val *t;
    yyjson_arr_iter it;
    yyjson_arr_iter_init(table, &it);
    while (!g->failed && (t = yyjson_arr_iter_next(&it))) {
        type_t *x = &g->types[g->type_count++];
        *x = (type_t){.guid = guid_of(yyjson_obj_get(t, "guid")),
                      .original = name_of(t),
                      .size = (uint32_t)number_of(t, "size"),
                      .flags = (uint32_t)number_of(t, "flags"),
                      .class_id = (int)number_of(t, "class_id"),
                      .derives = guid_of(yyjson_obj_get(t, "derived_from")),
                      .saver = guid_of(yyjson_obj_get(t, "saver_manager")),
                      .category = text_of(t, "category") ? text_of(t, "category") : "",
                      .values = yyjson_obj_get(t, "values"),
                      .members = yyjson_obj_get(t, "members")};
        x->word = nmf_word_of_guid(x->guid);
        x->shared = !x->word && !x->original[0];
        x->undeclarable = undeclarable(x);
        const void *there;
        (void)indexed(g, &g->type_guids, nmf_hash_guid(x->guid), x, &there);
        (void)indexed(g, &g->type_names, nmf_hash_string(x->original), x, &there);
        if (!x->word && indexed(g, &names, nmf_hash_string(x->original), x, &there) &&
            there != x)
            x->shared = ((type_t *)there)->shared = true;
    }
    nmf_set_release(&names);
    for (size_t i = 0; i < g->type_count && !g->failed; i++) {
        type_t *x = &g->types[i];
        nmf_buffer_t b = {0};
        if (x->word)
            nmf_printf(&b, "%s", x->word->word);
        else if (x->shared)
            nmf_printf(&b, "%s%s%08X-%08X", x->original, x->original[0] ? " " : "", x->guid.d1,
                       x->guid.d2);
        else
            nmf_printf(&b, "%s", x->original);
        if (b.failed)
            out_of_memory(g);
        x->name = b.data;
    }
}

/* ---- Writing ----------------------------------------------------------- */

static void name(nmf_buffer_t *b, const char *s)
{
    nmf_literal_write_name(b, (nmf_text_t){s, strlen(s)});
}
static void guid(nmf_buffer_t *b, nmf_guid_t g)
{
    nmf_printf(b, "guid\"%08X-%08X\"", g.d1, g.d2);
}

/* A type as a library names it: a word everywhere, any other type by its
 * name in `types` and through the alias T elsewhere. */
static void type_reference(nmf_buffer_t *b, const type_t *t, bool qualified)
{
    if (!t->word && qualified)
        nmf_printf(b, "T.");
    name(b, t->name);
}

/* Write declarations put together as text the way the canonical text
 * writes them. */
static void canonical(generating_t *g, nmf_buffer_t *out, nmf_buffer_t *text)
{
    nmf_ast_t *tree = NULL;
    nmf_diagnostic_t syntax = {0};
    if (text->failed)
        out_of_memory(g);
    else if (nmf_ast_parse(text->data ? text->data : "", text->size, &tree, g->d ? &syntax : NULL)
             != NMF_OK)
        fail(g, NMF_INVALID_ARGUMENT, "a generated declaration does not read back",
             syntax.detail);
    nmf_diagnostic_release(&syntax);
    for (size_t i = 0; tree && i < tree->root_count; i++)
        nmf_ast_write_root(out, tree->roots[i]);
    nmf_ast_destroy(tree);
    text->size = 0;
}

static void add_library(generating_t *g, const char *library, nmf_buffer_t *text)
{
    nmf_library_set_t *set = g->set;
    if (set->count == set->capacity) {
        size_t capacity = set->capacity ? set->capacity * 2 : 32;
        nmf_library_text_t *grown = realloc(set->items, capacity * sizeof(*grown));
        if (!grown) {
            out_of_memory(g);
            return;
        }
        set->items = grown;
        set->capacity = capacity;
    }
    char *copy = nmf_text_copy(library);
    nmf_append(text, "", 0); /* A text there is, however short. */
    if (!copy || text->failed) {
        free(copy);
        out_of_memory(g);
        return;
    }
    set->items[set->count++] = (nmf_library_text_t){copy, text->data, text->size};
    *text = (nmf_buffer_t){0};
}

static const char header[] = NMF_CATALOG_HEADER;

/* Why a type cannot be declared yet; NULL when it can. Members of one
 * name are kept as the original keeps them; a text names the first. */
static const char *undeclarable(const type_t *t)
{
    if (!(t->flags & (ENUM_BODY | FLAGS_BODY)))
        return NULL;
    yyjson_val *v;
    yyjson_arr_iter it;
    yyjson_arr_iter_init(t->values, &it);
    while ((v = yyjson_arr_iter_next(&it)))
        if (!text_of(v, "name"))
            return "a member has no name";
    return NULL;
}

static void type_declaration(nmf_buffer_t *b, const generating_t *g, const type_t *t)
{
    /* The enum of parameter types lists the indices the original gave them
     * while it ran; a value is written as the type it names. */
    const char *body = nmf_original_names_types(t->guid) ? NULL
                       : t->flags & ENUM_BODY            ? "enum"
                       : t->flags & FLAGS_BODY           ? "flags"
                       : t->flags & STRUCT_BODY          ? "struct"
                                                         : NULL;
    nmf_printf(b, "@[guid: ");
    guid(b, t->guid);
    if (!body) {
        nmf_printf(b, ", size: %u", t->size);
        if (!none(t->derives)) {
            nmf_printf(b, ", derives: ");
            type_reference(b, type_of_guid(g, t->derives), false);
        }
        if (t->class_id)
            nmf_printf(b, ", class: %d", t->class_id);
        if (!none(t->saver)) {
            nmf_printf(b, ", saved_by: ");
            guid(b, t->saver);
        }
        if (t->flags & VARIABLE_SIZE)
            nmf_printf(b, ", variable_size: true");
        if (t->flags & NO_ENDIAN)
            nmf_printf(b, ", no_endian_conversion: true");
        if (nmf_original_components(t->guid))
            nmf_printf(b, ", components: %zu", nmf_original_components(t->guid));
    }
    nmf_printf(b, "] " PUBLIC_EXTERN "type ");
    name(b, t->name);
    if (body) {
        nmf_printf(b, " = %s { ", body);
        bool structure = t->flags & STRUCT_BODY;
        yyjson_val *m;
        yyjson_arr_iter it;
        yyjson_arr_iter_init(structure ? t->members : t->values, &it);
        for (size_t i = 0; (m = yyjson_arr_iter_next(&it)); i++) {
            nmf_printf(b, i ? ", " : "");
            name(b, name_of(m));
            nmf_printf(b, ": ");
            if (structure)
                type_reference(b, type_of_guid(g, guid_of(yyjson_obj_get(m, "type_guid"))), false);
            else
                nmf_printf(b, "%d", (int)yyjson_get_sint(yyjson_obj_get(m, "value")));
        }
        nmf_printf(b, " }");
    }
    nmf_printf(b, ";\n");
}

/* A type is declared after what it is made of; one whose parts cannot be is
 * left out. */
static bool parts_written(const generating_t *g, const type_t *t)
{
    const type_t *d = none(t->derives) ? NULL : type_of_guid(g, t->derives);
    if (!(t->flags & (ENUM_BODY | FLAGS_BODY | STRUCT_BODY)) && !none(t->derives) &&
        (!d || !d->written))
        return false;
    if (t->flags & STRUCT_BODY) {
        yyjson_val *m;
        yyjson_arr_iter it;
        yyjson_arr_iter_init(t->members, &it);
        while ((m = yyjson_arr_iter_next(&it))) {
            const type_t *p = type_of_guid(g, guid_of(yyjson_obj_get(m, "type_guid")));
            if (!p || !p->written)
                return false;
        }
    }
    return true;
}

/* The type a class's objects are referred to by: one of the class that
 * refers to objects or derives from another, else any of the class. */
static void index_classes(generating_t *g)
{
    for (size_t pass = 0; pass < 2 && !g->failed; pass++)
        for (size_t i = 0; i < g->type_count && !g->failed; i++) {
            const type_t *t = &g->types[i];
            const void *there;
            if (t->class_id && t->written &&
                (pass || !strcmp(t->category, "object_ref") || !none(t->derives)))
                (void)indexed(g, &g->classes, hash_class(t->class_id), t, &there);
        }
}
static const type_t *class_type(const generating_t *g, int class_id)
{
    const type_t key = {.class_id = class_id};
    return nmf_set_find(&g->classes, hash_class(class_id), &key);
}

/* The name the original registers a class under, as Registered Class lists
 * it; NULL for none. */
static const char *class_name(const generating_t *g, int class_id)
{
    for (size_t i = 0; i < g->type_count; i++) {
        if (!nmf_guid_equal(g->types[i].guid, NMF_GUID_REGISTERED_CLASS))
            continue;
        yyjson_val *m;
        yyjson_arr_iter it;
        yyjson_arr_iter_init(g->types[i].values, &it);
        while ((m = yyjson_arr_iter_next(&it)))
            if (yyjson_get_sint(yyjson_obj_get(m, "value")) == class_id && text_of(m, "name") &&
                *text_of(m, "name"))
                return text_of(m, "name");
    }
    return NULL;
}

static void write_type_libraries(generating_t *g)
{
    nmf_buffer_t standard = {0}, types = {0}, text = {0};
    nmf_printf(&standard, "%s// The standard declaration: the language's words for the original's "
                          "types.\n",
               header);
    nmf_printf(&types, "%s// The original's parameter types, but those the standard declaration "
                       "names.\n",
               header);
    /* Declared in rounds, each type once what it is made of is; a round
     * declares at least one, so there are at most as many as types. */
    bool progress = true;
    while (progress && !g->failed) {
        progress = false;
        for (size_t i = 0; i < g->type_count && !g->failed; i++) {
            type_t *t = &g->types[i];
            if (t->written || t->undeclarable || !parts_written(g, t))
                continue;
            type_declaration(&text, g, t);
            canonical(g, t->word ? &standard : &types, &text);
            t->written = progress = true;
        }
    }
    for (size_t i = 0; i < g->type_count; i++) {
        const type_t *t = &g->types[i];
        if (t->written)
            continue;
        nmf_printf(&types, "// Not declared: %s (%08X-%08X): %s.\n", t->original, t->guid.d1,
                   t->guid.d2,
                   t->undeclarable ? t->undeclarable : "what it is made of is not declared");
    }
    free(text.data);
    add_library(g, type_libraries[0], &standard);
    add_library(g, type_libraries[1], &types);
    free(standard.data);
    free(types.data);
}

/* ---- Defaults ---------------------------------------------------------- */

/* A member of an enum or flags type in the export, by its position. */
static bool exported_member(void *user, size_t index, const char **name, int32_t *value)
{
    const type_t *t = user;
    yyjson_val *m = yyjson_arr_get(t->values, index);
    if (!m)
        return false;
    *name = text_of(m, "name");
    *value = (int32_t)yyjson_get_sint(yyjson_obj_get(m, "value"));
    return true;
}

/* What a type is kept as, at the end of what it derives from. */
static const type_t *root_of(const generating_t *g, const type_t *t)
{
    for (size_t step = 0; t && !none(t->derives) && step < g->type_count; step++)
        t = type_of_guid(g, t->derives);
    return t;
}

/* A slot's default as a NeMoFlow literal, from the original's text of it.
 * False for a text the language has no literal for. */
static bool default_literal(nmf_buffer_t *b, const generating_t *g, const type_t *t,
                            const char *text)
{
    double x;
    bool yes;
    if (nmf_guid_equal(t->guid, NMF_GUID_BOOL)) {
        if (!nmf_original_read_bool(text, &yes))
            return false;
        nmf_printf(b, "%s", yes ? "true" : "false");
    } else if (nmf_original_names_types(t->guid)) {
        /* A parameter type, by the name the original's text gives it. */
        const type_t *named = type_of_name(g, text);
        if (!named || !named->written)
            return false;
        type_reference(b, named, true);
    } else if (t->flags & (ENUM_BODY | FLAGS_BODY)) {
        int32_t member;
        if (!nmf_original_read_members(text, t->guid, t->flags & FLAGS_BODY, exported_member,
                                       (void *)t, &member))
            return false;
        nmf_buffer_t names = {0};
        if (nmf_member_text_write(&names, member, t->flags & FLAGS_BODY, exported_member, (void *)t))
            nmf_literal_write_string(b, (nmf_text_t){names.data, names.size});
        else
            nmf_printf(b, "%ld", (long)member);
        b->failed = b->failed || names.failed;
        free(names.data);
    } else if (nmf_guid_equal(t->guid, NMF_GUID_INT)) {
        nmf_printf(b, "%ld", (long)nmf_original_read_int(text));
    } else if (nmf_guid_equal(t->guid, NMF_GUID_TIME)) {
        if (!nmf_original_read_time(text, &x))
            return false;
        nmf_printf(b, "%ldms", (long)x);
    } else if (t->flags & STRUCT_BODY) {
        /* The original gives each member the part of the text between
         * semicolons (CKStructStringFunc); an empty part leaves a member as
         * it starts, which is not written. */
        type_reference(b, t, true);
        nmf_printf(b, "(");
        yyjson_val *m;
        yyjson_arr_iter it;
        yyjson_arr_iter_init(t->members, &it);
        for (size_t i = 0; (m = yyjson_arr_iter_next(&it)); i++) {
            size_t length = strcspn(text, ";");
            const type_t *part = type_of_guid(g, guid_of(yyjson_obj_get(m, "type_guid")));
            char *piece = length ? malloc(length + 1) : NULL;
            if (piece) {
                memcpy(piece, text, length);
                piece[length] = '\0';
            }
            nmf_printf(b, i ? ", " : "");
            bool read = piece && part && default_literal(b, g, part, piece);
            free(piece);
            if (!read)
                return false;
            text += length + (text[length] != '\0');
        }
        nmf_printf(b, ")");
    } else if (nmf_original_components(t->guid)) {
        float parts[16];
        if (!nmf_original_read_components(t->guid, text, parts))
            return false;
        type_reference(b, t, true);
        nmf_printf(b, "(");
        for (size_t i = 0; i < nmf_original_components(t->guid); i++) {
            nmf_printf(b, i ? ", " : "");
            if (nmf_guid_equal(t->guid, NMF_GUID_EULER_ANGLES))
                nmf_literal_write_degrees(b, nmf_angle_degrees(parts[i]));
            else
                nmf_literal_write_float(b, parts[i]);
        }
        nmf_printf(b, ")");
    } else if (nmf_guid_equal(t->guid, NMF_GUID_ANGLE)) {
        nmf_original_read_angle(text, &x);
        nmf_literal_write_degrees(b, nmf_angle_degrees((float)x));
    } else if (nmf_guid_equal(t->guid, NMF_GUID_PERCENTAGE)) {
        if (!nmf_original_read_percentage(text, &x))
            return false;
        nmf_literal_write_real(b, x);
    } else if (root_of(g, t) && nmf_guid_equal(root_of(g, t)->guid, NMF_GUID_FLOAT)) {
        if (!nmf_original_read_float(text, &x))
            return false;
        nmf_literal_write_real(b, x);
    } else if (nmf_original_reads_no_text(t->guid) && t->size) {
        /* The original does not read the text: the value is the zero it
         * starts as. */
        nmf_printf(b, "bytes\"");
        for (unsigned i = 0; i < t->size; i++)
            nmf_printf(b, "00");
        nmf_printf(b, "\"");
    } else if (nmf_guid_equal(t->guid, NMF_GUID_STRING) || !none(t->saver))
        nmf_literal_write_string(b, (nmf_text_t){text, strlen(text)});
    else if (t->class_id && (!strcmp(text, "NULL") || !strcmp(text, "0")))
        nmf_printf(b, "none");
    else
        return false;
    return true;
}

/* ---- Blocks ------------------------------------------------------------ */

/* A slot; a default the language has no literal for goes to `notes`. */
static void slot(nmf_buffer_t *b, nmf_buffer_t *notes, const generating_t *g, const char *kind,
                 yyjson_val *p)
{
    const type_t *type = type_of_guid(g, guid_of(yyjson_obj_get(p, "type_guid")));
    const char *text = text_of(p, "default_value");
    nmf_buffer_t value = {0};
    bool valued = text && *text && default_literal(&value, g, type, text);
    if (text && *text && !valued && nmf_original_system_names(type->guid))
        nmf_printf(notes,
                   "// The default of '%s' is not written: \"%s\" is what one system calls a "
                   "%s.\n",
                   name_of(p), text, type->original);
    else if (text && *text && !valued)
        nmf_printf(notes, "// The default of '%s' is not written: %s has no literal for \"%s\".\n",
                   name_of(p), type->original, text);
    nmf_printf(b, "%s ", kind);
    name(b, name_of(p));
    nmf_printf(b, ": ");
    type_reference(b, type, true);
    if (valued)
        nmf_printf(b, " = %s", value.data);
    nmf_printf(b, "; ");
    free(value.data);
}

static yyjson_val *layout_of(const generating_t *g, nmf_guid_t block)
{
    const layout_t key = {.block = block};
    const layout_t *found = nmf_set_find(&g->layout_guids, nmf_hash_guid(block), &key);
    return found ? found->locals : NULL;
}

static const char *const parameter_lists[] = {"input_params", "output_params", "local_params",
                                              "settings"};

/* A slot of a block whose type no library declares, the export lacking
 * it; NULL when there is none. A block with one is not declared. */
static yyjson_val *untyped_slot(const generating_t *g, yyjson_val *x)
{
    for (size_t k = 0; k < sizeof(parameter_lists) / sizeof(*parameter_lists); k++) {
        yyjson_val *p;
        yyjson_arr_iter it;
        yyjson_arr_iter_init(yyjson_obj_get(x, parameter_lists[k]), &it);
        while ((p = yyjson_arr_iter_next(&it))) {
            const type_t *t = type_of_guid(g, guid_of(yyjson_obj_get(p, "type_guid")));
            if (!t || !t->written)
                return p;
        }
    }
    return NULL;
}

/* A block is written by its name, or, when another block of its DLL has
 * that name too or it has none, by the name and its guid, as a type is. */
/* The slots of one lane a block's settings add, in the library the table
 * says declares them. */
static void setting_slot_lines(nmf_buffer_t *b, const generating_t *g, const char *library,
                               const char *block, bool output)
{
    for (size_t i = 0; i < nmf_setting_slot_count; i++) {
        const nmf_setting_slot_t *s = &nmf_setting_slots[i];
        const type_t *type = type_of_name(g, s->type);
        if (strcmp(s->block, block) || strcmp(s->library, library) || s->output != output || !type)
            continue;
        for (unsigned n = s->count ? 1 : 0; n <= s->count; n++) {
            if (s->count && !n)
                continue;
            nmf_buffer_t slot = {0};
            if (s->count)
                nmf_printf(&slot, "%u", n);
            nmf_printf(&slot, "%s", s->name);
            nmf_printf(b, "%s ", output ? "pout" : "pin");
            name(b, slot.data ? slot.data : "");
            free(slot.data);
            nmf_printf(b, ": ");
            type_reference(b, type, true);
            nmf_printf(b, " when ");
            name(b, s->setting);
            if (s->count)
                nmf_printf(b, " >= %u", n);
            nmf_printf(b, "; ");
        }
    }
}

static void block_declaration(generating_t *g, nmf_buffer_t *out, const block_t *block)
{
    yyjson_val *x = block->x;
    nmf_guid_t id = guid_of(yyjson_obj_get(x, "guid"));
    uint32_t flags = (uint32_t)number_of(x, "behavior_flags");
    int class_id = (int)number_of(x, "compatible_class_id");
    nmf_buffer_t b = {0}, notes = {0};
    uint32_t written = 0;
    nmf_printf(&b, "@[guid: ");
    guid(&b, id);
    nmf_printf(&b, ", version: %u", (unsigned)number_of(x, "version"));
    static const char *const keys[] = {"variable", "creates", "messages", "editor"};
    for (size_t k = 0; k < sizeof(keys) / sizeof(*keys); k++) {
        bool any = false;
        for (const nmf_behavior_flag_word_t *w = nmf_behavior_flag_words; w->key; w++)
            if (!strcmp(w->key, keys[k]) && (flags & w->flag)) {
                nmf_printf(&b, any ? ", \"%s\"" : ", %s: [\"%s\"", any ? w->word : keys[k],
                           w->word);
                any = true;
                written |= w->flag;
            }
        if (any)
            nmf_printf(&b, "]");
    }
    const type_t *cls = class_id ? class_type(g, class_id) : NULL;
    bool targetable = flags & TARGETABLE;
    bool classed = class_id && class_id != BEHAVIORAL_OBJECT;
    if (!targetable && classed && cls) {
        nmf_printf(&b, ", compatible_class: ");
        type_reference(&b, cls, true);
    }
    /* A class no type refers to is named as the original registers it; a
     * target is then of the type the original gives that class. */
    const char *registered = classed && !cls ? class_name(g, class_id) : NULL;
    nmf_guid_t borrowed;
    const type_t *target = cls;
    if (registered && (!targetable || (nmf_original_class_parameter(class_id, &borrowed) &&
                                       (target = type_of_guid(g, borrowed))))) {
        nmf_printf(&b, ", compatible_class: ");
        nmf_literal_write_string(&b, (nmf_text_t){registered, strlen(registered)});
    } else
        registered = NULL;
    if (flags & NMF_BEHAVIOR_ACTIVE) {
        nmf_printf(&b, ", active: true");
        written |= NMF_BEHAVIOR_ACTIVE;
    }
    /* A block another of its DLL shares a name with is declared under a
     * name of its own, and says the host's. */
    if (block->shared) {
        nmf_printf(&b, ", name: ");
        nmf_literal_write_string(&b, (nmf_text_t){block->name, strlen(block->name)});
    }
    const nmf_block_effect_spec_t *effects =
        nmf_block_effect_find(id, (uint32_t)number_of(x, "version"), true, (nmf_text_t){0});
    if (effects) {
        nmf_printf(&b, ", host_effects: [");
        for (size_t i = 0; i < effects->effect_count; i++) {
            const nmf_host_effect_t *eff = &effects->effects[i];
            const char *dom = nmf_effect_domain_word(eff->domain);
            const char *acc = nmf_effect_access_word(eff->access);
            nmf_printf(&b, "%s{domain: \"%s\", access: \"%s\"", i ? ", " : "", dom, acc);
            if (eff->on_target)
                nmf_printf(&b, ", target: true");
            if (eff->pin) {
                nmf_printf(&b, ", pin: ");
                nmf_literal_write_string(&b, (nmf_text_t){eff->pin, strlen(eff->pin)});
            }
            if (eff->hierarchy) {
                nmf_printf(&b, ", hierarchy: ");
                nmf_literal_write_string(&b, (nmf_text_t){eff->hierarchy, strlen(eff->hierarchy)});
            }
            nmf_printf(&b, "}");
        }
        nmf_printf(&b, "]");
        if (effects->cancel_input) {
            nmf_printf(&b, ", cancel_inputs: [");
            nmf_literal_write_string(&b, (nmf_text_t){effects->cancel_input, strlen(effects->cancel_input)});
            nmf_printf(&b, "]");
        }
    }
    nmf_printf(&b, "] " PUBLIC_EXTERN "block ");
    nmf_buffer_t named = {0};
    if (block->shared)
        nmf_printf(&named, "%s%s%08X-%08X", block->name, block->name[0] ? " " : "", id.d1, id.d2);
    name(&b, block->shared ? (named.data ? named.data : "") : block->name);
    free(named.data);
    nmf_printf(&b, " { ");
    yyjson_val *v;
    yyjson_arr_iter it;
    static const char *const pulses[] = {"inputs", "outputs"};
    for (size_t k = 0; k < 2; k++) {
        yyjson_arr_iter_init(yyjson_obj_get(x, pulses[k]), &it);
        while ((v = yyjson_arr_iter_next(&it))) {
            nmf_printf(&b, "%s ", k ? "out" : "in");
            name(&b, yyjson_get_str(v) ? yyjson_get_str(v) : "");
            nmf_printf(&b, "; ");
        }
    }
    static const char *const kinds[] = {"pin", "pout", "local", "setting"};
    for (size_t k = 0; k < 2; k++) {
        yyjson_arr_iter_init(yyjson_obj_get(x, parameter_lists[k]), &it);
        while ((v = yyjson_arr_iter_next(&it)))
            slot(&b, &notes, g, kinds[k], v);
        setting_slot_lines(&b, g, g->dlls[block->dll].library, name_of(x), k);
    }
    /* Locals and settings in the order the DLL declares them, where the
     * export has it; otherwise the locals first. */
    yyjson_val *layout = layout_of(g, id);
    if (layout) {
        yyjson_arr_iter_init(layout, &it);
        while ((v = yyjson_arr_iter_next(&it)))
            slot(&b, &notes, g, yyjson_get_bool(yyjson_obj_get(v, "setting")) ? "setting" : "local",
                 v);
    } else
        for (size_t k = 2; k < 4; k++) {
            yyjson_arr_iter_init(yyjson_obj_get(x, parameter_lists[k]), &it);
            while ((v = yyjson_arr_iter_next(&it)))
                slot(&b, &notes, g, kinds[k], v);
        }
    if (targetable && target) {
        nmf_printf(&b, "target Target: ");
        type_reference(&b, target, true);
        nmf_printf(&b, "; ");
    }
    nmf_printf(&b, "}\n");
    uint32_t rest = flags & ~(written | TARGETABLE);
    if (rest)
        nmf_printf(&notes, "// Behavior flags 0x%08X are not written: the language has no words "
                           "for them.\n",
                   rest);
    if (classed && !cls && !registered)
        nmf_printf(&notes, "// Its %s is not written: no declared type refers to class %d.\n",
                   targetable ? "target" : "compatible class", class_id);
    nmf_printf(out, "\n");
    if (notes.size)
        nmf_append(out, notes.data, notes.size);
    canonical(g, out, &b);
    free(b.data);
    free(notes.data);
}

/* A library's name from its DLL's: without `.dll`, a character an
 * identifier cannot have made `_`, and `_` before a leading digit. */
static char *library_name(const char *dll)
{
    size_t n = strlen(dll);
    if (n > 4 && (!strcmp(dll + n - 4, ".dll") || !strcmp(dll + n - 4, ".DLL")))
        n -= 4;
    char *out = malloc(n + 2), *at = out;
    if (!out)
        return NULL;
    if (!n || nmf_ascii_digit(dll[0]))
        *at++ = '_';
    for (size_t i = 0; i < n; i++)
        *at++ = nmf_ascii_alnum(dll[i]) ? dll[i] : '_';
    *at = '\0';
    return out;
}

/* The DLLs in the order the export first names them, each with its
 * library's name, which no other library has. */
static size_t dll_number(generating_t *g, const char *name)
{
    dll_t *d = &g->dlls[g->dll_count];
    *d = (dll_t){name, NULL};
    const void *there;
    if (!indexed(g, &g->dll_names, nmf_hash_string(name), d, &there))
        return 0;
    if (there != d)
        return (size_t)((const dll_t *)there - g->dlls);
    if (!(d->library = library_name(name))) {
        out_of_memory(g);
        return 0;
    }
    const char *const *library = (const char *const *)&d->library;
    if (!indexed(g, &g->library_names, nmf_hash_string(d->library), library, &there))
        return 0;
    if (there != library) {
        fail(g, NMF_INVALID_ARGUMENT, "two DLLs make a library of one name", d->library);
        free(d->library);
        return 0;
    }
    return g->dll_count++;
}

/* The blocks of both tables, each with its DLL, and whether another block
 * of its DLL has its name. */
static void read_blocks(generating_t *g, yyjson_val *tables[2], yyjson_val *layouts)
{
    for (size_t i = 0; i < sizeof(type_libraries) / sizeof(*type_libraries); i++) {
        const void *there;
        (void)indexed(g, &g->library_names, nmf_hash_string(type_libraries[i]), &type_libraries[i],
                      &there);
    }
    size_t n = yyjson_arr_size(tables[0]) + yyjson_arr_size(tables[1]);
    if (!g->failed && (!(g->blocks = calloc(n ? n : 1, sizeof(*g->blocks))) ||
                       !(g->dlls = calloc(n ? n : 1, sizeof(*g->dlls)))))
        out_of_memory(g);
    for (size_t t = 0; t < 2 && !g->failed; t++) {
        yyjson_val *x;
        yyjson_arr_iter it;
        yyjson_arr_iter_init(tables[t], &it);
        while (!g->failed && (x = yyjson_arr_iter_next(&it))) {
            block_t *b = &g->blocks[g->block_count];
            *b = (block_t){x, name_of(x), dll_number(g, text_of(x, "dll") ? text_of(x, "dll") : ""),
                           !name_of(x)[0]};
            const void *there;
            uint64_t hash = nmf_hash_done(nmf_hash_bytes(
                nmf_hash_bytes(NMF_HASH_SEED, &b->dll, sizeof(b->dll)), b->name, strlen(b->name)));
            if (g->failed || !indexed(g, &g->block_names, hash, b, &there))
                break;
            if (there != b)
                b->shared = ((block_t *)there)->shared = true;
            g->block_count++;
        }
    }
    size_t count = layouts ? yyjson_arr_size(layouts) : 0;
    if (!g->failed && count && !(g->layouts = calloc(count, sizeof(*g->layouts))))
        out_of_memory(g);
    yyjson_val *l;
    yyjson_arr_iter it;
    if (layouts)
        yyjson_arr_iter_init(layouts, &it);
    while (!g->failed && layouts && (l = yyjson_arr_iter_next(&it))) {
        layout_t *entry = &g->layouts[g->layout_count++];
        *entry = (layout_t){guid_of(yyjson_obj_get(l, "guid")), yyjson_obj_get(l, "locals")};
        const void *there;
        (void)indexed(g, &g->layout_guids, nmf_hash_guid(entry->block), entry, &there);
    }
}

static void write_block_libraries(generating_t *g)
{
    /* The blocks of each DLL in the export's order, by counting. */
    size_t *start = calloc(g->dll_count + 1, sizeof(*start)),
           *order = calloc(g->block_count ? g->block_count : 1, sizeof(*order));
    if (!start || !order)
        out_of_memory(g);
    for (size_t i = 0; !g->failed && i < g->block_count; i++)
        start[g->blocks[i].dll + 1]++;
    for (size_t d = 0; !g->failed && d < g->dll_count; d++)
        start[d + 1] += start[d];
    for (size_t i = 0; !g->failed && i < g->block_count; i++)
        order[start[g->blocks[i].dll]++] = i;
    for (size_t d = 0, first = 0; !g->failed && d < g->dll_count; first = start[d++]) {
        nmf_buffer_t b = {0}, text = {0};
        nmf_printf(&b, "%s// The building blocks of %s.\n", header, g->dlls[d].name);
        nmf_printf(&text, "import types as T;\n");
        canonical(g, &b, &text);
        for (size_t i = first; !g->failed && i < start[d]; i++) {
            const block_t *block = &g->blocks[order[i]];
            yyjson_val *untyped = untyped_slot(g, block->x);
            if (!untyped) {
                block_declaration(g, &b, block);
                continue;
            }
            nmf_guid_t id = guid_of(yyjson_obj_get(block->x, "guid")),
                       type = guid_of(yyjson_obj_get(untyped, "type_guid"));
            nmf_printf(&b,
                       "\n// Not declared: %s (%08X-%08X): the export has no type %08X-%08X, "
                       "the type of its slot '%s'.\n",
                       block->name, id.d1, id.d2, type.d1, type.d2, name_of(untyped));
        }
        free(text.data);
        add_library(g, g->dlls[d].library, &b);
        free(b.data);
    }
    free(start);
    free(order);
}

/* ---- Operations -------------------------------------------------------- */

/* A function the export lists: the operation it is registered for, its
 * types, and its place in the list. */
typedef struct function {
    nmf_guid_t operation, result, input1, input2;
    size_t at;
} function_t;

static int guid_order(nmf_guid_t a, nmf_guid_t b)
{
    return a.d1 != b.d1 ? (a.d1 < b.d1 ? -1 : 1) : a.d2 != b.d2 ? (a.d2 < b.d2 ? -1 : 1) : 0;
}
static int function_order(const void *a, const void *b)
{
    const function_t *x = a, *y = b;
    int by = guid_order(x->operation, y->operation);
    return by ? by : (x->at > y->at) - (x->at < y->at);
}

/* A function's type, written as a library names it; false for a type no
 * library declares. An input of type None is one the function does not
 * take. */
static bool function_type(nmf_buffer_t *b, const generating_t *g, nmf_guid_t guid)
{
    const type_t *t = type_of_guid(g, guid);
    if (!t || !t->written)
        return false;
    type_reference(b, t, true);
    return true;
}
static bool taken(nmf_guid_t input)
{
    return (input.d1 || input.d2) && !nmf_guid_equal(input, NMF_GUID_NONE);
}

/* One operation: its functions as the export lists them, each set of types
 * once (a second registration replaces the first); a function whose types
 * are not all declared is noted instead. */
static void operation_declaration(nmf_buffer_t *b, nmf_buffer_t *notes, const generating_t *g,
                                  yyjson_val *x, const function_t *functions, size_t count)
{
    const char *called = name_of(x);
    nmf_guid_t id = guid_of(yyjson_obj_get(x, "guid"));
    nmf_printf(b, "@[guid: ");
    guid(b, id);
    nmf_printf(b, "] " PUBLIC_EXTERN "operation ");
    name(b, called);
    nmf_printf(b, " {\n");
    for (size_t i = 0; i < count; i++) {
        const function_t *f = &functions[i];
        bool again = false;
        for (size_t j = 0; j < i && !again; j++)
            again = nmf_guid_equal(functions[j].result, f->result) &&
                    nmf_guid_equal(functions[j].input1, f->input1) &&
                    nmf_guid_equal(functions[j].input2, f->input2);
        if (again)
            continue;
        size_t start = b->size;
        nmf_printf(b, "(");
        bool typed = !taken(f->input1) || function_type(b, g, f->input1);
        if (typed && taken(f->input2)) {
            nmf_printf(b, ", ");
            typed = function_type(b, g, f->input2);
        }
        nmf_printf(b, ") -> ");
        typed = typed && function_type(b, g, f->result);
        nmf_printf(b, ";\n");
        if (!typed) {
            b->size = start;
            nmf_printf(notes, "// Not declared: a function of '%s' (%08X-%08X -> %08X-%08X, "
                              "%08X-%08X): a type of it is not declared.\n",
                       called, f->input1.d1, f->input1.d2, f->result.d1, f->result.d2, f->input2.d1,
                       f->input2.d2);
        }
    }
    nmf_printf(b, "}\n");
}

/* The operations, each with the functions the plug-ins register for it,
 * in one library. */
static void write_operation_library(generating_t *g, yyjson_val *operations, yyjson_val *listed)
{
    size_t n = yyjson_arr_size(listed);
    function_t *functions = calloc(n ? n : 1, sizeof(*functions));
    if (!functions) {
        out_of_memory(g);
        return;
    }
    yyjson_val *f;
    yyjson_arr_iter it;
    yyjson_arr_iter_init(listed, &it);
    for (size_t i = 0; (f = yyjson_arr_iter_next(&it)); i++)
        functions[i] = (function_t){text_guid(yyjson_obj_get(f, "operation_guid")),
                                    text_guid(yyjson_obj_get(f, "result_guid")),
                                    text_guid(yyjson_obj_get(f, "input1_guid")),
                                    text_guid(yyjson_obj_get(f, "input2_guid")), i};
    qsort(functions, n, sizeof(*functions), function_order);
    nmf_buffer_t b = {0}, text = {0}, notes = {0};
    nmf_printf(&b, "%s// The original's parameter operations, each with the functions its "
                   "plug-ins register.\n",
               header);
    nmf_printf(&text, "import types as T;\n");
    canonical(g, &b, &text);
    yyjson_val *x;
    yyjson_arr_iter_init(operations, &it);
    while (!g->failed && (x = yyjson_arr_iter_next(&it))) {
        /* Its functions: a range of the sorted list, found by halving. */
        function_t key = {.operation = guid_of(yyjson_obj_get(x, "guid"))};
        size_t low = 0, high = n;
        while (low < high) {
            size_t middle = low + (high - low) / 2;
            if (guid_order(functions[middle].operation, key.operation) < 0)
                low = middle + 1;
            else
                high = middle;
        }
        size_t end = low;
        while (end < n && nmf_guid_equal(functions[end].operation, key.operation))
            functions[end++].at = SIZE_MAX; /* Declared with its operation. */
        notes.size = 0;
        operation_declaration(&text, &notes, g, x, functions + low, end - low);
        nmf_append(&b, notes.data, notes.size);
        canonical(g, &b, &text);
    }
    for (size_t i = 0; i < n; i++)
        if (functions[i].at != SIZE_MAX)
            nmf_printf(&b, "// Not declared: a function of the operation %08X-%08X, which the "
                           "export does not list.\n",
                       functions[i].operation.d1, functions[i].operation.d2);
    if (b.failed || notes.failed)
        out_of_memory(g);
    add_library(g, "operations", &b);
    free(b.data);
    free(text.data);
    free(notes.data);
    free(functions);
}

/* ---- The set and the entry points -------------------------------------- */

size_t nmf_library_set_count(const nmf_library_set_t *set)
{
    return set ? set->count : 0;
}

const nmf_library_text_t *nmf_library_set_item(const nmf_library_set_t *set, size_t index)
{
    return set && index < set->count ? &set->items[index] : NULL;
}

void nmf_library_set_destroy(nmf_library_set_t *set)
{
    if (!set)
        return;
    for (size_t i = 0; i < set->count; i++) {
        if (set->items[i].text != set->items[i].name + strlen(set->items[i].name))
            free((char *)set->items[i].text);
        free((char *)set->items[i].name);
    }
    free(set->items);
    free(set);
}

static void release(generating_t *g)
{
    for (size_t i = 0; i < sizeof(g->docs) / sizeof(*g->docs); i++)
        yyjson_doc_free(g->docs[i]);
    for (size_t i = 0; i < g->type_count; i++)
        free(g->types[i].name);
    for (size_t i = 0; i < g->dll_count; i++)
        free(g->dlls[i].library);
    nmf_set_t *sets[] = {&g->type_guids,  &g->type_names, &g->classes,      &g->layout_guids,
                         &g->block_names, &g->dll_names,  &g->library_names};
    for (size_t i = 0; i < sizeof(sets) / sizeof(*sets); i++)
        nmf_set_release(sets[i]);
    free(g->types);
    free(g->blocks);
    free(g->dlls);
    free(g->layouts);
}

nmf_status_t nmf_export_generate(const nmf_export_t *original, nmf_library_set_t **out,
                                 nmf_diagnostic_t *diagnostic)
{
    generating_t g = {.d = diagnostic,
                      .type_guids = {.same = same_type_guid},
                      .type_names = {.same = same_type_name},
                      .classes = {.same = same_type_class},
                      .layout_guids = {.same = same_layout},
                      .block_names = {.same = same_block_name},
                      .dll_names = {.same = same_dll},
                      .library_names = {.same = same_library}};
    nmf_diagnostic_release(diagnostic);
    if (out)
        *out = NULL;
    if (!original || !out)
        return nmf_core_error(g.d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_LIBRARY: expected an export and an output");
    if (!(g.set = calloc(1, sizeof(*g.set))))
        return nmf_core_error(g.d, NMF_OUT_OF_MEMORY, "E_FLOW_LIBRARY: allocation failed");
    yyjson_val *types = array_of(&g, 0, &original->types, true);
    yyjson_val *tables[2] = {array_of(&g, 1, &original->blocks, true),
                             array_of(&g, 2, &original->extra_blocks, false)};
    yyjson_val *layouts = array_of(&g, 3, &original->layouts, false);
    yyjson_val *operations = array_of(&g, 4, &original->operations, false);
    yyjson_val *functions = NULL;
    if (original->functions.text && original->functions.size) {
        g.docs[5] = yyjson_read(original->functions.text, original->functions.size, 0);
        functions = yyjson_obj_get(yyjson_doc_get_root(g.docs[5]), "functions");
        if (!yyjson_is_arr(functions))
            fail(&g, NMF_INVALID_ARGUMENT, "the export's operation functions are no list", NULL);
    }
    if (!g.failed)
        read_types(&g, types);
    if (!g.failed)
        write_type_libraries(&g);
    if (!g.failed)
        index_classes(&g);
    if (!g.failed)
        read_blocks(&g, tables, layouts);
    if (!g.failed)
        write_block_libraries(&g);
    if (!g.failed && operations)
        write_operation_library(&g, operations, functions);
    release(&g);
    if (g.failed) {
        nmf_library_set_destroy(g.set);
        return g.failed;
    }
    *out = g.set;
    return NMF_OK;
}

nmf_status_t nmf_export_generate_directory(const char *directory, nmf_library_set_t **out,
                                           nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if (out)
        *out = NULL;
    if (!directory || !out)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_LIBRARY: expected a directory and an output");
    static const struct {
        const char *file;
        bool needed;
    } tables[6] = {{"virtools_parameter_types.json", true},
                   {"virtools_building_blocks.json", true},
                   {"virtools_building_blocks_ext.json", false},
                   {"virtools_building_block_layouts.json", false},
                   {"virtools_operation_types.json", false},
                   {"virtools_operation_functions.json", false}};
    nmf_buffer_t texts[6] = {{0}};
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < 6 && status == NMF_OK; i++) {
        nmf_buffer_t path = {0};
        nmf_printf(&path, "%s/%s", directory, tables[i].file);
        status = path.failed ? NMF_OUT_OF_MEMORY : nmf_file_read(path.data, SIZE_MAX - 1, &texts[i]);
        if (status == NMF_SOURCE_UNAVAILABLE && !tables[i].needed)
            status = NMF_OK;
        if (status != NMF_OK)
            nmf_core_error(d, status, "E_FLOW_LIBRARY: cannot read %s", path.data ? path.data : tables[i].file);
        free(path.data);
    }
    if (status == NMF_OK) {
        const nmf_export_t original = {{tables[0].file, texts[0].data, texts[0].size},
                                       {tables[1].file, texts[1].data, texts[1].size},
                                       {tables[2].file, texts[2].data, texts[2].size},
                                       {tables[3].file, texts[3].data, texts[3].size},
                                       {tables[4].file, texts[4].data, texts[4].size},
                                       {tables[5].file, texts[5].data, texts[5].size}};
        status = nmf_export_generate(&original, out, d);
    }
    for (size_t i = 0; i < 6; i++)
        free(texts[i].data);
    return status;
}
