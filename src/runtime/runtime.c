/* Execution layer for registered defined identity blocks (nmf::runtime). */
#include "nmf/runtime.h"

#include "../behavior/model.h"
#include "../behavior/runtime.h"
#include "../language/block.h"
#include "../language/frontend.h"
#include "../model/number.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"
#include "../model/set.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct runtime_message {
    const char *name;
    size_t *reactions;
    size_t reaction_count;
} runtime_message_t;

struct nmf_runtime_block {
    nmf_block_info_t info;
    nmf_runtime_slot_t *slots[NMF_SLOT_KINDS];
    nmf_behavior_t *behavior;
    nmf_steps_t *steps;
    nmf_runtime_parameter_t *parameters;
    size_t parameter_count;
    runtime_message_t *messages;
    size_t message_count;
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
        if (args && args->count == nmf_original_components(type_guid)) {
            bool all_numbers = true;
            for (size_t i = 0; i < args->count; i++) {
                double x = 0;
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

static bool same_message_name(const void *a, const void *b)
{
    return strcmp(((const runtime_message_t *)a)->name, ((const runtime_message_t *)b)->name) == 0;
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
        nmf_slot_kind_t lane = p->lane == NMF_PORT_IN ? NMF_SLOT_IN : NMF_SLOT_LOCAL;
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

    nmf_set_t unique = {.same = same_message_name};
    size_t unique_count = 0;
    bool ok = true;
    for (size_t i = 0; ok && i < b->reaction_count; i++) {
        reaction_map[i] = SIZE_MAX;
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger != NMF_TRIGGER_MESSAGE)
            continue;
        messages[unique_count] = (runtime_message_t){.name = r->message.data};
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
                nmf_behavior_destroy(lib->blocks[lib->count].behavior);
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
        nmf_behavior_destroy(library->blocks[i].behavior);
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
    const nmf_runtime_block_t *block;
    const nmf_runtime_env_t *env;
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
    const visit_bridge_t *b = user;
    if (b->env && b->env->emit_output)
        b->env->emit_output(b->env->user, output);
}

static bool bridge_wall_clock(void *user, uint64_t *out_ns)
{
    const visit_bridge_t *b = user;
    return b->env && b->env->wall_clock_ns && b->env->wall_clock_ns(b->env->user, out_ns);
}

static const nmf_runtime_hooks_t bridge_hooks = {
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
    inst->block = block;
    *out = inst;
    return NMF_OK;
}

void nmf_runtime_instance_reset(nmf_runtime_instance_t *instance)
{
    if (instance && instance->in)
        nmf_interpreter_reset(instance->in);
}

void nmf_runtime_instance_destroy(nmf_runtime_instance_t *instance)
{
    if (!instance)
        return;
    nmf_interpreter_destroy(instance->in);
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
    visit_bridge_t bridge = {.block = instance->block, .env = env};
    nmf_interpreter_set_hooks(instance->in, &bridge_hooks, &bridge);
    nmf_visit_result_t inner = {0};
    nmf_status_t status = nmf_interpreter_visit(instance->in, pulses, frame, delta_ms, &inner);
    nmf_interpreter_set_hooks(instance->in, NULL, NULL);
    if (result) {
        result->fault = inner.fault;
        result->pulses = inner.pulses;
        result->pending = nmf_interpreter_pending(instance->in);
        result->waiting = nmf_interpreter_waiting(instance->in);
    }
    return status;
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
