#include "lift.h"

#include "../../src/build/wire_operators.h"
#include "../../src/model/parameter_types.h"
#include "../../src/model/set.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"

#include <stdlib.h>
#include <string.h>

typedef enum proof {
    UNCHECKED, CHECKING, RETAIN, LIFT
} proof_t;

enum { PULL_DEPTH = 128 };

static const char *const formats[] = {
    [NMF_LIFT_WIRE_V1] = NMF_WIRE_LIFT_V1,
    [NMF_LIFT_WIRE_V2] = NMF_WIRE_LIFT_V2,
    [NMF_LIFT_WIRE_V3] = NMF_WIRE_LIFT_V3,
    [NMF_LIFT_WIRE_V4] = NMF_WIRE_LIFT_V4,
    [NMF_LIFT_WIRE_V5] = NMF_WIRE_LIFT_V5,
};

typedef enum selection_role { NO_SELECTION, CHOICES, SELECT } selection_role_t;

typedef struct raw_member {
    uint32_t id;
    nmf_ast_name_t symbol;
    nmf_ast_record_t *body;
} raw_member_t;

typedef struct candidate {
    nmf_ast_record_t *body;
    nmf_ast_name_t symbol;
    nmf_ast_expr_t *operands[2];
    const nmf_wire_operator_t *operator;
    nmf_guid_t argument, result;
    nmo_object_id_t owner, sole_reader;
    nmf_interval_t input_ranges[2];
    nmf_interval_t range;
    const nmf_operation_instance_t *remainder_product, *remainder_quotient;
    const nmf_operation_instance_t *choices;
    selection_role_t selection;
    bool keep_ports, hidden;
    bool literal[2];
    int32_t value[2];
    proof_t proof;
} candidate_t;

typedef struct projection {
    const nmo_object_repository_t *repo;
    const nmo_script_model_t *model;
    nmo_ref_graph_t *references;
    const nmf_instances_t *instances;
    nmf_arena_t *arena;
    nmf_set_t raw_members;
    size_t first_selection;
    candidate_t *candidates;
    nmf_wire_lift_t version;
} projection_t;

nmf_wire_lift_t nmf_source_wire_lift(const nmf_ast_t *source)
{
    nmf_wire_lift_t version = NMF_LIFT_NONE;
    for (size_t i = 0; source && i < source->root_count; i++) {
        const nmf_ast_root_t *root = source->roots[i];
        const nmf_ast_attribute_t *lift =
            root->kind == NMF_ROOT_EXACT_SCRIPT ? nmf_ast_attribute(root, "lift") : NULL;
        if (lift && lift->value->kind == NMF_VALUE_STRING)
            for (nmf_wire_lift_t v = NMF_LIFT_WIRE_V5; v > version; v--)
                if (nmf_text_is(lift->value->as.text, formats[v])) {
                    version = v;
                    break;
                }
    }
    return version;
}

static uint32_t operation_symbol(nmf_text_t name)
{
    if (name.size < 3 || strncmp(name.data, "o_", 2) || name.data[2] < '1' || name.data[2] > '9')
        return 0;
    char *end;
    unsigned long id = strtoul(name.data + 2, &end, 10);
    return end == name.data + name.size && id <= UINT32_MAX ? (uint32_t)id : 0;
}

static const nmf_operation_instance_t *named_operation(const projection_t *p, nmf_text_t name)
{
    size_t member;
    const nmf_operation_instance_t *op =
        nmf_instances_operation(p->instances, operation_symbol(name), &member);
    return op && !member ? op : NULL;
}

static bool port(const nmf_ast_expr_t *e, const char *lane, size_t ordinal)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.count != 1)
        return false;
    const nmf_ast_postfix_t *step = e->as.path.postfix;
    if (step->kind != NMF_POSTFIX_PORT || !nmf_text_is(step->as.port.lane.text, lane))
        return false;
    const nmf_ast_expr_t *index = step->as.port.index;
    return index && index->kind == NMF_EXPR_VALUE && index->as.value->kind == NMF_VALUE_UNSIGNED &&
           index->as.value->as.unsigned_integer == ordinal;
}

static void index_operations(projection_t *p, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        nmf_ast_item_t *item = records[i].item;
        if (item && item->kind == NMF_ITEM_GRAPH)
            index_operations(p, item->as.graph.records, item->as.graph.record_count);
        if (!item || item->kind != NMF_ITEM_OPERATION)
            continue;
        const nmf_operation_instance_t *op = named_operation(p, item->as.operation.name.text);
        if (!op || op->input_count == 0 || op->input_count > 2 || op->destination_count ||
            op->input_count >= count - i)
            continue;
        candidate_t *c = &p->candidates[op - p->instances->operations];
        if (c->body) {
            c->proof = RETAIN;
            continue;
        }
        bool complete = true;
        for (size_t k = 0; k < op->input_count; k++) {
            nmf_ast_item_t *link = records[i + 1 + k].item;
            if (!link || link->kind != NMF_ITEM_CONNECT || link->as.connect.delays ||
                !port(link->as.connect.to, "pin", k) ||
                !nmf_text_equal(link->as.connect.to->as.path.name.text, item->as.operation.name.text)) {
                complete = false;
                break;
            }
            c->operands[k] = link->as.connect.from;
        }
        if (complete) {
            c->body = records;
            c->symbol = item->as.operation.name;
        }
    }
}

static const nmo_object_t *saved(const projection_t *p, uint32_t file_id, uint32_t class_id)
{
    const nmo_object_t *o = nmo_object_repository_find_by_file_id(p->repo, file_id);
    return o && o->class_id == class_id && o->state ? o : NULL;
}

static nmf_guid_t guid(nmo_guid_t g)
{
    return (nmf_guid_t){g.d1, g.d2};
}

static selection_role_t selection_role(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_WIRE_SELECT) ? SELECT :
           nmf_guid_equal(type, NMF_WIRE_CHOICES) ? CHOICES : NO_SELECTION;
}

static bool same_raw_member(const void *a, const void *b)
{
    return ((const raw_member_t *)a)->id == ((const raw_member_t *)b)->id;
}

static const raw_member_t *raw_member(const projection_t *p, uint32_t id)
{
    const raw_member_t key = {.id = id};
    return nmf_set_find(&p->raw_members, nmf_hash_u32(id), &key);
}

static bool index_raw(projection_t *p, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_record_t *record = &records[i];
        const nmf_ast_item_t *item = record->item;
        if (item && item->kind == NMF_ITEM_GRAPH &&
            !index_raw(p, item->as.graph.records, item->as.graph.record_count))
            return false;
        if (!record->data || (!nmf_text_is(record->object.text, "operation") &&
                             !nmf_text_is(record->object.text, "parameter")))
            continue;
        uint32_t id = operation_symbol(record->symbol.text);
        if (!id)
            continue;
        raw_member_t *entry = nmf_arena_alloc(p->raw_members.arena, sizeof(*entry));
        if (!entry)
            return false;
        *entry = (raw_member_t){.id = id, .symbol = record->symbol, .body = records};
        if (!nmf_set_add(&p->raw_members, nmf_hash_u32(id), entry))
            return false;
    }
    return true;
}

static int by_member(const void *a, const void *b)
{
    uint32_t x = ((const struct nmf_operation_member *)a)->file_id;
    uint32_t y = ((const struct nmf_operation_member *)b)->file_id;
    return (x > y) - (x < y);
}

/* These operations are private to libnmo and usually have raw records.
 * Index them alongside verified library operations for the pull proof only.
 * This does not require a profile to read the saved file. */
static nmo_status_t index_selections(projection_t *p, const nmf_ast_t *tree, nmf_instances_t *view)
{
    size_t count = 0, extra = 0;
    const nmo_script_operation_t *operations = nmo_script_model_operations(p->model, &count);
    for (size_t i = 0; i < count; i++)
        extra += selection_role(guid(operations[i].operation_guid)) != NO_SELECTION;
    if (!extra)
        return NMO_OK;
    for (size_t i = 0; i < tree->root_count; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT &&
            !index_raw(p, root->as.script.records, root->as.script.record_count))
            return NMO_ERR_NOMEM;
    }
    const size_t ordinary = p->first_selection;
    if (ordinary > UINT32_MAX || extra > UINT32_MAX - ordinary || ordinary + extra > SIZE_MAX / 4)
        return NMO_ERR_NOMEM;
    view->operations = calloc(ordinary + extra, sizeof(*view->operations));
    view->members = calloc(4 * (ordinary + extra), sizeof(*view->members));
    if (!view->operations || !view->members)
        return NMO_ERR_NOMEM;
    if (ordinary) {
        memcpy(view->operations, p->instances->operations, ordinary * sizeof(*view->operations));
        memcpy(view->members, p->instances->members, 4 * ordinary * sizeof(*view->members));
    }
    view->operation_count = ordinary;
    for (size_t i = 0; i < count; i++) {
        const nmo_script_operation_t *op = &operations[i];
        if (selection_role(guid(op->operation_guid)) == NO_SELECTION)
            continue;
        nmo_object_id_t ids[] = {op->id, op->input1_id, op->input2_id, op->output_id};
        nmf_operation_instance_t entry = {.input_count = 2};
        const nmf_ast_record_t *body = NULL;
        for (size_t m = 0; m < 4; m++) {
            const nmo_object_t *o = nmo_object_repository_find_by_id(p->repo, ids[m]);
            const raw_member_t *raw = o ? raw_member(p, o->file_id) : NULL;
            if (!raw || (m && raw->body != body))
                break;
            body = raw->body;
            entry.members[m] = o->file_id;
            if (m == 1 || m == 2) {
                if (o->class_id != NMO_CID_PARAMETERIN || !o->state)
                    break;
                const nmo_object_t *source = nmo_object_repository_find_by_id(
                    p->repo, nmo_parameterin_source_id(o->state));
                if (!source || !source->file_id)
                    break;
                entry.sources[m - 1] = source->file_id;
            }
        }
        if (!entry.members[3])
            continue;
        const size_t at = view->operation_count++;
        view->operations[at] = entry;
        for (uint32_t m = 0; m < 4; m++)
            view->members[4 * at + m] = (struct nmf_operation_member){entry.members[m], (uint32_t)at, m};
    }
    qsort(view->members, 4 * view->operation_count, sizeof(*view->members), by_member);
    for (size_t i = 1; i < 4 * view->operation_count; i++)
        if (view->members[i - 1].file_id == view->members[i].file_id)
            return NMO_OK; /* A shared operation member must stay in the raw view. */
    p->instances = view;
    return NMO_OK;
}

/* Match only exact signatures from the wire lowerer. Arithmetic candidates
 * must also pass the integer range proof before their results can be lifted. */
static const nmf_wire_operator_t *verified(nmf_wire_lift_t version, nmf_guid_t operation,
                                           const nmf_operation_instance_t *op, nmf_guid_t *argument,
                                           nmf_guid_t *result)
{
    if (!op->input_count || op->input_count > 2 || op->types[0].qualifier ||
        op->types[1].qualifier || (op->input_count == 2 && op->types[2].qualifier))
        return NULL;
    const char *input = op->types[1].name;
    bool boolean = !strcmp(input, "bool");
    bool integer = !strcmp(input, "int");
    if ((!boolean && !integer) || (op->input_count == 2 && strcmp(input, op->types[2].name)))
        return NULL;
    *argument = boolean ? NMF_GUID_BOOL : NMF_GUID_INT;
    const nmf_wire_operator_t *ops = nmf_wire_operators;
    if (version >= NMF_LIFT_WIRE_V2 && integer && !strcmp(op->types[0].name, "int")) {
        *result = NMF_GUID_INT;
        if (op->input_count == 1)
            return nmf_guid_equal(operation, ops[NMF_OP_NEGATE].guid) ? &ops[NMF_OP_NEGATE] : NULL;
        for (size_t i = NMF_OP_ADD; i <= NMF_OP_DIV; i++)
            if (nmf_guid_equal(operation, ops[i].guid))
                return &ops[i];
        return NULL;
    }
    if (strcmp(op->types[0].name, "bool"))
        return NULL;
    *result = NMF_GUID_BOOL;
    if (op->input_count == 1)
        return boolean && nmf_guid_equal(operation, ops[NMF_OP_NOT].guid) ? &ops[NMF_OP_NOT] : NULL;
    for (size_t i = NMF_OP_EQ; i <= NMF_OP_OR; i++)
        if (nmf_guid_equal(operation, ops[i].guid) &&
            (i == NMF_OP_EQ || i == NMF_OP_NE || (i <= NMF_OP_GE ? integer : boolean)))
            return &ops[i];
    return NULL;
}

static const nmo_script_param_t *direct_reader(const projection_t *p, const nmo_ref_edge_t *edge,
                                               nmo_object_id_t source, nmf_guid_t type)
{
    const nmo_object_t *reader = nmo_object_repository_find_by_id(p->repo, edge->from);
    if (!edge->field_path || strcmp(edge->field_path, "source") ||
        !reader || reader->class_id != NMO_CID_PARAMETERIN || !reader->state)
        return NULL;
    const nmo_parameterin_state_t *input = reader->state;
    return !input->is_shared && nmf_guid_equal(guid(input->type_guid), type) &&
                   nmo_parameterin_source_id(input) == source
               ? nmo_script_model_find_param(p->model, reader->id) : NULL;
}

/* The output may be pulled, including more than once. Other relationships
 * such as an incoming publication or an exposed output need their own proof. */
static bool pull_only(const projection_t *p, const nmo_object_t *operation,
                       const nmo_object_t *result, candidate_t *candidate)
{
    nmo_ref_edge_t *edges = NULL;
    size_t count = 0;
    if (nmo_ref_graph_get_object_edges(p->references, result->id, NMO_REF_DIR_INCOMING,
                                        &edges, &count) != NMO_OK)
        return false;
    nmo_object_id_t reader = 0;
    bool multiple = false;
    for (size_t i = 0; i < count; i++) {
        const nmo_ref_edge_t *edge = &edges[i];
        if (edge->from == operation->id && edge->field_path && !strcmp(edge->field_path, "out"))
            continue;
        const nmo_script_param_t *param = direct_reader(p, edge, result->id, candidate->result);
        if (!param)
            return false;
        const nmo_script_operation_t *op = nmo_script_model_find_operation(p->model, param->owner_id);
        const nmo_script_node_t *node = op ? NULL : nmo_script_model_find_node(p->model, param->owner_id);
        nmo_object_id_t owner = candidate->owner;
        if (op ? op->graph_id != owner : (!node || (node->id != owner && node->parent_id != owner)))
            return false;
        multiple |= reader && reader != param->id;
        reader = param->id;
    }
    candidate->sole_reader = multiple ? 0 : reader;
    return true;
}

static bool owned_operation_ports(const projection_t *, const nmf_operation_instance_t *);

/* Structural and type eligibility is independent of whether interval
 * analysis can prove this result on its own. */
static void classify(const projection_t *p, const nmf_operation_instance_t *op)
{
    const size_t index = (size_t)(op - p->instances->operations);
    candidate_t *c = &p->candidates[index];
    const bool raw = index >= p->first_selection;
    if (raw) {
        const raw_member_t *entry = raw_member(p, op->members[0]);
        c->body = entry->body;
        c->symbol = entry->symbol;
    }
    if (!c->body || c->proof != UNCHECKED)
        return;
    const nmo_object_t *object = saved(p, op->members[0], NMO_CID_PARAMETEROPERATION);
    const nmo_object_t *result = saved(p, op->members[3], NMO_CID_PARAMETEROUT);
    const nmo_script_operation_t *model =
        object ? nmo_script_model_find_operation(p->model, object->id) : NULL;
    if (model) {
        c->owner = model->graph_id;
        if (raw && result) {
            const nmo_parameterout_state_t *output = result->state;
            c->result = guid(output->base.type_guid);
            if (!output->destination_count && (nmf_guid_equal(c->result, NMF_GUID_INT) ||
                                               nmf_guid_equal(c->result, NMF_GUID_BOOL)))
                c->selection = selection_role(guid(model->operation_guid));
            c->argument = c->selection == SELECT ? NMF_GUID_BOOL : c->result;
        } else if (!raw)
            c->operator = verified(p->version, guid(model->operation_guid), op, &c->argument, &c->result);
    }
    if ((!c->operator && !c->selection) || !result || !c->owner || !pull_only(p, object, result, c)) {
        c->operator = NULL;
        c->proof = RETAIN;
    } else if (p->version >= NMF_LIFT_WIRE_V3) {
        c->keep_ports = !owned_operation_ports(p, op);
    }
}

/* A generated literal is ordinary private storage. Recheck its uses in the
 * saved graph before treating its value as fixed: membership and direct reads
 * by known operations in the same graph are the only permitted references. */
static bool private_literal(const projection_t *p, const nmo_object_t *source,
                             nmo_object_id_t owner, nmf_guid_t type, bool selection, int32_t *value)
{
    const nmo_parameterlocal_state_t *local = source->state;
    if (!source->name || strcmp(source->name, NMF_WIRE_LITERAL_NAME) || local->is_setting)
        return false;
    nmo_ref_edge_t *edges = NULL;
    size_t count = 0;
    if (nmo_ref_graph_get_object_edges(p->references, source->id, NMO_REF_DIR_INCOMING,
                                        &edges, &count) != NMO_OK)
        return false;
    for (size_t i = 0; i < count; i++) {
        const nmo_ref_edge_t *edge = &edges[i];
        if (edge->from == owner && edge->field_path &&
            (!strcmp(edge->field_path, "local_parameters") ||
             !strncmp(edge->field_path, "local_parameters[", sizeof("local_parameters[") - 1)))
            continue;
        const nmo_script_param_t *param = direct_reader(p, edge, source->id, type);
        if (!param || param->role != NMO_SCRIPT_PARAM_OPERATION_INPUT || param->is_disabled)
            return false;
        const nmo_script_operation_t *op = nmo_script_model_find_operation(p->model, param->owner_id);
        const nmo_object_t *object = op ? nmo_object_repository_find_by_id(p->repo, op->id) : NULL;
        const nmf_operation_instance_t *instance =
            object ? nmf_instances_operation(p->instances, object->file_id, NULL) : NULL;
        nmf_guid_t argument, result;
        if (!op || op->graph_id != owner || !instance || instance->destination_count)
            return false;
        if (selection && selection_role(guid(op->operation_guid)) != NO_SELECTION &&
            (param->id == op->input1_id || param->id == op->input2_id))
            continue;
        if (!verified(p->version, guid(op->operation_guid), instance, &argument, &result))
            return false;
    }
    if (nmf_guid_equal(type, NMF_GUID_BOOL)) {
        int32_t word;
        memcpy(&word, local->base.buffer_data.data, sizeof(word));
        if (word != 0 && word != 1)
            return false;
        *value = word;
        return true;
    }
    nmo_script_datum_t datum = {0};
    char text[1];
    if (nmo_script_model_param_datum(p->model, source->id, &datum, text, sizeof(text)) != NMO_OK ||
        datum.kind != NMO_SCRIPT_DATUM_INTEGER || datum.integer < INT32_MIN || datum.integer > INT32_MAX)
        return false;
    *value = (int32_t)datum.integer;
    return true;
}

static bool scalar_storage(const nmo_parameter_state_t *storage, nmf_guid_t type)
{
    return nmf_guid_equal(type, guid(storage->type_guid)) && storage->mode == CKPARAM_MODE_BUFFER &&
           storage->buffer_data.count == 4;
}

/* The graph's ordinary outputs already hold their values when read. Rule
 * out an operation claiming the same ParameterOut, even if the model's
 * preferred owner for a shared parameter is the graph. */
static bool stored_output(const projection_t *p, const nmo_object_t *source,
                           nmo_object_id_t owner, nmf_guid_t type)
{
    if (p->version < NMF_LIFT_WIRE_V2 || source->class_id != NMO_CID_PARAMETEROUT)
        return false;
    const nmo_script_param_t *param = nmo_script_model_find_param(p->model, source->id);
    const nmo_parameterout_state_t *out = source->state;
    if (!param || param->role != NMO_SCRIPT_PARAM_OUTPUT || param->owner_id != owner ||
        !scalar_storage(&out->base, type))
        return false;
    nmo_ref_edge_t *edges = NULL;
    size_t count = 0;
    if (nmo_ref_graph_get_object_edges(p->references, source->id, NMO_REF_DIR_INCOMING,
                                        &edges, &count) != NMO_OK)
        return false;
    for (size_t i = 0; i < count; i++) {
        if (!edges[i].field_path || strcmp(edges[i].field_path, "out"))
            continue;
        if (nmo_script_model_find_operation(p->model, edges[i].from))
            return false;
        if (p->version >= NMF_LIFT_WIRE_V4) {
            const nmo_object_t *operation = nmo_object_repository_find_by_id(p->repo, edges[i].from);
            if (operation && operation->class_id == NMO_CID_PARAMETEROPERATION)
                return false;
        }
    }
    return true;
}

static bool prove(projection_t *, const nmf_operation_instance_t *, unsigned);

static const nmo_object_t *input_source(const projection_t *p, const nmo_object_t *pin, nmf_guid_t type)
{
    if (!pin)
        return NULL;
    const nmo_parameterin_state_t *input = pin->state;
    if (input->is_disabled || !nmf_guid_equal(type, guid(input->type_guid)))
        return NULL;
    const nmo_object_t *source = nmo_object_repository_find_by_id(p->repo, nmo_parameterin_source_id(input));
    if (!source || !source->state || (input->is_shared != 0) != (source->class_id == NMO_CID_PARAMETERIN) ||
        (input->is_shared && p->version < NMF_LIFT_WIRE_V4))
        return NULL;
    return source;
}

static const nmo_object_t *wired_source(const projection_t *p, const nmf_operation_instance_t *op,
                                        size_t slot, nmf_guid_t type)
{
    const nmo_object_t *pin = saved(p, op->members[slot + 1], NMO_CID_PARAMETERIN);
    const nmo_object_t *source = input_source(p, pin, type);
    return source && source->file_id == op->sources[slot] ? source : NULL;
}

/* Keep the original input symbol in the expression. Its terminal source is
 * used only to prove the pull is pure and to compute the operand's range. */
static const nmo_object_t *bound_input(const projection_t *p, const nmo_object_t *source,
                                        nmo_object_id_t owner, nmf_guid_t type, unsigned *depth)
{
    while (source && source->class_id == NMO_CID_PARAMETERIN) {
        if (++*depth > PULL_DEPTH)
            return NULL;
        const nmo_script_param_t *param = nmo_script_model_find_param(p->model, source->id);
        if (!param || param->role != NMO_SCRIPT_PARAM_INPUT || (owner && param->owner_id != owner))
            return NULL;
        const nmo_script_node_t *graph = nmo_script_model_find_node(p->model, param->owner_id);
        if (!graph || graph->kind == NMO_SCRIPT_NODE_BUILDING_BLOCK)
            return NULL;
        source = input_source(p, source, type);
        owner = 0;
    }
    return source;
}

static bool safe_input(projection_t *p, const nmf_operation_instance_t *op, size_t slot,
                       unsigned depth, nmf_interval_t *range)
{
    candidate_t *c = &p->candidates[op - p->instances->operations];
    nmf_guid_t type = c->argument;
    nmo_object_id_t owner = c->owner;
    const nmo_object_t *source = wired_source(p, op, slot, type);
    if (source && c->selection) {
        const raw_member_t *raw = raw_member(p, source->file_id);
        size_t member;
        const nmf_operation_instance_t *dependency = nmf_instances_operation(p->instances, source->file_id, &member);
        if ((!raw || raw->body != c->body) &&
            (!dependency || member != 3 || p->candidates[dependency - p->instances->operations].body != c->body))
            return false;
    }
    bool aliased = source && source->class_id == NMO_CID_PARAMETERIN;
    if (aliased)
        source = bound_input(p, source, owner, type, &depth);
    if (!source)
        return false;
    *range = nmf_guid_equal(type, NMF_GUID_INT) ? (nmf_interval_t){INT32_MIN, INT32_MAX, false}
                                              : (nmf_interval_t){0, 1, false};
    if (source->class_id == NMO_CID_PARAMETERLOCAL) {
        const nmo_parameterlocal_state_t *local = source->state;
        const nmo_script_param_t *param = nmo_script_model_find_param(p->model, source->id);
        if (local->is_myself || !param || param->role != NMO_SCRIPT_PARAM_LOCAL ||
            (!aliased && param->owner_id != owner) ||
            !scalar_storage(&local->base, type))
            return false;
        int32_t value;
        if (!aliased && (c->selection || nmf_guid_equal(c->result, NMF_GUID_INT)) &&
            private_literal(p, source, owner, type, c->selection != NO_SELECTION, &value)) {
            *range = (nmf_interval_t){value, value, true};
            c->literal[slot] = true;
            c->value[slot] = value;
        }
        return true;
    }
    size_t member;
    const nmf_operation_instance_t *dependency = nmf_instances_operation(p->instances, source->file_id, &member);
    if (!dependency) {
        if (aliased) {
            const nmo_script_param_t *param = nmo_script_model_find_param(p->model, source->id);
            if (!param)
                return false;
            owner = param->owner_id;
        }
        return stored_output(p, source, owner, type);
    }
    if (member != 3)
        return false;
    const candidate_t *other = &p->candidates[dependency - p->instances->operations];
    if ((!aliased && (c->body != other->body || other->owner != owner || other->keep_ports)) ||
        !prove(p, dependency, depth + 1) || !nmf_guid_equal(type, other->result))
        return false;
    *range = other->range;
    return true;
}

static const nmf_operation_instance_t *int_operation_source(const projection_t *p,
                                                            const nmf_operation_instance_t *op,
                                                            size_t slot, nmf_operator_t expected)
{
    const nmo_object_t *source = wired_source(p, op, slot, NMF_GUID_INT);
    size_t member;
    const nmf_operation_instance_t *dependency =
        source ? nmf_instances_operation(p->instances, source->file_id, &member) : NULL;
    if (!dependency || member != 3)
        return NULL;
    const candidate_t *c = &p->candidates[op - p->instances->operations];
    const candidate_t *other = &p->candidates[dependency - p->instances->operations];
    return other->body == c->body && other->owner == c->owner &&
           other->operator == &nmf_wire_operators[expected] && nmf_guid_equal(other->result, NMF_GUID_INT)
               ? dependency : NULL;
}

/* Match the precise pulls of wire lowering: a - (a / b) * b.
 * Both occurrences of each operand must name the same pure source. */
static bool prove_remainder(projection_t *p, const nmf_operation_instance_t *sub, unsigned depth)
{
    const nmf_operation_instance_t *mul = int_operation_source(p, sub, 1, NMF_OP_MUL);
    const nmf_operation_instance_t *div = mul ? int_operation_source(p, mul, 0, NMF_OP_DIV) : NULL;
    if (!div || sub->sources[0] != div->sources[0] || mul->sources[1] != div->sources[1] ||
        !wired_source(p, sub, 0, NMF_GUID_INT) || !wired_source(p, mul, 1, NMF_GUID_INT) ||
        !prove(p, div, depth + 2))
        return false;

    candidate_t *c = &p->candidates[sub - p->instances->operations];
    const nmf_interval_t *ranges = p->candidates[div - p->instances->operations].input_ranges;
    if (nmf_remainder_bounds(ranges[0], ranges[1], &c->range) != NMF_REMAINDER_SAFE)
        return false;
    c->operator = &nmf_wire_operators[NMF_OP_MOD];
    c->remainder_product = mul;
    c->remainder_quotient = div;
    return true;
}

static bool private_helper(const projection_t *, const nmf_operation_instance_t *, uint32_t reader_file_id);

static bool prove_selection(projection_t *p, const nmf_operation_instance_t *op, unsigned depth)
{
    candidate_t *c = &p->candidates[op - p->instances->operations];
    const nmo_object_t *source = wired_source(p, op, 1, c->result);
    size_t member;
    const nmf_operation_instance_t *pair = source ? nmf_instances_operation(p->instances, source->file_id, &member) : NULL;
    if (!pair || member != 3 || c->keep_ports || !private_helper(p, pair, op->members[2]))
        return false;
    candidate_t *choices = &p->candidates[pair - p->instances->operations];
    if (choices->selection != CHOICES || choices->proof == RETAIN ||
        choices->body != c->body || choices->owner != c->owner || !nmf_guid_equal(c->result, choices->result))
        return false;
    nmf_interval_t condition, yes, no;
    if (!safe_input(p, op, 0, depth, &condition) ||
        !safe_input(p, pair, 0, depth + 1, &yes) || !safe_input(p, pair, 1, depth + 1, &no))
        return false;
    const int32_t low = yes.low < no.low ? yes.low : no.low;
    const int32_t high = yes.high > no.high ? yes.high : no.high;
    c->range = (nmf_interval_t){low, high, false};
    c->choices = pair;
    choices->hidden = true;
    return true;
}

static bool prove(projection_t *p, const nmf_operation_instance_t *op, unsigned depth)
{
    candidate_t *c = &p->candidates[op - p->instances->operations];
    if (c->proof != UNCHECKED || !c->body)
        return c->proof == LIFT;
    if (depth > PULL_DEPTH)
        return false;
    if (c->selection == CHOICES)
        return false; /* A deferred pair does not itself produce a value. */
    c->proof = CHECKING;
    if (c->selection == SELECT) {
        c->proof = prove_selection(p, op, depth) ? LIFT : RETAIN;
        return c->proof == LIFT;
    }
    if (p->version >= NMF_LIFT_WIRE_V3 && !c->keep_ports && c->operator == &nmf_wire_operators[NMF_OP_SUB] &&
        prove_remainder(p, op, depth)) {
        c->proof = LIFT;
        return true;
    }
    bool safe = true;
    nmf_interval_t *ranges = c->input_ranges;
    for (size_t k = 0; safe && k < op->input_count; k++)
        safe = safe_input(p, op, k, depth, &ranges[k]);
    if (safe && nmf_guid_equal(c->result, NMF_GUID_INT)) {
        nmf_operator_t op = (nmf_operator_t)(c->operator - nmf_wire_operators);
        int64_t low, high;
        safe = nmf_integer_bounds(op, ranges[0], ranges[1], &low, &high) &&
               low >= INT32_MIN && high <= INT32_MAX;
        if (safe)
            c->range = (nmf_interval_t){(int32_t)low, (int32_t)high, low == high};
    } else if (safe)
        c->range = (nmf_interval_t){0, 1, false};
    c->proof = safe ? LIFT : RETAIN;
    return safe;
}

/* Wire syntax replaces the operation's input ports. A shared input or an
 * independent reference to the operation still needs the native record. */
static bool owned_operation_ports(const projection_t *p, const nmf_operation_instance_t *op)
{
    const candidate_t *c = &p->candidates[op - p->instances->operations];
    nmo_object_id_t members[4];
    for (size_t i = 0; i < 4; i++) {
        const nmo_object_t *object = nmo_object_repository_find_by_file_id(p->repo, op->members[i]);
        if (!object)
            return false;
        members[i] = object->id;
    }
    for (size_t i = 0; i < 3; i++) {
        nmo_ref_edge_t *edges = NULL;
        size_t count = 0;
        if (nmo_ref_graph_get_object_edges(p->references, members[i], NMO_REF_DIR_INCOMING,
                                            &edges, &count) != NMO_OK)
            return false;
        for (size_t j = 0; j < count; j++) {
            const nmo_ref_edge_t *edge = &edges[j];
            const char *field = edge->field_path;
            if (!field)
                return false;
            if (i && edge->from == members[0] && !strcmp(field, i == 1 ? "in1" : "in2"))
                continue;
            if (!i && edge->from == c->owner &&
                (!strcmp(field, "operations") || !strncmp(field, "operations[", sizeof("operations[") - 1)))
                continue;
            if (!i && !strcmp(field, "owner") &&
                (edge->from == members[1] || edge->from == members[2] || edge->from == members[3]))
                continue;
            return false;
        }
    }
    return true;
}

static bool private_helper(const projection_t *p, const nmf_operation_instance_t *op,
                             uint32_t reader_file_id)
{
    const candidate_t *c = &p->candidates[op - p->instances->operations];
    const nmo_object_t *reader = saved(p, reader_file_id, NMO_CID_PARAMETERIN);
    return !c->keep_ports && reader && c->sole_reader == reader->id;
}

static void hide_remainder_helpers(projection_t *p)
{
    for (size_t i = 0; i < p->instances->operation_count; i++) {
        const candidate_t *c = &p->candidates[i];
        const nmf_operation_instance_t *product = c->remainder_product;
        const nmf_operation_instance_t *quotient = c->remainder_quotient;
        if (!product || !private_helper(p, product, p->instances->operations[i].members[2]))
            continue;
        p->candidates[product - p->instances->operations].hidden = true;
        if (private_helper(p, quotient, product->members[1]))
            p->candidates[quotient - p->instances->operations].hidden = true;
    }
}

static nmf_ast_name_t name(const char *text)
{
    return (nmf_ast_name_t){.text = {text, strlen(text)}};
}

static void use_wire(const projection_t *p, nmf_ast_expr_t *value)
{
    if (!value || value->kind != NMF_EXPR_PATH)
        return;
    const bool bare = !value->as.path.count;
    if (!bare && !port(value, "pout", 0))
        return;
    size_t member;
    const nmf_operation_instance_t *op = nmf_instances_operation(
        p->instances, operation_symbol(value->as.path.name.text), &member);
    const candidate_t *c = op ? &p->candidates[op - p->instances->operations] : NULL;
    if (c && c->proof == LIFT && !c->keep_ports && (bare ? member == 3 && c->selection == SELECT : !member)) {
        value->as.path.name = c->symbol;
        value->as.path.count = 0;
    }
}

static nmf_ast_expr_t *raw_operand(projection_t *p, uint32_t id, const candidate_t *c)
{
    const raw_member_t *raw = raw_member(p, id);
    nmf_ast_expr_t *value = nmf_arena_alloc(p->arena, sizeof(*value));
    if (!value)
        return NULL;
    value->kind = NMF_EXPR_PATH;
    if (raw && raw->body == c->body) {
        value->as.path.name = raw->symbol;
        use_wire(p, value);
    } else {
        const nmf_operation_instance_t *dep = nmf_instances_operation(p->instances, id, NULL);
        /* safe_input checked this operation is written as a wire in the same body. */
        value->as.path.name = p->candidates[dep - p->instances->operations].symbol;
    }
    return value;
}

static nmf_ast_expr_t *operand(projection_t *p, const nmf_operation_instance_t *op, size_t index)
{
    const candidate_t *c = &p->candidates[op - p->instances->operations];
    if (!c->literal[index]) {
        if (c->selection)
            return raw_operand(p, op->sources[index], c);
        use_wire(p, c->operands[index]);
        return c->operands[index];
    }
    const int32_t word = c->value[index];
    nmf_ast_value_t *value = nmf_arena_alloc(p->arena, sizeof(*value));
    nmf_ast_expr_t *expr = nmf_arena_alloc(p->arena, sizeof(*expr));
    if (!value || !expr)
        return NULL;
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = value};
    if (nmf_guid_equal(c->argument, NMF_GUID_BOOL)) {
        *value = (nmf_ast_value_t){.kind = NMF_VALUE_BOOL, .as.boolean = word != 0};
        return expr;
    }
    *value = (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED,
                               .as.unsigned_integer = word < 0 ? (uint64_t)-(int64_t)word : (uint64_t)word};
    if (word >= 0)
        return expr;
    nmf_ast_expr_t *negative = nmf_arena_alloc(p->arena, sizeof(*negative));
    if (negative)
        *negative = (nmf_ast_expr_t){.kind = NMF_EXPR_UNARY, .as.unary = {.op = '-', .operand = expr}};
    return negative;
}

static nmf_ast_expr_t *lift_expression(projection_t *p, const nmf_operation_instance_t *op)
{
    const candidate_t *c = &p->candidates[op - p->instances->operations];
    nmf_ast_expr_t *expr = nmf_arena_alloc(p->arena, sizeof(*expr));
    if (!expr)
        return NULL;
    if (c->selection == SELECT) {
        nmf_ast_expr_t *condition = operand(p, op, 0);
        nmf_ast_expr_t *yes = operand(p, c->choices, 0), *no = operand(p, c->choices, 1);
        if (!condition || !yes || !no)
            return NULL;
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL, .as.conditional = {condition, yes, no}};
        return expr;
    }
    const nmf_operation_instance_t *values = c->remainder_quotient ? c->remainder_quotient : op;
    nmf_ast_expr_t *left = operand(p, values, 0);
    if (!left)
        return NULL;
    const char *symbol = c->operator->symbol;
    if (c->operator->unary)
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_UNARY, .as.unary = {.op = symbol[0], .operand = left}};
    else {
        nmf_ast_expr_t *right = operand(p, values, 1);
        if (!right)
            return NULL;
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_BINARY, .as.binary = {.op = symbol, .left = left, .right = right}};
    }
    return expr;
}

static bool project_wire(projection_t *p, nmf_ast_record_t *record, const nmf_operation_instance_t *op,
                         const candidate_t *c)
{
    nmf_ast_expr_t *expr = lift_expression(p, op);
    nmf_ast_item_t *item = record->item ? record->item : nmf_arena_alloc(p->arena, sizeof(*item));
    if (!expr || !item)
        return false;
    item->kind = NMF_ITEM_WIRE;
    item->as.wire.name = record->symbol;
    item->as.wire.type = (nmf_ast_type_ref_t){.name = name(nmf_word_of_guid(c->result)->word)};
    item->as.wire.value = expr;
    record->item = item;
    record->data = NULL;
    record->object = name("wire");
    record->file_id = op->members[0];
    return true;
}

static void project_body(projection_t *p, nmf_ast_record_t *records, size_t *count, nmf_wire_lift_t *used)
{
    size_t out = 0;
    for (size_t i = 0; i < *count; i++) {
        nmf_ast_record_t record = records[i];
        nmf_ast_item_t *item = record.item;
        if (item && item->kind == NMF_ITEM_GRAPH)
            project_body(p, item->as.graph.records, &item->as.graph.record_count, used);
        if (item && item->kind == NMF_ITEM_CONNECT)
            use_wire(p, item->as.connect.from);
        if (item && item->kind == NMF_ITEM_OPERATION) {
            const nmf_operation_instance_t *op = named_operation(p, item->as.operation.name.text);
            const candidate_t *c = op ? &p->candidates[op - p->instances->operations] : NULL;
            if (c && c->hidden && c->body == records) {
                i += op->input_count;
                continue;
            }
            if (c && c->proof == LIFT && !c->keep_ports && c->body == records) {
                if (!project_wire(p, &record, op, c))
                    return;
                i += op->input_count;
                if (*used == NMF_LIFT_NONE)
                    *used = p->version > NMF_LIFT_WIRE_V4 ? NMF_LIFT_WIRE_V4 : p->version;
            }
        } else if (!item && record.data && p->version >= NMF_LIFT_WIRE_V5) {
            size_t member;
            const nmf_operation_instance_t *op = nmf_instances_operation(
                p->instances, operation_symbol(record.symbol.text), &member);
            const candidate_t *c = op ? &p->candidates[op - p->instances->operations] : NULL;
            if (c && c->selection && c->body == records && (c->hidden || c->proof == LIFT)) {
                if (member || c->hidden)
                    continue;
                if (!project_wire(p, &record, op, c))
                    return;
                *used = NMF_LIFT_WIRE_V5;
            }
        }
        records[out++] = record;
    }
    *count = out;
}

nmo_status_t nmf_lift_wires(nmf_ast_t *tree, const nmo_object_repository_t *repo,
                            const nmo_script_model_t *model, nmo_ref_graph_t *refs,
                            const nmf_instances_t *instances, nmf_wire_lift_t version, nmf_arena_t *arena)
{
    if (!refs || !instances)
        return NMO_OK;
    nmf_arena_t scratch = {0};
    nmf_instances_t view = {0};
    projection_t p = {.repo = repo, .model = model, .references = refs, .instances = instances,
                      .arena = arena, .version = version, .first_selection = instances->operation_count,
                      .raw_members = {.arena = &scratch, .same = same_raw_member}};
    nmo_status_t status = version >= NMF_LIFT_WIRE_V5 ? index_selections(&p, tree, &view) : NMO_OK;
    if (status != NMO_OK || !p.instances->operation_count)
        goto done;
    p.candidates = calloc(p.instances->operation_count, sizeof(*p.candidates));
    if (!p.candidates) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    for (size_t i = 0; i < tree->root_count; i++) {
        nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            index_operations(&p, root->as.script.records, root->as.script.record_count);
    }
    for (size_t i = 0; i < p.instances->operation_count; i++)
        classify(&p, &p.instances->operations[i]);
    for (size_t i = 0; i < p.instances->operation_count; i++)
        prove(&p, &p.instances->operations[i], 0);
    if (version >= NMF_LIFT_WIRE_V3)
        hide_remainder_helpers(&p);
    for (size_t i = 0; i < tree->root_count && !arena->failed; i++) {
        nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        nmf_wire_lift_t used = NMF_LIFT_NONE;
        project_body(&p, root->as.script.records, &root->as.script.record_count, &used);
        if (used) {
            nmf_ast_value_t *marker = nmf_arena_alloc(arena, sizeof(*marker));
            nmf_ast_attribute_t *attributes =
                nmf_arena_alloc(arena, (root->attribute_count + 1) * sizeof(*attributes));
            if (!marker || !attributes)
                break;
            *marker = (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = name(formats[used]).text};
            memcpy(attributes, root->attributes, root->attribute_count * sizeof(*attributes));
            attributes[root->attribute_count++] = (nmf_ast_attribute_t){name("lift"), marker};
            root->attributes = attributes;
        }
    }
done:
    free(p.candidates);
    free(view.operations);
    free(view.members);
    nmf_arena_release(&scratch);
    return arena->failed ? NMO_ERR_NOMEM : status;
}
