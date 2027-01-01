/* The synthesis libraries as synthesis uses them (library.h). */
#include "library.h"

#include "contract.h"
#include "contract_type.h"
#include "../synthesis/stamp.h"
#include "../model/set.h"

#include <stdlib.h>
#include <string.h>

struct nmf_build_library {
    nmf_program_t *program; /* NULL when they could not be read, */
    nmf_diagnostic_t read;  /* for this reason. */
    nmf_templates_t *templates; /* NULL once `shaped` when they are not as expected, */
    nmf_buffer_t shape;         /* for this reason. */
    bool shaped;
    nmf_arena_t arena;      /* The tables and their entries. */
    nmf_set_t blocks, types; /* named_t by name */
    nmf_set_t agreed;        /* agreed_t by declaration */
};

typedef struct named {
    const char *name;
    const void *item;
} named_t;

/* A block or type the host was found to have as declared. */
typedef struct agreed {
    const void *declared;
    const nmf_prototype_t *prototype; /* A block's. */
} agreed_t;

static bool same_name(const void *a, const void *b)
{
    return !strcmp(((const named_t *)a)->name, ((const named_t *)b)->name);
}
static bool same_declared(const void *a, const void *b)
{
    return ((const agreed_t *)a)->declared == ((const agreed_t *)b)->declared;
}

static bool index_named(nmf_build_library_t *l, nmf_set_t *set, const char *name,
                        const void *item)
{
    named_t *entry = nmf_arena_alloc(&l->arena, sizeof(*entry));
    if (!entry)
        return false;
    *entry = (named_t){name, item};
    return nmf_set_add(set, nmf_hash_string(name), entry) != NULL;
}

/* The libraries, read as the program of the native library, and the names
 * of what they declare for a host to have: the native library's own
 * templates are not among them. */
static bool index_program(nmf_build_library_t *l)
{
    const nmf_program_t *program = l->program;
    for (size_t i = 0; i < nmf_program_block_count(program); i++) {
        nmf_block_info_t info;
        nmf_block_describe(nmf_program_block(program, i), &info);
        if (info.external && !index_named(l, &l->blocks, info.name, nmf_program_block(program, i)))
            return false;
    }
    for (size_t i = 0; i < nmf_program_type_count(program); i++) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(nmf_program_type(program, i), &info);
        if (!index_named(l, &l->types, info.name, nmf_program_type(program, i)))
            return false;
    }
    return true;
}

static nmf_build_library_t *library(nmf_prototypes_t *p, nmf_buffer_t *why)
{
    nmf_build_library_t *l = p->library;
    if (!l && (l = p->library = calloc(1, sizeof(*l)))) {
        l->blocks = (nmf_set_t){.arena = &l->arena, .same = same_name};
        l->types = (nmf_set_t){.arena = &l->arena, .same = same_name};
        l->agreed = (nmf_set_t){.arena = &l->arena, .same = same_declared};
        l->read.status = nmf_templates_program(p->libraries, &l->program, why ? &l->read : NULL);
        if (l->program && !index_program(l)) {
            nmf_program_destroy(l->program);
            l->program = NULL;
            l->read.status = NMF_OUT_OF_MEMORY;
        }
    }
    if (why && (!l || !l->program))
        nmf_printf(why, "the synthesis libraries could not be read: %s",
                   l ? (l->read.detail ? l->read.detail : nmf_status_name(l->read.status))
                     : "allocation failed");
    return l && l->program ? l : NULL;
}

static const void *find(nmf_set_t *set, const char *name)
{
    const named_t key = {name, NULL};
    const named_t *found = nmf_set_find(set, nmf_hash_string(name), &key);
    return found ? found->item : NULL;
}

const nmf_block_t *nmf_build_library_find_block(nmf_prototypes_t *p, const char *name,
                                                nmf_buffer_t *why)
{
    nmf_build_library_t *l = library(p, why);
    const nmf_block_t *block = l ? find(&l->blocks, name) : NULL;
    if (l && !block && why)
        nmf_printf(why, "the synthesis libraries have no block '%s'", name);
    return block;
}

const nmf_extern_type_t *nmf_build_library_find_type(nmf_prototypes_t *p, const char *name,
                                                     nmf_buffer_t *why)
{
    nmf_build_library_t *l = library(p, why);
    const nmf_extern_type_t *type = l ? find(&l->types, name) : NULL;
    if (l && !type && why)
        nmf_printf(why, "the synthesis libraries have no type '%s'", name);
    return type;
}

static const agreed_t *remembered(const nmf_build_library_t *l, const void *declared)
{
    const agreed_t key = {declared, NULL};
    return nmf_set_find(&l->agreed, nmf_hash_pointer(declared), &key);
}
/* Not remembering one only means asking again. */
static void remember(nmf_build_library_t *l, const void *declared, const nmf_prototype_t *prototype)
{
    agreed_t *entry = nmf_arena_alloc(&l->arena, sizeof(*entry));
    if (entry) {
        *entry = (agreed_t){declared, prototype};
        (void)nmf_set_add(&l->agreed, nmf_hash_pointer(declared), entry);
    }
}

const nmf_prototype_t *nmf_build_library_agree_block(nmf_prototypes_t *p, const char *name,
                                                     nmf_buffer_t *why)
{
    const nmf_block_t *declared = nmf_build_library_find_block(p, name, why);
    if (!declared)
        return NULL;
    const agreed_t *known = remembered(p->library, declared);
    if (known)
        return known->prototype;
    const nmf_prototype_t *found = nmf_contract_prototype(p, declared, (nmf_ast_items_t){0}, why);
    if (found)
        remember(p->library, declared, found);
    return found;
}

bool nmf_build_library_agree_type(nmf_prototypes_t *p, const nmf_extern_type_t *type,
                                  nmf_buffer_t *why)
{
    nmf_build_library_t *l = library(p, why);
    if (!l)
        return false;
    if (remembered(l, type))
        return true;
    bool same = nmf_contract_type(&p->catalog, type, why);
    if (same)
        remember(l, type, NULL);
    return same;
}

const nmf_templates_t *nmf_build_library_templates(nmf_prototypes_t *p, nmf_buffer_t *why)
{
    nmf_build_library_t *l = library(p, why);
    if (!l)
        return NULL;
    if (!l->shaped) {
        l->templates = nmf_templates_create(nmf_program_ast(l->program), &l->shape);
        l->shaped = true;
    }
    if (!l->templates && why)
        nmf_printf(why, "%s", l->shape.data ? l->shape.data : "allocation failed");
    return l->templates;
}

void nmf_build_library_release(nmf_build_library_t *l)
{
    if (!l)
        return;
    nmf_templates_destroy(l->templates);
    free(l->shape.data);
    nmf_program_destroy(l->program);
    nmf_diagnostic_release(&l->read);
    nmf_arena_release(&l->arena);
    free(l);
}
