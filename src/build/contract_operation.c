/* Whether a host's parameter operation is the one an extern operation
 * declares. */
#include "contract_operation.h"

#include "prototypes.h"

#include "../model/parameter_types.h"
#include "../model/set.h"

#include <stdlib.h>
#include <string.h>

static bool same_function(const void *a, const void *b)
{
    const nmf_operation_function_t *x = a, *y = b;
    return nmf_guid_equal(x->result, y->result) && nmf_guid_equal(x->input1, y->input1) &&
           nmf_guid_equal(x->input2, y->input2);
}
static uint64_t hash_function(const nmf_operation_function_t *f)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, f, sizeof(*f)));
}

/* A function as a declaration writes it: its inputs' types and its
 * result's, each by the language's word, as the host names it or by its
 * guid. */
static void type_words(nmf_buffer_t *why, const nmf_catalog_t *c, nmf_guid_t g)
{
    const nmf_word_t *word = nmf_word_of_guid(g);
    const char *name = word ? word->word : c->type_name ? c->type_name(c->user, g) : NULL;
    if (name)
        nmf_printf(why, "%s", name);
    else
        nmf_printf(why, "%08X-%08X", g.d1, g.d2);
}
static void function_words(nmf_buffer_t *why, const nmf_catalog_t *c,
                           const nmf_operation_function_t *f, nmf_guid_t none)
{
    nmf_printf(why, "(");
    if (!nmf_guid_equal(f->input1, none))
        type_words(why, c, f->input1);
    if (!nmf_guid_equal(f->input2, none)) {
        nmf_printf(why, ", ");
        type_words(why, c, f->input2);
    }
    nmf_printf(why, ") -> ");
    type_words(why, c, f->result);
}

bool nmf_contract_operation_function(const nmf_catalog_t *host, nmf_guid_t guid,
                                     const nmf_operation_function_t *wanted, nmf_buffer_t *why)
{
    size_t count = 0;
    if (nmf_catalog_operation(host, guid, &count)) {
        for (size_t i = 0; i < count; i++) {
            nmf_operation_function_t f;
            if (nmf_catalog_operation_function(host, guid, i, &f) && same_function(&f, wanted))
                return true;
        }
    }
    if (why) {
        nmf_printf(why, "requires the exact host signature %08X-%08X ", guid.d1, guid.d2);
        function_words(why, host, wanted, NMF_GUID_NONE);
    }
    return false;
}

bool nmf_contract_operation(const nmf_catalog_t *host, const nmf_extern_operation_t *operation,
                            nmf_buffer_t *why)
{
    const nmf_guid_t none = NMF_GUID_NONE;
    nmf_extern_operation_info_t mine;
    nmf_extern_operation_describe(operation, &mine);
    size_t count = 0;
    const char *name = nmf_catalog_operation(host, mine.guid, &count);
    if (!name) {
        nmf_printf(why, "the host has no operation of guid %08X-%08X", mine.guid.d1, mine.guid.d2);
        return false;
    }
    if (strcmp(name, mine.name)) {
        nmf_printf(why, "its name: declared '%s', the host's is '%s'", mine.name, name);
        return false;
    }
    /* The host's functions by their types, then each declared one among them. */
    nmf_operation_function_t *theirs = calloc(count ? count : 1, sizeof(*theirs));
    nmf_set_t listed = {.same = same_function};
    if (!theirs) {
        nmf_printf(why, "allocation failed while checking functions");
        return false;
    }
    size_t kept = 0;
    bool same = true;
    for (size_t i = 0; i < count; i++) {
        if (!nmf_catalog_operation_function(host, mine.guid, i, &theirs[kept])) {
            nmf_printf(why, "the host does not list its function %zu", i);
            same = false;
            break;
        }
        const void *there = nmf_set_add(&listed, hash_function(&theirs[kept]), &theirs[kept]);
        if (!there) {
            nmf_printf(why, "allocation failed while checking functions");
            same = false;
            break;
        }
        if (there == &theirs[kept])
            kept++;
    }
    if (same && kept != mine.functions) {
        nmf_printf(why, "its functions: %zu declared, the host's has %zu", mine.functions, kept);
        same = false;
    }
    for (size_t i = 0; same && i < mine.functions; i++) {
        nmf_operation_function_t f;
        nmf_extern_operation_function(operation, i, &f);
        if (!nmf_set_find(&listed, hash_function(&f), &f)) {
            nmf_printf(why, "the function ");
            function_words(why, host, &f, none);
            nmf_printf(why, ": the host has none of those types");
            same = false;
        }
    }
    nmf_set_release(&listed);
    free(theirs);
    return same;
}

/* As in nmf_extern_operation_finds, a registered tuple may take a base
 * type in each position and may take the inputs in the opposite order. */
static bool accepts_type(const nmf_catalog_t *host, nmf_guid_t actual, nmf_guid_t registered)
{
    /* Follow the registered bases without imposing a second inheritance
     * depth limit. A slow cursor detects a cyclic host type hierarchy. */
    nmf_guid_t slow = actual;
    bool advance = false;
    while (!nmf_guid_equal(actual, registered)) {
        nmf_type_info_t info;
        if (!host->type_info || !host->type_info(host->user, actual, &info) ||
            (!info.derived_from.d1 && !info.derived_from.d2))
            return false;
        actual = info.derived_from;
        if (advance) {
            if (!host->type_info(host->user, slow, &info))
                return false;
            slow = info.derived_from;
        }
        advance = !advance;
        if (nmf_guid_equal(actual, slow))
            return false;
    }
    return true;
}

bool nmf_contract_operation_resolves(const nmf_catalog_t *host, nmf_guid_t guid,
                                     const nmf_operation_function_t *f)
{
    size_t count = 0;
    if (!nmf_catalog_operation(host, guid, &count))
        return false;
    for (size_t i = 0; i < count; i++) {
        nmf_operation_function_t r;
        if (!nmf_catalog_operation_function(host, guid, i, &r) ||
            !accepts_type(host, f->result, r.result))
            continue;
        if ((accepts_type(host, f->input1, r.input1) && accepts_type(host, f->input2, r.input2)) ||
            (!nmf_guid_equal(f->input1, NMF_GUID_NONE) && !nmf_guid_equal(f->input2, NMF_GUID_NONE) &&
             accepts_type(host, f->input2, r.input1) && accepts_type(host, f->input1, r.input2)))
            return true;
    }
    return false;
}
