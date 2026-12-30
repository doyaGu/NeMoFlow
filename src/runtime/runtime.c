/* Execution layer for registered defined identity blocks (nmf::runtime). */
#include "nmf/runtime.h"

#include "../behavior/model.h"
#include "../behavior/runtime.h"
#include "../language/block.h"
#include "../language/frontend.h"
#include "../model/angle.h"
#include "../model/number.h"
#include "../model/behavior_flags.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"
#include "../model/set.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct runtime_message {
    const char *name, *entity, *target;
    size_t *reactions;
    size_t reaction_count;
} runtime_message_t;

struct nmf_runtime_block {
    nmf_block_info_t info;
    nmf_runtime_slot_t *slots[NMF_SLOT_KINDS];
    const nmf_behavior_t *behavior;
    nmf_behavior_t *owned;
    nmf_steps_t *steps;
    nmf_runtime_parameter_t *parameters;
    size_t parameter_count;
    runtime_message_t *messages;
    size_t message_count;
    size_t peer_output_count;
};

struct nmf_runtime_library {
    nmf_sources_t sources; /* Backed by the elaborated AST and checked behaviors. */
    nmf_ast_t *tree;
    nmf_arena_t arena;     /* Formatted host default strings and runtime tables. */
    nmf_runtime_block_t *blocks;
    size_t count;
    nmf_set_t by_guid;     /* GUID -> const nmf_runtime_block_t * */
};

struct nmf_runtime_instance {
    const nmf_runtime_block_t *block;
    nmf_interpreter_t *in;
    uint32_t inputs, outputs;
    bool visited, fault, bound;
    nmf_runtime_identity_t *resources;
    uint64_t stable_lifetime;
};

/* ---- Formatting host catalog default text ------------------------------ */

static const char *copy_string(nmf_arena_t *arena, const char *text, size_t size)
{
    nmf_text_t kept = nmf_arena_text(arena, text, size);
    return kept.data;
}

static const char *format_buffer(nmf_arena_t *arena, const nmf_buffer_t *b)
{
    if (b->failed)
        return NULL;
    return copy_string(arena, b->data ? b->data : "", b->size);
}

static const nmf_ast_value_t *literal_value(const nmf_ast_expr_t *e, nmf_value_kind_t kind)
{
    return e && e->kind == NMF_EXPR_VALUE && e->as.value && e->as.value->kind == kind ? e->as.value
                                                                                      : NULL;
}

static bool literal_number(const nmf_ast_expr_t *e, double *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE || !e->as.value)
        return false;
    switch (e->as.value->kind) {
    case NMF_VALUE_UNSIGNED:
        *out = (double)e->as.value->as.unsigned_integer;
        return true;
    case NMF_VALUE_SIGNED:
        *out = (double)e->as.value->as.signed_integer;
        return true;
    case NMF_VALUE_REAL:
        *out = e->as.value->as.real;
        return true;
    default:
        return false;
    }
}

static const nmf_ast_arguments_t *call_arguments(const nmf_ast_expr_t *e)
{
    if (!e || e->kind != NMF_EXPR_PATH || !e->as.path.count)
        return NULL;
    const nmf_ast_postfix_t *last = &e->as.path.postfix[e->as.path.count - 1];
    return last->kind == NMF_POSTFIX_CALL ? &last->as.call : NULL;
}

/* Convert a static NeMoFlow default expression to the original Virtools
 * catalog text format expected by host prototype declarations and contract
 * checks (CK*StringFunc / nmf_value_encode). */
static const char *format_host_default(nmf_arena_t *arena, nmf_guid_t type_guid,
                                       const nmf_ast_expr_t *expr, const char *literal_fallback,
                                       bool *oom)
{
    if (!expr)
        return NULL;
    nmf_buffer_t buf = {0};
    char num[64];
    const nmf_ast_value_t *v;

    if (nmf_guid_equal(type_guid, NMF_GUID_BOOL)) {
        if ((v = literal_value(expr, NMF_VALUE_BOOL)))
            return v->as.boolean ? "TRUE" : "FALSE";
    } else if (nmf_guid_equal(type_guid, NMF_GUID_INT)) {
        if ((v = literal_value(expr, NMF_VALUE_UNSIGNED)) && v->as.unsigned_integer <= INT32_MAX) {
            snprintf(num, sizeof(num), "%d", (int)v->as.unsigned_integer);
            const char *s = copy_string(arena, num, strlen(num));
            if (!s)
                *oom = true;
            return s;
        }
        if ((v = literal_value(expr, NMF_VALUE_SIGNED)) && v->as.signed_integer >= INT32_MIN &&
            v->as.signed_integer <= INT32_MAX) {
            snprintf(num, sizeof(num), "%d", (int)v->as.signed_integer);
            const char *s = copy_string(arena, num, strlen(num));
            if (!s)
                *oom = true;
            return s;
        }
    } else if (nmf_guid_equal(type_guid, NMF_GUID_TIME)) {
        double ms = 0;
        if ((v = literal_value(expr, NMF_VALUE_TIME)))
            ms = (float)v->as.real;
        else if (literal_number(expr, &ms))
            ms = (float)ms;
        if (isfinite(ms) && ms >= 0.0 && ms <= (double)INT32_MAX && floor(ms) == ms) {
            int64_t total = (int64_t)ms;
            int64_t minutes = total / 60000;
            int64_t rem = total % 60000;
            int64_t seconds = rem / 1000;
            int64_t millis = rem % 1000;
            snprintf(num, sizeof(num), "%lldm %llds %lldms", (long long)minutes,
                     (long long)seconds, (long long)millis);
        } else
            nmf_snprintf_c(num, sizeof(num), "%.9g", (double)(float)ms);
        const char *s = copy_string(arena, num, strlen(num));
        if (!s)
            *oom = true;
        return s;
    } else if (nmf_guid_equal(type_guid, NMF_GUID_FLOAT)) {
        double x = 0;
        if (literal_number(expr, &x)) {
            nmf_snprintf_c(num, sizeof(num), "%.9g", (double)(float)x);
            const char *s = copy_string(arena, num, strlen(num));
            if (!s)
                *oom = true;
            return s;
        }
    } else if (nmf_guid_equal(type_guid, NMF_GUID_ANGLE)) {
        if ((v = literal_value(expr, NMF_VALUE_ANGLE))) {
            nmf_printf(&buf, "0:%.9g", nmf_original_degrees(nmf_angle_radians(v->as.real)));
            const char *s = format_buffer(arena, &buf);
            free(buf.data);
            if (!s)
                *oom = true;
            return s;
        }
    } else if (nmf_guid_equal(type_guid, NMF_GUID_STRING)) {
        if ((v = literal_value(expr, NMF_VALUE_STRING))) {
            const char *s = copy_string(arena, v->as.text.data, v->as.text.size);
            if (!s)
                *oom = true;
            return s;
        }
    } else if (nmf_guid_equal(type_guid, NMF_GUID_MESSAGE) ||
               nmf_guid_equal(type_guid, NMF_GUID_ATTRIBUTE)) {
        const nmf_ast_arguments_t *args = call_arguments(expr);
        if (args && args->count == 1 && !args->items[0].key &&
            (v = literal_value(args->items[0].value, NMF_VALUE_STRING))) {
            const char *s = copy_string(arena, v->as.text.data, v->as.text.size);
            if (!s)
                *oom = true;
            return s;
        }
    } else if (nmf_original_components(type_guid)) {
        const nmf_ast_arguments_t *args = call_arguments(expr);
        const bool angles = nmf_guid_equal(type_guid, NMF_GUID_EULER_ANGLES);
        if (args && args->count == nmf_original_components(type_guid)) {
            bool all_numbers = true;
            for (size_t i = 0; i < args->count; i++) {
                double x = 0;
                if (angles && !args->items[i].key && (v = literal_value(args->items[i].value, NMF_VALUE_ANGLE))) {
                    nmf_printf(&buf, "%s0:%.9g", i ? "," : "", nmf_original_degrees(nmf_angle_radians(v->as.real)));
                    continue;
                }
                if (args->items[i].key || !literal_number(args->items[i].value, &x)) {
                    all_numbers = false;
                    break;
                }
                nmf_snprintf_c(num, sizeof(num), "%s%.9g", i ? "," : "", (double)(float)x);
                nmf_append(&buf, num, strlen(num));
            }
            if (all_numbers) {
                const char *s = format_buffer(arena, &buf);
                free(buf.data);
                if (!s)
                    *oom = true;
                return s;
            }
            free(buf.data);
        }
    }

    return literal_fallback;
}

/* ---- Compilation helpers ----------------------------------------------- */

static bool same_block_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const nmf_runtime_block_t *)a)->info.guid,
                          ((const nmf_runtime_block_t *)b)->info.guid);
}

static bool same_subscription(const void *a, const void *b)
{
    const runtime_message_t *x = a, *y = b;
    const char *a_name = x->entity ? x->entity : x->target;
    const char *b_name = y->entity ? y->entity : y->target;
    return !strcmp(x->name, y->name) && (x->entity != NULL) == (y->entity != NULL) &&
           (a_name == b_name || (a_name && b_name && !strcmp(a_name, b_name)));
}

static bool build_slots(nmf_arena_t *arena, const nmf_block_t *src, nmf_runtime_block_t *dst)
{
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
        size_t count = src->info.slots[kind];
        if (!count)
            continue;
        dst->slots[kind] = nmf_arena_alloc(arena, count * sizeof(nmf_runtime_slot_t));
        if (!dst->slots[kind])
            return false;
        for (size_t i = 0; i < count; i++) {
            const nmf_block_slot_t *s = &src->slots[kind][i];
            nmf_guid_t guid = {0, 0};
            if (s->declared) {
                nmf_extern_type_info_t tinfo;
                nmf_extern_type_describe(s->declared, &tinfo);
                guid = tinfo.guid;
            } else if (s->type) {
                const nmf_word_t *word = nmf_word_of_name(s->type);
                if (word)
                    guid = word->guid;
            }
            bool oom = false;
            const char *def_text =
                format_host_default(arena, guid, src->defaults[kind][i], s->value, &oom);
            if (oom)
                return false;
            dst->slots[kind][i] = (nmf_runtime_slot_t){
                .name = s->name,
                .type = s->type,
                .type_guid = guid,
                .default_text = def_text,
                .setting = s->setting,
            };
        }
    }
    return true;
}

static bool find_slot_index(const nmf_runtime_block_t *block, nmf_slot_kind_t lane,
                            nmf_text_t name, size_t *out)
{
    size_t count = block->info.slots[lane];
    for (size_t i = 0; i < count; i++) {
        const char *slot_name = block->slots[lane][i].name;
        if (slot_name && strlen(slot_name) == name.size && !memcmp(slot_name, name.data, name.size)) {
            *out = i;
            return true;
        }
    }
    return false;
}

static bool build_parameters(nmf_arena_t *arena, const nmf_behavior_t *b, nmf_runtime_block_t *dst)
{
    dst->parameter_count = b->parameter_count;
    if (!b->parameter_count)
        return true;
    dst->parameters = nmf_arena_alloc(arena, b->parameter_count * sizeof(*dst->parameters));
    if (!dst->parameters)
        return false;
    for (size_t i = 0; i < b->parameter_count; i++) {
        const nmf_parameter_t *p = &b->parameters[i];
        if (p->source) /* A public slot with the same spelling cannot satisfy a borrowed path. */
            return false;
        nmf_slot_kind_t lane = p->lane == NMF_PORT_IN ? NMF_SLOT_IN
                               : p->lane == NMF_PORT_OUT ? NMF_SLOT_OUT : NMF_SLOT_LOCAL;
        size_t slot_index = 0;
        if (!find_slot_index(dst, lane, p->name, &slot_index))
            return false;
        dst->parameters[i] = (nmf_runtime_parameter_t){
            .name = p->name.data,
            .lane = lane,
            .slot_index = slot_index,
            .type = p->type,
            .default_word = p->initial,
        };
    }
    return true;
}

static bool build_messages(nmf_arena_t *arena, const nmf_behavior_t *b, nmf_runtime_block_t *dst)
{
    size_t max_reactions = 0;
    for (size_t i = 0; i < b->reaction_count; i++)
        if (b->reactions[i].trigger == NMF_TRIGGER_MESSAGE)
            max_reactions++;
    if (!max_reactions)
        return true;

    runtime_message_t *messages = nmf_arena_alloc(arena, max_reactions * sizeof(*messages));
    size_t *counts = calloc(max_reactions, sizeof(*counts));
    size_t *reaction_map = malloc(b->reaction_count * sizeof(*reaction_map));
    if (!messages || !counts || !reaction_map) {
        free(counts);
        free(reaction_map);
        return false;
    }

    nmf_set_t unique = {.same = same_subscription};
    size_t unique_count = 0;
    bool ok = true;
    for (size_t i = 0; ok && i < b->reaction_count; i++) {
        reaction_map[i] = SIZE_MAX;
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger != NMF_TRIGGER_MESSAGE)
            continue;
        messages[unique_count] = (runtime_message_t){
            .name = r->message.data,
            .entity = r->entity >= 0 ? b->entities[r->entity].object.data : NULL,
            .target = r->target.size ? r->target.data : NULL};
        const runtime_message_t *slot =
            nmf_set_add(&unique, nmf_hash_string(r->message.data), &messages[unique_count]);
        if (!slot) {
            ok = false;
            break;
        }
        size_t idx = (size_t)(slot - messages);
        if (idx == unique_count)
            unique_count++;
        counts[idx]++;
        reaction_map[i] = idx;
    }
    nmf_set_release(&unique);

    for (size_t m = 0; ok && m < unique_count; m++) {
        messages[m].reactions = nmf_arena_alloc(arena, counts[m] * sizeof(size_t));
        if (!messages[m].reactions)
            ok = false;
    }
    for (size_t i = 0; ok && i < b->reaction_count; i++) {
        size_t idx = reaction_map[i];
        if (idx != SIZE_MAX)
            messages[idx].reactions[messages[idx].reaction_count++] = i;
    }
    free(counts);
    free(reaction_map);
    if (!ok)
        return false;
    dst->messages = messages;
    dst->message_count = unique_count;
    return true;
}

static nmf_status_t compile_one(nmf_runtime_library_t *lib, const nmf_block_t *block,
                                nmf_ast_items_t body, nmf_runtime_block_t *out,
                                nmf_diagnostic_t *diagnostic)
{
    const nmf_source_t *source = nmf_sources_text(&lib->sources, block->declaration->unit);
    const nmf_source_t *fallback = &lib->sources.units[0].tree->source;
    nmf_diagnostics_t diagnostics = {.quiet = !diagnostic};
    nmf_behavior_t *model = nmf_behavior_check(body, nmf_ast_items_origin(body, source), &diagnostics);
    if (!model) {
        nmf_status_t status = nmf_diagnostics_report(&diagnostics, fallback, diagnostic);
        nmf_diagnostics_release(&diagnostics);
        return status;
    }
    if (!nmf_behavior_check_conflicts(model, nmf_ast_items_origin(body, source), &diagnostics)) {
        nmf_status_t status = nmf_diagnostics_report(&diagnostics, fallback, diagnostic);
        nmf_diagnostics_release(&diagnostics);
        nmf_behavior_destroy(model);
        return status;
    }
    nmf_diagnostics_release(&diagnostics);
    model->name = block->info.name;

    if (model->column_count || model->entity_count || model->instance_count) {
        nmf_behavior_destroy(model);
        return nmf_core_error(diagnostic, NMF_UNSUPPORTED,
                              "E_FLOW_RUNTIME: block '%s' references document objects or called "
                              "nodes, which a registered block cannot hold",
                              block->info.name);
    }

    nmf_steps_t *steps = NULL;
    nmf_status_t status = nmf_steps_build(model, &steps);
    if (status == NMF_OK)
        status = nmf_steps_fold(steps);
    if (status != NMF_OK) {
        nmf_steps_destroy(steps);
        nmf_behavior_destroy(model);
        return nmf_core_error(diagnostic, status,
                              "E_FLOW_RUNTIME: failed to build step form for block '%s'",
                              block->info.name);
    }

    out->info = block->info;
    out->behavior = model;
    out->owned = model;
    out->steps = steps;
    if (!build_slots(&lib->arena, block, out) || !build_parameters(&lib->arena, model, out) ||
        !build_messages(&lib->arena, model, out)) {
        nmf_steps_destroy(steps);
        nmf_behavior_destroy(model);
        *out = (nmf_runtime_block_t){0};
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_RUNTIME: allocation failed");
    }
    return NMF_OK;
}

nmf_status_t nmf_runtime_compile(const nmf_source_t *sources, size_t count,
                                 const nmf_libraries_t *libraries,
                                 nmf_runtime_library_t **out, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (out)
        *out = NULL;
    if (!out || !sources || !count)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "E_FLOW_RUNTIME: expected a source set and library output");

    nmf_runtime_library_t *lib = calloc(1, sizeof(*lib));
    if (!lib)
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_RUNTIME: allocation failed");
    lib->by_guid = (nmf_set_t){.same = same_block_guid};

    nmf_blocks_t blocks = {0};
    nmf_ast_items_t *bodies = NULL;
    nmf_status_t status = nmf_sources_load(sources, count, libraries, &lib->sources, diagnostic);
    if (status == NMF_OK) {
        nmf_diagnostics_t diagnostics = {.quiet = !diagnostic};
        lib->tree = nmf_elaborate_blocks(&lib->sources, &blocks, &bodies, &diagnostics);
        if (!lib->tree)
            status = nmf_diagnostics_report(&diagnostics, &lib->sources.units[0].tree->source,
                                            diagnostic);
        nmf_diagnostics_release(&diagnostics);
    }
    if (status == NMF_OK) {
        size_t eligible = 0;
        for (size_t i = 0; i < blocks.count; i++)
            eligible += nmf_block_is_pure_behavior(&blocks.items[i]);
        if (eligible) {
            lib->blocks = calloc(eligible, sizeof(*lib->blocks));
            if (!lib->blocks)
                status = nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY,
                                        "E_FLOW_RUNTIME: allocation failed");
        }
        for (size_t i = 0; status == NMF_OK && i < blocks.count; i++) {
            const nmf_block_t *block = &blocks.items[i];
            if (!nmf_block_is_pure_behavior(block))
                continue;
            status = compile_one(lib, block, bodies[i], &lib->blocks[lib->count], diagnostic);
            if (status != NMF_OK)
                break;
            if (!nmf_set_add(&lib->by_guid, nmf_hash_guid(block->info.guid),
                             &lib->blocks[lib->count])) {
                nmf_steps_destroy(lib->blocks[lib->count].steps);
                nmf_behavior_destroy(lib->blocks[lib->count].owned);
                status = nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY,
                                        "E_FLOW_RUNTIME: allocation failed");
                break;
            }
            lib->count++;
        }
    }

    if (status != NMF_OK) {
        nmf_runtime_library_destroy(lib);
        if (diagnostic) {
            if (status == NMF_OUT_OF_MEMORY && diagnostic->status == NMF_OK)
                nmf_core_error(diagnostic, status, "E_FLOW_RUNTIME: allocation failed");
            diagnostic->status = status;
        }
        return status;
    }
    *out = lib;
    return NMF_OK;
}

/* An already checked behavior can be the implementation of a host prototype
 * without making its document references part of a closed source block. */
static bool behavior_slots(nmf_arena_t *arena, nmf_runtime_block_t *block)
{
    const nmf_behavior_t *b = block->behavior;
    nmf_behavior_info_t info;
    nmf_behavior_describe(b, &info);
    memcpy(block->info.slots, info.slots, sizeof(info.slots));
    block->info.slots[NMF_SLOT_PULSE_IN] = b->input_count;
    block->info.slots[NMF_SLOT_PULSE_OUT] = b->output_count;
    for (size_t i = 0; i < b->register_count; ++i)
        block->peer_output_count += b->registers[i].feeds_peer;
    block->info.slots[NMF_SLOT_OUT] += block->peer_output_count;
    for (size_t k = 0; k < NMF_SLOT_KINDS; ++k) {
        size_t count = block->info.slots[k];
        if (!count)
            continue;
        nmf_runtime_slot_t *slots = nmf_arena_alloc(arena, count * sizeof(*slots));
        if (!slots)
            return false;
        block->slots[k] = slots;
        if (k == NMF_SLOT_OUT) {
            static const char *const types[] = {[NMF_TYPE_BOOL] = "bool", [NMF_TYPE_INT] = "int",
                                                 [NMF_TYPE_TIME] = "time", [NMF_TYPE_VEC3] = "vec3"};
            count -= block->peer_output_count;
            size_t next = count;
            for (size_t i = 0; i < b->register_count; ++i) {
                const nmf_register_t *reg = &b->registers[i];
                if (reg->feeds_peer) {
                    const char *type = types[reg->type];
                    slots[next++] = (nmf_runtime_slot_t){.name = reg->name.data, .type = type,
                                                         .type_guid = nmf_word_of_name(type)->guid};
                }
            }
        }
        for (size_t i = 0; i < count; ++i) {
            if (k == NMF_SLOT_PULSE_IN || k == NMF_SLOT_PULSE_OUT) {
                const nmf_pulse_t *pulse = k == NMF_SLOT_PULSE_IN ? b->inputs + i : b->outputs + i;
                slots[i] = (nmf_runtime_slot_t){.name = pulse->name.data};
            } else {
                nmf_block_slot_t slot;
                if (!nmf_behavior_slot(b, (nmf_slot_kind_t)k, i, &slot))
                    return false;
                const nmf_word_t *word = nmf_word_of_name(slot.type);
                if (!word)
                    return false;
                slots[i] = (nmf_runtime_slot_t){.name = slot.name, .type = slot.type,
                    .type_guid = word->guid, .setting = slot.setting};
            }
        }
    }
    if (!build_parameters(arena, b, block))
        return false;
    for (size_t i = 0; i < b->parameter_count; ++i) {
        const nmf_runtime_parameter_t *p = block->parameters + i;
        if (!b->parameters[i].literal)
            continue;
        nmf_runtime_slot_t *slot = &block->slots[p->lane][p->slot_index];
        nmf_ast_value_t v = {0};
        if (p->type == NMF_TYPE_BOOL) {
            v.kind = NMF_VALUE_BOOL;
            v.as.boolean = p->default_word != 0;
        } else if (p->type == NMF_TYPE_TIME) {
            v.kind = NMF_VALUE_TIME;
            v.as.real = nmf_word_float(p->default_word);
        } else {
            v.kind = NMF_VALUE_SIGNED;
            v.as.signed_integer = p->default_word;
        }
        nmf_ast_expr_t e = {.kind = NMF_EXPR_VALUE, .as.value = &v};
        bool oom = false;
        slot->default_text = format_host_default(arena, slot->type_guid, &e, NULL, &oom);
        if (oom)
            return false;
    }
    return true;
}

nmf_status_t nmf_runtime_compile_behavior(const nmf_behavior_t *b, const char *name,
                                          nmf_guid_t guid, uint32_t version,
                                          nmf_runtime_library_t **out, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (out)
        *out = NULL;
    if (!b || !name || !*name || (!guid.d1 && !guid.d2) || !out)
        return NMF_INVALID_ARGUMENT;
    if (b->input_count > 32 || b->output_count > 32)
        return nmf_core_error(diagnostic, NMF_UNSUPPORTED, "E_FLOW_RUNTIME: pulse masks exceed 32 bits");
    nmf_diagnostics_t diagnostics = {.quiet = !diagnostic};
    bool ok = nmf_behavior_check_conflicts(b, b->source, &diagnostics);
    nmf_status_t status = ok ? NMF_OK : nmf_diagnostics_report(&diagnostics, b->source, diagnostic);
    nmf_diagnostics_release(&diagnostics);
    if (!ok)
        return status;
    nmf_runtime_library_t *lib = calloc(1, sizeof(*lib));
    if (!lib || !(lib->blocks = calloc(1, sizeof(*lib->blocks)))) {
        free(lib);
        return NMF_OUT_OF_MEMORY;
    }
    lib->by_guid = (nmf_set_t){.same = same_block_guid};
    lib->count = 1;
    nmf_runtime_block_t *block = lib->blocks;
    block->behavior = b;
    block->info = (nmf_block_info_t){.name = copy_string(&lib->arena, name, strlen(name)),
        .identity = true, .guid = guid, .version = version,
        .flags = b->uses.subscriptions ? NMF_BEHAVIOR_MESSAGE_RECEIVER : 0};
    status = nmf_steps_build(b, &block->steps);
    if (status == NMF_OK)
        status = nmf_steps_fold(block->steps);
    if (status == NMF_OK && (!block->info.name || !behavior_slots(&lib->arena, block) ||
        !build_messages(&lib->arena, b, block) || !nmf_set_add(&lib->by_guid, nmf_hash_guid(guid), block)))
        status = NMF_OUT_OF_MEMORY;
    if (status != NMF_OK) {
        nmf_runtime_library_destroy(lib);
        return nmf_core_error(diagnostic, status, "E_FLOW_RUNTIME: cannot build host behavior '%s'", name);
    }
    *out = lib;
    return NMF_OK;
}

size_t nmf_runtime_library_count(const nmf_runtime_library_t *library)
{
    return library ? library->count : 0;
}

const nmf_runtime_block_t *nmf_runtime_library_block(const nmf_runtime_library_t *library,
                                                     size_t index)
{
    return library && index < library->count ? &library->blocks[index] : NULL;
}

const nmf_runtime_block_t *nmf_runtime_library_find(const nmf_runtime_library_t *library,
                                                    nmf_guid_t guid)
{
    if (!library || !library->count)
        return NULL;
    nmf_runtime_block_t key = {.info.guid = guid};
    return nmf_set_find(&library->by_guid, nmf_hash_guid(guid), &key);
}

void nmf_runtime_library_destroy(nmf_runtime_library_t *library)
{
    if (!library)
        return;
    for (size_t i = 0; i < library->count; i++) {
        nmf_steps_destroy(library->blocks[i].steps);
        nmf_behavior_destroy(library->blocks[i].owned);
    }
    nmf_set_release(&library->by_guid);
    free(library->blocks);
    nmf_arena_release(&library->arena);
    nmf_ast_destroy(library->tree);
    nmf_sources_dispose(&library->sources);
    free(library);
}

/* ---- Block queries ----------------------------------------------------- */

void nmf_runtime_block_describe(const nmf_runtime_block_t *block, nmf_block_info_t *out)
{
    if (!out)
        return;
    *out = block ? block->info : (nmf_block_info_t){0};
}

bool nmf_runtime_block_slot(const nmf_runtime_block_t *block, nmf_slot_kind_t kind, size_t index,
                            nmf_runtime_slot_t *out)
{
    if (!block || !out || (unsigned)kind >= NMF_SLOT_KINDS || index >= block->info.slots[kind])
        return false;
    *out = block->slots[kind][index];
    return true;
}

size_t nmf_runtime_block_parameter_count(const nmf_runtime_block_t *block)
{
    return block ? block->parameter_count : 0;
}

bool nmf_runtime_block_parameter(const nmf_runtime_block_t *block, size_t index,
                                 nmf_runtime_parameter_t *out)
{
    if (!block || !out || index >= block->parameter_count)
        return false;
    *out = block->parameters[index];
    return true;
}

size_t nmf_runtime_block_message_count(const nmf_runtime_block_t *block)
{
    return block ? block->message_count : 0;
}

const char *nmf_runtime_block_message(const nmf_runtime_block_t *block, size_t index)
{
    return block && index < block->message_count ? block->messages[index].name : NULL;
}

const char *nmf_runtime_block_message_entity(const nmf_runtime_block_t *block, size_t index)
{
    return block && index < block->message_count ? block->messages[index].entity : NULL;
}

const char *nmf_runtime_block_message_target(const nmf_runtime_block_t *block, size_t index)
{
    return block && index < block->message_count ? block->messages[index].target : NULL;
}

size_t nmf_runtime_block_scope_count(const nmf_runtime_block_t *block)
{
    return block && block->behavior ? block->behavior->state_count + 1 : 0;
}

const nmf_behavior_t *nmf_runtime_block_behavior(const nmf_runtime_block_t *block)
{
    return block ? block->behavior : NULL;
}

const nmf_steps_t *nmf_runtime_block_steps(const nmf_runtime_block_t *block)
{
    return block ? block->steps : NULL;
}

/* ---- Instance execution ------------------------------------------------ */

typedef struct visit_bridge {
    nmf_runtime_instance_t *instance;
    const nmf_runtime_block_t *block;
    const nmf_runtime_env_t *env;
    uint32_t outputs;
} visit_bridge_t;

static bool bridge_read_parameter(void *user, unsigned index, int32_t *out_word)
{
    const visit_bridge_t *b = user;
    if (!b->env || !b->env->read_parameter || index >= b->block->parameter_count)
        return false;
    return b->env->read_parameter(b->env->user, &b->block->parameters[index], out_word);
}

static void bridge_emit_output(void *user, unsigned output)
{
    visit_bridge_t *b = user;
    if (output < 32)
        b->outputs |= UINT32_C(1) << output;
    if (b->env && b->env->emit_output)
        b->env->emit_output(b->env->user, output);
}

static bool bridge_wall_clock(void *user, uint64_t *out_ns)
{
    const visit_bridge_t *b = user;
    return b->env && b->env->wall_clock_ns && b->env->wall_clock_ns(b->env->user, out_ns);
}

static void bridge_publish(void *user, unsigned index, int32_t word)
{
    const visit_bridge_t *b = user;
    if (b->env && b->env->publish_parameter)
        b->env->publish_parameter(b->env->user, b->block->parameters + index, word);
}

/* The instance retains identity, never a liveness result. A failed lookup
 * cannot manufacture a binding on a later callback. Reset explicitly rebinds. */
static bool identity(const visit_bridge_t *b, size_t slot, nmf_runtime_identity_t *out)
{
    const nmf_behavior_t *model = b->block->behavior;
    bool entity = slot < model->entity_count;
    const char *object = entity ? model->entities[slot].object.data
                                : model->columns[slot - model->entity_count].object.data;
    *out = (nmf_runtime_identity_t){0};
    return b->env && b->env->identity &&
           b->env->identity(b->env->user, entity ? NMF_RUNTIME_ENTITY : NMF_RUNTIME_ARRAY, object, out) &&
           out->context && out->id && out->generation;
}

static bool live(const visit_bridge_t *b, size_t slot)
{
    if (b->instance->stable_lifetime)
        return b->env && !b->env->identity &&
               b->instance->stable_lifetime == b->env->stable_lifetime;
    const nmf_runtime_identity_t *saved = &b->instance->resources[slot];
    nmf_runtime_identity_t now;
    return saved->id && identity(b, slot, &now) && saved->context == now.context &&
           saved->id == now.id && saved->generation == now.generation;
}

static bool bridge_live_entity(void *user, unsigned entity)
{
    return live(user, entity);
}

static bool bridge_cell(void *user, unsigned column, int32_t row, const int32_t *write,
                        int32_t *read, bool *found)
{
    const visit_bridge_t *b = user;
    if (!b->env || !b->env->cell || !live(b, b->block->behavior->entity_count + column))
        return false;
    const nmf_column_t *c = b->block->behavior->columns + column;
    nmf_runtime_cell_status_t status =
        b->env->cell(b->env->user, c->object.data, c->column.data, row, write, read);
    *found = status == NMF_RUNTIME_CELL_OK;
    return *found || status == NMF_RUNTIME_CELL_MISSING_ROW;
}

static bool bridge_position(void *user, unsigned entity, float xyz[3])
{
    const visit_bridge_t *b = user;
    return b->env && b->env->position && live(b, entity) &&
        b->env->position(b->env->user, b->block->behavior->entities[entity].object.data, xyz);
}

static bool bridge_call(void *user, unsigned index, unsigned entity, const int32_t *a, const int32_t *c)
{
    const visit_bridge_t *b = user;
    if (!b->env || !b->env->call)
        return false;
    const nmf_instance_t *callee = b->block->behavior->instances + index;
    const char *name = callee->name.data;
    if (callee->kind == NMF_INSTANCE_NOP)
        return b->env->call(b->env->user, name, NMF_RUNTIME_NOP, NULL, NULL, NULL);
    if (callee->kind == NMF_INSTANCE_CHECK_INT)
        return b->env->call(b->env->user, name, NMF_RUNTIME_CHECK_INT, NULL, NULL,
                            (const int32_t[]){a[0], c[0]});
    float v[3] = {nmf_word_float(a[0]), nmf_word_float(a[1]), nmf_word_float(a[2])};
    return live(b, entity) && b->env->call(b->env->user, name, callee->kind == NMF_INSTANCE_TRANSLATE
        ? NMF_RUNTIME_TRANSLATE : NMF_RUNTIME_SET_POSITION,
        b->block->behavior->entities[entity].object.data, v, NULL);
}

static const nmf_runtime_hooks_t bridge_hooks = {
    .publish_parameter = bridge_publish,
    .cell = bridge_cell,
    .position = bridge_position,
    .live_entity = bridge_live_entity,
    .call = bridge_call,
    .read_parameter = bridge_read_parameter,
    .emit_output = bridge_emit_output,
    .wall_clock_ns = bridge_wall_clock,
};

nmf_status_t nmf_runtime_instance_create(const nmf_runtime_block_t *block,
                                         nmf_runtime_instance_t **out)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!block || !block->steps)
        return NMF_INVALID_ARGUMENT;
    nmf_runtime_instance_t *inst = calloc(1, sizeof(*inst));
    if (!inst)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = nmf_interpreter_create_runtime(block->steps, &inst->in);
    if (status != NMF_OK) {
        free(inst);
        return status;
    }
    size_t count = block->behavior->entity_count + block->behavior->column_count;
    if (count && !(inst->resources = calloc(count, sizeof(*inst->resources)))) {
        nmf_runtime_instance_destroy(inst);
        return NMF_OUT_OF_MEMORY;
    }
    inst->block = block;
    *out = inst;
    return NMF_OK;
}

void nmf_runtime_observe(nmf_runtime_instance_t *instance, const nmf_observer_t *observer)
{
    if (instance)
        nmf_interpreter_observe(instance->in, observer);
}

nmf_events_t *nmf_runtime_events(nmf_runtime_instance_t *instance)
{
    return instance ? nmf_interpreter_events(instance->in) : NULL;
}

void nmf_runtime_instance_reset(nmf_runtime_instance_t *instance)
{
    if (instance && instance->in) {
        instance->bound = false;
        instance->visited = false;
        nmf_interpreter_reset(instance->in);
    }
}

void nmf_runtime_instance_destroy(nmf_runtime_instance_t *instance)
{
    if (!instance)
        return;
    nmf_interpreter_destroy(instance->in);
    free(instance->resources);
    free(instance);
}

void nmf_runtime_deliver_message(nmf_runtime_instance_t *instance, size_t message_index)
{
    if (!instance || !instance->in || message_index >= instance->block->message_count)
        return;
    const runtime_message_t *m = &instance->block->messages[message_index];
    nmf_interpreter_deliver_reactions(instance->in, m->reactions, m->reaction_count);
}

bool nmf_runtime_awaits_message(const nmf_runtime_instance_t *instance, size_t message_index)
{
    if (!instance || !instance->in || message_index >= instance->block->message_count)
        return false;
    const runtime_message_t *m = &instance->block->messages[message_index];
    return nmf_interpreter_awaits_reactions(instance->in, m->reactions, m->reaction_count);
}

bool nmf_runtime_scope_awaits_message(const nmf_runtime_instance_t *instance, size_t scope,
                                      size_t message_index)
{
    if (!instance || !instance->in || message_index >= instance->block->message_count ||
        scope > instance->block->behavior->state_count)
        return false;
    const runtime_message_t *m = &instance->block->messages[message_index];
    return nmf_interpreter_scope_awaits_reactions(instance->in, (unsigned)scope, m->reactions,
                                                  m->reaction_count);
}

nmf_status_t nmf_runtime_visit(nmf_runtime_instance_t *instance, uint32_t pulses, uint64_t frame,
                               double delta_ms, const nmf_runtime_env_t *env,
                               nmf_runtime_visit_result_t *result)
{
    if (result)
        *result = (nmf_runtime_visit_result_t){0};
    if (!instance || !instance->in)
        return NMF_INVALID_ARGUMENT;
    visit_bridge_t bridge = {.instance = instance, .block = instance->block, .env = env};
    if (!instance->bound) {
        const nmf_behavior_t *model = instance->block->behavior;
        instance->stable_lifetime = env && !env->identity ? env->stable_lifetime : 0;
        for (size_t i = 0; i < model->entity_count + model->column_count; ++i)
            if (!identity(&bridge, i, &instance->resources[i]))
                instance->resources[i] = (nmf_runtime_identity_t){0};
        instance->bound = true;
    }
    nmf_interpreter_set_hooks(instance->in, &bridge_hooks, &bridge);
    nmf_visit_result_t inner = {0};
    nmf_status_t status = nmf_interpreter_visit(instance->in, pulses, frame, delta_ms, &inner);
    nmf_interpreter_set_hooks(instance->in, NULL, NULL);
    const nmf_runtime_block_t *block = instance->block;
    if (status == NMF_OK && block->peer_output_count && env && env->publish_register) {
        size_t slot = block->info.slots[NMF_SLOT_OUT] - block->peer_output_count;
        for (size_t i = 0; i < block->behavior->register_count; ++i) {
            const nmf_register_t *reg = &block->behavior->registers[i];
            if (reg->feeds_peer)
                env->publish_register(env->user, slot++, instance->in->registers[i], nmf_type_width(reg->type));
        }
    }
    instance->visited = status == NMF_OK;
    instance->inputs = pulses;
    instance->outputs = bridge.outputs;
    instance->fault = inner.fault;
    if (result) {
        result->fault = inner.fault;
        result->pulses = inner.pulses;
        result->pending = nmf_interpreter_pending(instance->in);
        result->waiting = nmf_interpreter_waiting(instance->in);
    }
    return status;
}

bool nmf_runtime_last_visit(const nmf_runtime_instance_t *instance, uint32_t *inputs,
                            uint32_t *outputs, bool *fault)
{
    if (!instance || !instance->visited)
        return false;
    if (inputs)
        *inputs = instance->inputs;
    if (outputs)
        *outputs = instance->outputs;
    if (fault)
        *fault = instance->fault;
    return true;
}

bool nmf_runtime_active(const nmf_runtime_instance_t *instance)
{
    return instance && instance->in && nmf_interpreter_active(instance->in);
}

bool nmf_runtime_pending(const nmf_runtime_instance_t *instance)
{
    return instance && instance->in && nmf_interpreter_pending(instance->in);
}

size_t nmf_runtime_waiting(const nmf_runtime_instance_t *instance)
{
    return instance && instance->in ? nmf_interpreter_waiting(instance->in) : 0;
}

const int32_t *nmf_runtime_register(const nmf_runtime_instance_t *instance, const char *name)
{
    return instance && instance->in ? nmf_interpreter_register(instance->in, name) : NULL;
}
