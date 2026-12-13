/* Whether a host's prototype is the one an extern block declares. */
#include "contract.h"

#include "catalog.h"
#include "contract_type.h"
#include "values.h"

#include <stdlib.h>
#include <string.h>

/* The class a prototype's owner has to be of; none given is any behavioral
 * object. */
static int class_of(const nmf_prototype_t *p)
{
    return p->compatible_class ? p->compatible_class : NMF_CLASS_BEHAVIORAL_OBJECT;
}
/* How a class is written: the parameter type that refers to its objects. */
static const char *class_name(const nmf_catalog_t *c, int class_id)
{
    nmf_guid_t type;
    const char *name = c->class_type(c->user, class_id, &type) ? c->type_name(c->user, type) : NULL;
    return name ? name : "(unnamed)";
}
static const char *type_name(const nmf_catalog_t *c, nmf_guid_t type)
{
    const char *name = c->type_name(c->user, type);
    return name ? name : "(unnamed)";
}

/* Whether a slot has a default of its own. A catalog writes "" for a
 * parameter declared without one, which keeps the type's own default. */
static bool has_default(const nmf_slot_t *s)
{
    return s->literal || (s->value && s->value[0]);
}

/* Two defaults are the same value when the host keeps them the same way. */
static bool same_value(const nmf_catalog_t *c, nmf_guid_t type, const nmf_slot_t *a,
                       const nmf_slot_t *b)
{
    bool has_a = has_default(a), has_b = has_default(b);
    if (!has_a || !has_b)
        return has_a == has_b;
    return nmf_value_same(c, type, a->literal, a->literal ? NULL : a->value, b->literal,
                          b->literal ? NULL : b->value);
}

/* The pulse ports of one kind. */
static bool pulses_differ(nmf_buffer_t *why, const char *kind, const char *const *a, size_t na,
                          const char *const *b, size_t nb)
{
    if (na != nb) {
        nmf_printf(why, "its %s pulses: %zu declared, the host's has %zu", kind, na, nb);
        return true;
    }
    for (size_t i = 0; i < na; i++)
        if (strcmp(a[i], b[i])) {
            nmf_printf(why, "%s pulse %zu: declared '%s', the host's is '%s'", kind, i, a[i], b[i]);
            return true;
        }
    return false;
}

/* The parameters, locals or settings of a prototype. */
static bool slots_differ(nmf_buffer_t *why, const nmf_catalog_t *c, const char *kind,
                         const nmf_slot_t *a, size_t na, const nmf_slot_t *b, size_t nb,
                         nmf_port_kind_t lane, nmf_ast_items_t bound)
{
    if (na != nb) {
        nmf_printf(why, "its %s slots: %zu declared, the host's has %zu", kind, na, nb);
        return true;
    }
    for (size_t i = 0, next = 0; i < na; i++) {
        bool overridden = false;
        while (next < bound.count) {
            const nmf_ast_item_t *slot = bound.data[next++];
            if (slot->as.port.pulse || slot->as.port.lane != lane)
                continue;
            overridden = slot->as.port.overridden;
            break;
        }
        if (strcmp(a[i].name, b[i].name))
            nmf_printf(why, "%s slot %zu: declared '%s', the host's is '%s'", kind, i, a[i].name,
                       b[i].name);
        else if (!nmf_guid_equal(a[i].type, b[i].type))
            nmf_printf(why, "the type of %s slot '%s': declared %s, the host's is %s", kind,
                       a[i].name, type_name(c, a[i].type), type_name(c, b[i].type));
        else if (!overridden && !same_value(c, a[i].type, &a[i], &b[i]))
            nmf_printf(why, "the default of %s slot '%s'%s", kind, a[i].name,
                       !has_default(&a[i])   ? ": declared none, the host's has one"
                       : !has_default(&b[i]) ? ": declared one, the host's has none"
                                             : "");
        else
            continue;
        return true;
    }
    return false;
}

/* The first part in which a declared prototype and the host's differ. */
bool nmf_contract_same_prototype(const nmf_catalog_t *c, const nmf_prototype_t *a,
                                 const nmf_prototype_t *b, nmf_ast_items_t bound,
                                 nmf_buffer_t *why)
{
    if (!nmf_guid_equal(a->guid, b->guid))
        nmf_printf(why, "the host's prototype of this name has guid %08X-%08X", b->guid.d1,
                   b->guid.d2);
    else if (strcmp(a->name, b->name))
        nmf_printf(why, "its name: declared '%s', the host's is '%s'", a->name, b->name);
    else if (a->version != b->version)
        nmf_printf(why, "its version: declared 0x%08X, the host's is 0x%08X", a->version,
                   b->version);
    else if (a->flags != b->flags)
        nmf_printf(why, "its behavior flags: declared 0x%08X, the host's are 0x%08X", a->flags,
                   b->flags);
    else if (class_of(a) != class_of(b))
        nmf_printf(why, "its compatible class: declared %s, the host's is %s",
                   class_name(c, class_of(a)), class_name(c, class_of(b)));
    else if (!pulses_differ(why, "input", a->inputs, a->input_count, b->inputs, b->input_count) &&
             !pulses_differ(why, "output", a->outputs, a->output_count, b->outputs,
                            b->output_count) &&
             !slots_differ(why, c, "pin", a->input_parameters, a->input_parameter_count,
                           b->input_parameters, b->input_parameter_count, NMF_PORT_IN, bound) &&
             !slots_differ(why, c, "pout", a->output_parameters, a->output_parameter_count,
                           b->output_parameters, b->output_parameter_count, NMF_PORT_OUT, bound) &&
             !slots_differ(why, c, "local", a->locals, a->local_count, b->locals, b->local_count,
                           NMF_PORT_LOCAL, bound) &&
             !slots_differ(why, c, "setting", a->settings, a->setting_count, b->settings,
                           b->setting_count, NMF_PORT_SETTING, bound)) {
        /* Locals and settings are one list on the host: their order is part of it. */
        for (size_t i = 0; i < a->local_count + a->setting_count; i++)
            if (a->setting_order[i] != b->setting_order[i]) {
                nmf_printf(why, "the order of its locals and settings at %zu", i);
                return false;
            }
        return true;
    }
    return false;
}

/* The declared types a block's slots and class name are the host's of their
 * guids. */
static bool types_differ(const nmf_catalog_t *c, const nmf_block_t *block,
                         const nmf_block_info_t *info, nmf_buffer_t *why)
{
    static const char *const kinds[] = {"", "", "pin", "pout", "local"};
    for (size_t kind = NMF_SLOT_IN; kind < NMF_SLOT_KINDS; kind++)
        for (size_t i = 0; i < info->slots[kind]; i++) {
            nmf_block_slot_t s;
            nmf_block_slot(block, (nmf_slot_kind_t)kind, i, &s);
            nmf_buffer_t difference = {0};
            if (s.declared && !nmf_contract_type(c, s.declared, why ? &difference : NULL)) {
                nmf_printf(why, "the type of %s slot '%s', '%s': %s",
                           s.setting ? "setting" : kinds[kind], s.name, s.type,
                           difference.data ? difference.data : "does not match the host's");
                free(difference.data);
                return true;
            }
        }
    if (info->compatible_declared) {
        nmf_buffer_t difference = {0};
        if (!nmf_contract_type(c, info->compatible_declared, why ? &difference : NULL)) {
            nmf_printf(why, "its compatible class, '%s': %s", info->compatible_class,
                       difference.data ? difference.data : "does not match the host's");
            free(difference.data);
            return true;
        }
    }
    return false;
}

const nmf_prototype_t *nmf_contract_find(nmf_prototypes_t *host, nmf_guid_t guid, const char *name)
{
    return nmf_prototypes_can_lookup(host) ? nmf_prototypes_lookup(host, guid)
                                           : nmf_prototypes_find(host, name);
}

const nmf_prototype_t *nmf_contract_prototype(nmf_prototypes_t *host, const nmf_block_t *block,
                                              nmf_ast_items_t bound, nmf_buffer_t *why)
{
    nmf_block_info_t info;
    nmf_block_describe(block, &info);
    if (types_differ(&host->catalog, block, &info, why))
        return NULL;
    nmf_build_catalog_t *own = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_build_catalog_blocks(&block, 1, &host->catalog, &own,
                                                   why ? &d : NULL);
    if (status != NMF_OK) {
        nmf_printf(why, "%s", d.detail ? d.detail : nmf_status_name(status));
        nmf_diagnostic_release(&d);
        return NULL;
    }
    nmf_prototypes_t declared;
    nmf_prototypes_init(&declared, nmf_build_catalog_table(own), NULL);
    const nmf_prototype_t *mine = nmf_prototypes_lookup(&declared, info.guid);
    /* A host that cannot name a prototype by its guid is asked by name. */
    const nmf_prototype_t *theirs = nmf_contract_find(host, info.guid,
                                                     info.host_name ? info.host_name : info.name);
    bool same = false;
    if (!mine || declared.failed || host->failed)
        nmf_printf(why, "it could not be read");
    else if (!theirs)
        nmf_printf(why, "the host has no prototype of guid %08X-%08X", info.guid.d1, info.guid.d2);
    else
        same = nmf_contract_same_prototype(&host->catalog, mine, theirs, bound, why);
    nmf_prototypes_release(&declared);
    nmf_build_catalog_destroy(own);
    return same ? theirs : NULL;
}
