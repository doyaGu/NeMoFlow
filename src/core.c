#include "behavior/model.h"
#include "language/block.h"
#include "documents/objects.h"
#include "language/frontend.h"

#include <stdlib.h>
#include <string.h>

struct nmf_program {
    nmf_sources_t sources; /* The elaborated tree borrows from these. */
    nmf_ast_t *tree;
    nmf_blocks_t blocks; /* In the tree's arena. */
    nmf_behavior_t **behaviors;
    size_t count, capacity;
};

/* The statements of a block as a caller is told: the callback of a timer
 * counts where the timer is armed, and a read or write written inside an
 * `if let` counts as a statement of its own. */
static size_t statements(nmf_actions_t actions)
{
    size_t count = actions.count;
    for (size_t i = 0; i < actions.count; i++) {
        const nmf_action_t *a = actions.items[i];
        switch (a->kind) {
        case NMF_ACTION_IF:
            count += statements(a->as.branch.then) + statements(a->as.branch.otherwise);
            break;
        case NMF_ACTION_UPDATE:
            count += statements(a->as.update);
            break;
        case NMF_ACTION_CASE:
            for (size_t j = 0; j < a->as.select.arm_count; j++)
                count += statements(a->as.select.arms[j].body);
            count += statements(a->as.select.fallback);
            break;
        case NMF_ACTION_FOR:
            count += statements(a->as.loop.body);
            break;
        case NMF_ACTION_MATCH:
            count += (a->as.match.action != NULL) + statements(a->as.match.then) +
                     statements(a->as.match.otherwise);
            break;
        default:
            break;
        }
    }
    return count;
}

static nmf_status_t check_behavior(nmf_program_t *program, const char *name,
                                        nmf_ast_items_t items, const nmf_source_t *source,
                                        nmf_diagnostic_t *diagnostic)
{
    if (program->count == program->capacity) {
        size_t capacity = program->capacity ? program->capacity * 2 : 4;
        nmf_behavior_t **next = realloc(program->behaviors, capacity * sizeof(*next));
        if (!next)
            return NMF_OUT_OF_MEMORY;
        program->behaviors = next;
        program->capacity = capacity;
    }
    nmf_diagnostics_t diagnostics = {.quiet = !diagnostic};
    nmf_behavior_t *model = nmf_behavior_check(items, source, &diagnostics);
    if (!model) {
        nmf_status_t status = nmf_diagnostics_report(
            &diagnostics, &program->sources.units[0].tree->source, diagnostic);
        nmf_diagnostics_release(&diagnostics);
        return status;
    }
    nmf_status_t status = NMF_OK;
    if (!nmf_behavior_check_conflicts(model, source, &diagnostics))
        status = nmf_diagnostics_report(&diagnostics, &program->sources.units[0].tree->source,
                                         diagnostic);
    nmf_diagnostics_release(&diagnostics);
    if (status != NMF_OK) {
        nmf_behavior_destroy(model);
        return status;
    }
    model->name = name;
    program->behaviors[program->count++] = model;
    return NMF_OK;
}

/* Even a pure forwarder owns the delayed records on its routes. */
static bool executable(nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++)
        if (items.data[i]->event && items.data[i]->kind == NMF_ITEM_PORT &&
            items.data[i]->as.port.lane == NMF_PORT_IN)
            return true;
    return nmf_ast_behavior_items(items);
}

/* Check every behavior among the graphs of `items`. A behavior's graph may
 * hold graphs of its own beside it, with behaviors of their own. */
static nmf_status_t check_items(nmf_program_t *program, nmf_ast_items_t items,
                                     const nmf_source_t *source, nmf_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *item = items.data[i];
        if (item->kind != NMF_ITEM_GRAPH)
            continue;
        const nmf_source_t *written = item->origin ? item->origin : source;
        nmf_ast_items_t body = item->as.graph.items;
        nmf_status_t status =
            executable(body)
                ? check_behavior(program, item->as.graph.name.text.data, body,
                                 nmf_ast_items_origin(body, written), diagnostic)
                : NMF_OK;
        if (status == NMF_OK)
            status = check_items(program, body, written, diagnostic);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

static nmf_status_t check_program(nmf_program_t *program, nmf_diagnostic_t *diagnostic)
{
    for (size_t i = 0; i < program->tree->root_count; i++) {
        const nmf_ast_root_t *root = program->tree->roots[i];
        if (root->kind != NMF_ROOT_OVERLAY && root->kind != NMF_ROOT_SCRIPT)
            continue;
        const nmf_source_t *written = root->origin ? root->origin : &program->tree->source;
        nmf_ast_items_t body = root->kind == NMF_ROOT_OVERLAY ? root->as.overlay.items
                                                                : root->as.script.items;
        nmf_status_t status =
            executable(body)
                ? check_behavior(program, root->name.text.data, body,
                                 nmf_ast_items_origin(body, written), diagnostic)
                : NMF_OK;
        if (status == NMF_OK)
            status = check_items(program, body, written, diagnostic);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

nmf_status_t nmf_program_analyze(const nmf_source_t *sources, size_t count,
                                 const nmf_libraries_t *libraries, nmf_program_t **out,
                                 nmf_diagnostic_t *diagnostic)
{
    return nmf_analyze_expansion(sources, count, libraries, NULL, NULL, out, diagnostic);
}

nmf_status_t nmf_analyze_expansion(const nmf_source_t *sources, size_t count,
                                   const nmf_libraries_t *libraries, nmf_expand_fn expand,
                                   const struct nmf_catalog *host, nmf_program_t **out,
                                   nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (out)
        *out = NULL;
    if (!out)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "E_FLOW_SOURCE: expected a bounded source set and program output");

    nmf_program_t *program = calloc(1, sizeof(*program));
    if (!program)
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_SOURCE: allocation failed");
    nmf_status_t status = nmf_sources_load(sources, count, libraries, &program->sources, diagnostic);
    if (status == NMF_OK && expand)
        status = expand(host, &program->sources, &program->tree, diagnostic);
    else if (status == NMF_OK) {
        nmf_diagnostics_t diagnostics = {.quiet = !diagnostic};
        program->tree = nmf_elaborate(NULL, nmf_behavior_check_items, &nmf_document_hooks, &program->sources, &program->blocks,
                                      &diagnostics);
        if (!program->tree)
            status = nmf_diagnostics_report(&diagnostics, &program->sources.units[0].tree->source,
                                            diagnostic);
        nmf_diagnostics_release(&diagnostics);
    }
    if (status == NMF_OK)
        status = check_program(program, diagnostic);

    if (status != NMF_OK) {
        nmf_program_destroy(program);
        if (diagnostic) {
            if (status == NMF_OUT_OF_MEMORY && diagnostic->status == NMF_OK)
                nmf_core_error(diagnostic, status, "E_FLOW_SOURCE: allocation failed");
            diagnostic->status = status;
        }
        return status;
    }
    *out = program;
    return NMF_OK;
}

const nmf_ast_t *nmf_program_ast(const nmf_program_t *program)
{
    return program ? program->tree : NULL;
}

size_t nmf_program_behavior_count(const nmf_program_t *program)
{
    return program ? program->count : 0;
}

const nmf_behavior_t *nmf_program_behavior(const nmf_program_t *program, size_t index)
{
    return program && index < program->count ? program->behaviors[index] : NULL;
}

size_t nmf_program_block_count(const nmf_program_t *program)
{
    return program ? program->blocks.count : 0;
}

const nmf_block_t *nmf_program_block(const nmf_program_t *program, size_t index)
{
    return program && index < program->blocks.count ? &program->blocks.items[index] : NULL;
}

size_t nmf_program_type_count(const nmf_program_t *program)
{
    return program ? program->blocks.types.count : 0;
}

const nmf_extern_type_t *nmf_program_type(const nmf_program_t *program, size_t index)
{
    return program && index < program->blocks.types.count ? &program->blocks.types.items[index]
                                                          : NULL;
}

size_t nmf_program_operation_count(const nmf_program_t *program)
{
    return program ? program->blocks.operations.count : 0;
}

const nmf_extern_operation_t *nmf_program_operation(const nmf_program_t *program, size_t index)
{
    return program && index < program->blocks.operations.count
               ? &program->blocks.operations.items[index]
               : NULL;
}

void nmf_program_destroy(nmf_program_t *program)
{
    if (!program)
        return;
    for (size_t i = 0; i < program->count; i++)
        nmf_behavior_destroy(program->behaviors[i]);
    nmf_ast_destroy(program->tree);
    nmf_sources_dispose(&program->sources);
    free(program->behaviors);
    free(program);
}

/* ---- Behaviors --------------------------------------------------------- */

static nmf_slot_kind_t data_lane(const nmf_parameter_t *p)
{
    return p->lane == NMF_PORT_IN ? NMF_SLOT_IN
           : p->lane == NMF_PORT_OUT ? NMF_SLOT_OUT
                                     : NMF_SLOT_LOCAL;
}

bool nmf_behavior_has_events(const nmf_behavior_t *behavior)
{
    return behavior && behavior->events;
}

void nmf_behavior_describe(const nmf_behavior_t *b, nmf_behavior_info_t *out)
{
    if (!out)
        return;
    *out = (nmf_behavior_info_t){.start = -1, .stop = -1};
    if (!b)
        return;
    out->name = b->name;
    out->start = b->start;
    out->stop = b->stop;
    const size_t counts[NMF_MEMBER_KINDS] = {
        [NMF_MEMBER_INPUT] = b->input_count,     [NMF_MEMBER_OUTPUT] = b->output_count,
        [NMF_MEMBER_REGISTER] = b->register_count, [NMF_MEMBER_COLUMN] = b->column_count,
        [NMF_MEMBER_ENTITY] = b->entity_count,
        [NMF_MEMBER_TIMER] = b->timer_count,     [NMF_MEMBER_STATE] = b->state_count,
        [NMF_MEMBER_REACTION] = b->reaction_count,
    };
    memcpy(out->members, counts, sizeof(counts));
    for (size_t i = 0; i < b->input_count; i++)
        out->slots[NMF_SLOT_PULSE_IN] += !b->inputs[i].node.size;
    for (size_t i = 0; i < b->output_count; i++)
        out->slots[NMF_SLOT_PULSE_OUT] += !b->outputs[i].node.size;
    for (size_t i = 0; i < b->parameter_count; i++)
        if (!b->parameters[i].source)
            out->slots[data_lane(&b->parameters[i])]++;
    for (size_t i = 0; i < b->timer_count; i++)
        out->statements += statements(b->timers[i].body);
    for (size_t i = 0; i < b->reaction_count; i++) {
        out->statements += statements(b->reactions[i].body);
        out->handlers += b->reactions[i].trigger != NMF_TRIGGER_ENTER &&
                         b->reactions[i].trigger != NMF_TRIGGER_EXIT;
    }
}

bool nmf_behavior_slot(const nmf_behavior_t *b, nmf_slot_kind_t kind, size_t index,
                       nmf_block_slot_t *out)
{
    if (!b || !out)
        return false;
    *out = (nmf_block_slot_t){0};
    if (kind == NMF_SLOT_IN || kind == NMF_SLOT_OUT || kind == NMF_SLOT_LOCAL) {
        /* The parameters of that kind, in the order they are declared. */
        static const char *const words[] = {[NMF_TYPE_INT] = "int", [NMF_TYPE_BOOL] = "bool",
                                            [NMF_TYPE_TIME] = "time"};
        for (size_t i = 0; i < b->parameter_count; i++) {
            const nmf_parameter_t *p = &b->parameters[i];
            if (p->source || data_lane(p) != kind || index--)
                continue;
            *out = (nmf_block_slot_t){.name = p->name.data,
                                      .type = words[p->type],
                                      .value = p->literal,
                                      .setting = p->lane == NMF_PORT_SETTING};
            return true;
        }
        return false;
    }
    if (kind != NMF_SLOT_PULSE_IN && kind != NMF_SLOT_PULSE_OUT)
        return false;
    /* The graph's own ports come first; the siblings' follow them. */
    const nmf_pulse_t *pulses = kind == NMF_SLOT_PULSE_IN ? b->inputs : b->outputs;
    size_t count = kind == NMF_SLOT_PULSE_IN ? b->input_count : b->output_count;
    if (index >= count || pulses[index].node.size)
        return false;
    out->name = pulses[index].name.data;
    return true;
}

/* The name of a scope: NULL for the module, otherwise the state's. */
static const char *scope(const nmf_behavior_t *b, unsigned owner)
{
    return owner ? b->states[owner - 1].name.data : NULL;
}

bool nmf_behavior_member(const nmf_behavior_t *b, nmf_member_kind_t kind, size_t index,
                         nmf_member_t *out)
{
    if (!b || !out)
        return false;
    *out = (nmf_member_t){.type = NMF_TYPE_INVALID};
    switch (kind) {
    case NMF_MEMBER_INPUT:
        if (index >= b->input_count)
            return false;
        out->name = b->inputs[index].name.data;
        return true;
    case NMF_MEMBER_OUTPUT:
        if (index >= b->output_count)
            return false;
        out->name = b->outputs[index].name.data;
        return true;
    case NMF_MEMBER_REGISTER:
        if (index >= b->register_count)
            return false;
        out->name = b->registers[index].name.data;
        out->type = b->registers[index].type;
        return true;
    case NMF_MEMBER_COLUMN:
        if (index >= b->column_count)
            return false;
        out->name = b->columns[index].column.data;
        out->owner = b->columns[index].array.data;
        return true;
    case NMF_MEMBER_ENTITY:
        if (index >= b->entity_count)
            return false;
        out->name = b->entities[index].name.data;
        out->object = b->entities[index].object.data;
        return true;
    case NMF_MEMBER_TIMER:
        if (index >= b->timer_count)
            return false;
        out->name = b->timers[index].name.data;
        out->owner = scope(b, b->timers[index].owner);
        return true;
    case NMF_MEMBER_STATE:
        if (index >= b->state_count)
            return false;
        out->name = b->states[index].name.data;
        out->owner = b->machines[b->states[index].machine].name.data;
        return true;
    case NMF_MEMBER_REACTION: {
        if (index >= b->reaction_count)
            return false;
        const nmf_reaction_t *r = &b->reactions[index];
        out->name = r->name.data;
        out->owner = scope(b, r->owner);
        out->trigger = r->trigger;
        if (r->trigger == NMF_TRIGGER_MESSAGE) {
            out->message = r->message.data;
            out->object = r->entity >= 0 ? b->entities[r->entity].object.data
                          : r->target.size ? r->target.data
                                           : NULL;
        }
        return true;
    }
    default:
        return false;
    }
}

/* ---- Shared ------------------------------------------------------------ */

const char *nmf_status_name(nmf_status_t status)
{
    static const char *const names[] = {
        [NMF_OK] = "ok",
        [NMF_INVALID_ARGUMENT] = "invalid argument",
        [NMF_OUT_OF_MEMORY] = "out of memory",
        [NMF_INVALID_SOURCE] = "invalid source",
        [NMF_UNSUPPORTED] = "unsupported",
        [NMF_SOURCE_UNAVAILABLE] = "source unavailable",
        [NMF_HOST_FAILED] = "host failed",
    };
    return (unsigned)status < sizeof(names) / sizeof(*names) ? names[status] : "unknown status";
}

void nmf_free(void *memory)
{
    free(memory);
}
