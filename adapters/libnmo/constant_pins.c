#include "constant_pins.h"
#include "src/language/literal.h"
#include "src/model/set.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include <stdlib.h>
#include <string.h>

/* How the file uses a local: the inputs that read it, and whether an output
 * writes it. */
typedef struct use {
    nmo_object_id_t id;
    uint32_t readers;
    bool written;
} use_t;

/* The references to a name in one graph's records. */
typedef struct mention {
    nmf_text_t name;
    size_t count;
    size_t link; /* The record of the last link that names it as its source. */
    bool source;
} mention_t;

/* A native node record of one graph, by its name. */
typedef struct named_node {
    nmf_text_t name;
    size_t record;
} named_node_t;

/* A local to fold, into node record `node` at pin `index`. */
typedef struct fold {
    size_t node, local, link;
    nmf_ast_pin_value_t value;
} fold_t;

typedef struct folding {
    nmf_ast_t *tree;
    const nmo_object_repository_t *repo;
    const uint32_t *only;
    size_t only_count;
    nmf_arena_t scratch;
    nmf_set_t uses;
} folding_t;

static bool same_use(const void *a, const void *b)
{
    return ((const use_t *)a)->id == ((const use_t *)b)->id;
}

static use_t *use_of(folding_t *f, nmo_object_id_t id, bool add)
{
    const use_t key = {.id = id};
    use_t *found = (use_t *)nmf_set_find(&f->uses, nmf_hash_u32(id), &key);
    if (found || !add)
        return found;
    use_t *entry = nmf_arena_alloc(&f->scratch, sizeof(*entry));
    if (!entry)
        return NULL;
    *entry = key;
    return nmf_set_add(&f->uses, nmf_hash_u32(id), entry) ? entry : NULL;
}

static nmo_status_t count_uses(folding_t *f)
{
    const size_t count = nmo_object_repository_get_count(f->repo);
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(f->repo, i);
        if (!object || !object->state)
            continue;
        if (object->class_id == NMO_CID_PARAMETERIN) {
            const nmo_parameterin_state_t *in = object->state;
            const nmo_object_id_t source = nmo_ref_runtime_id(&in->source);
            if (!source)
                continue;
            use_t *use = use_of(f, source, true);
            if (!use)
                return NMO_ERR_NOMEM;
            use->readers++;
        } else if (object->class_id == NMO_CID_PARAMETEROUT) {
            const nmo_parameterout_state_t *out = object->state;
            for (uint32_t k = 0; k < out->destination_count; k++) {
                use_t *use = use_of(f, nmo_parameterout_destination_id(out, k), true);
                if (!use)
                    return NMO_ERR_NOMEM;
                use->written = true;
            }
        }
    }
    return NMO_OK;
}

static bool wanted(const folding_t *f, uint32_t file_id)
{
    if (!f->only)
        return true;
    size_t low = 0, high = f->only_count;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (f->only[middle] < file_id)
            low = middle + 1;
        else
            high = middle;
    }
    return low < f->only_count && f->only[low] == file_id;
}

static nmo_status_t mention(nmf_set_t *mentions, nmf_arena_t *arena, const nmf_ast_expr_t *e, size_t link,
                            bool source)
{
    nmf_text_t name;
    if (!nmf_ast_endpoint_name(e, &name))
        return NMO_OK;
    mention_t key = {.name = name};
    mention_t *found = (mention_t *)nmf_set_find(mentions, nmf_hash_text(name), &key);
    if (!found) {
        if (!(found = nmf_arena_alloc(arena, sizeof(*found))))
            return NMO_ERR_NOMEM;
        *found = key;
        if (!nmf_set_add(mentions, nmf_hash_text(name), found))
            return NMO_ERR_NOMEM;
    }
    found->count++;
    found->link = link;
    found->source = source;
    return NMO_OK;
}

/* `Node.pin[k]`: the node's name and k. */
static bool pin_endpoint(const nmf_ast_expr_t *e, nmf_text_t *node, uint32_t *index)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_PORT ||
        !nmf_text_is(e->as.path.postfix[0].as.port.lane.text, "pin"))
        return false;
    const nmf_ast_expr_t *at = e->as.path.postfix[0].as.port.index;
    const nmf_ast_value_t *v = at && at->kind == NMF_EXPR_VALUE ? at->as.value : NULL;
    if (!v || v->kind != NMF_VALUE_UNSIGNED || v->as.unsigned_integer > UINT32_MAX)
        return false;
    *node = e->as.path.name.text;
    *index = (uint32_t)v->as.unsigned_integer;
    return true;
}

static const nmo_object_t *object(const nmo_object_repository_t *repo, nmo_object_id_t id, uint32_t class_id)
{
    const nmo_object_t *found = id ? nmo_object_repository_find_by_id(repo, id) : NULL;
    return found && found->class_id == class_id && found->state ? found : NULL;
}

/* Whether `name` is the role key NeMoFlow saves the value of pin `index`
 * of a node under: ".../node:.../pin[index]/<type>/value". */
static bool pin_value_key(const char *name, uint32_t index)
{
    const char *pin = NULL;
    for (const char *at = strstr(name, "/pin["); at; at = strstr(at + 1, "/pin["))
        pin = at;
    if (!pin || !strstr(name, "/node:") || strstr(name, "/node:") > pin)
        return false;
    char *end = NULL;
    const unsigned long k = strtoul(pin + 5, &end, 10);
    if (end == pin + 5 || k != index || *end != ']' || end[1] != '/')
        return false;
    const char *type = end + 2, *slash = strchr(type, '/');
    return slash && slash > type && !strcmp(slash, "/value");
}

/* Whether a local the file holds may be written as the `with` value of pin
 * `index` of the node saved as `node_id`; the pin goes to `value`. */
static bool foldable(folding_t *f, uint32_t local_id, uint32_t node_id, uint32_t index,
                     nmf_ast_pin_value_t *value)
{
    const nmo_object_t *local = nmo_object_repository_find_by_file_id(f->repo, local_id);
    const nmo_object_t *node = nmo_object_repository_find_by_file_id(f->repo, node_id);
    if (!local || local->class_id != NMO_CID_PARAMETERLOCAL || !local->state || !local->name ||
        !node || node->class_id != NMO_CID_BEHAVIOR || !node->state)
        return false;
    const nmo_parameterlocal_state_t *state = local->state;
    const use_t *use = use_of(f, local->id, false);
    if (state->is_setting || state->is_myself || !use || use->readers != 1 || use->written)
        return false;
    const nmo_behavior_state_t *behavior = node->state;
    if (index >= behavior->in_parameters.count)
        return false;
    const nmo_object_t *pin =
        object(f->repo, nmo_behavior_ref_array_get_id(&behavior->in_parameters, index), NMO_CID_PARAMETERIN);
    if (!pin || !pin->name || (strcmp(pin->name, local->name) && !pin_value_key(local->name, index)))
        return false;
    const nmo_parameterin_state_t *in = pin->state;
    if (nmo_ref_runtime_id(&in->source) != local->id || !nmo_guid_equals(in->type_guid, state->base.type_guid))
        return false;
    /* By name where the node's pin names tell its pins apart. */
    const nmf_text_t name = {pin->name, strlen(pin->name)};
    bool unique = name.size && nmf_literal_valid_utf8(name) && !memchr(name.data, '\0', name.size);
    for (size_t i = 0; unique && i < behavior->in_parameters.count; i++) {
        const nmo_object_t *other = i == index ? NULL
            : object(f->repo, nmo_behavior_ref_array_get_id(&behavior->in_parameters, i), NMO_CID_PARAMETERIN);
        unique = !other || !other->name || strcmp(other->name, pin->name);
    }
    value->file_id = local_id;
    value->index = index;
    value->pin = (nmf_ast_name_t){0};
    if (unique) {
        value->pin.text = nmf_arena_text(&f->tree->arena, name.data, name.size);
        if (!value->pin.text.data)
            return false;
    }
    return true;
}

static int by_node_and_pin(const void *a, const void *b)
{
    const fold_t *x = a, *y = b;
    if (x->node != y->node)
        return x->node < y->node ? -1 : 1;
    return x->value.index < y->value.index ? -1 : x->value.index > y->value.index;
}

static nmo_status_t fold_records(folding_t *f, nmf_ast_record_t *records, size_t *count);

static nmo_status_t fold_nested(folding_t *f, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        nmf_ast_item_t *item = records[i].item;
        if (item && item->kind == NMF_ITEM_GRAPH && !records[i].region_lift)
            NMO_RETURN_IF_ERROR(fold_records(f, item->as.graph.records, &item->as.graph.record_count));
    }
    return NMO_OK;
}

static nmo_status_t fold_records(folding_t *f, nmf_ast_record_t *records, size_t *count)
{
    NMO_RETURN_IF_ERROR(fold_nested(f, records, *count));
    nmf_set_t mentions = {.arena = &f->scratch, .same = nmf_set_same_text};
    nmf_set_t nodes = {.arena = &f->scratch, .same = nmf_set_same_text};
    for (size_t i = 0; i < *count; i++) {
        const nmf_ast_record_t *record = &records[i];
        const nmf_ast_item_t *item = record->item;
        if (item && item->kind == NMF_ITEM_CONNECT) {
            NMO_RETURN_IF_ERROR(mention(&mentions, &f->scratch, item->as.connect.from, i, true));
            NMO_RETURN_IF_ERROR(mention(&mentions, &f->scratch, item->as.connect.to, i, false));
        } else if (item && item->kind == NMF_ITEM_EXPOSE)
            NMO_RETURN_IF_ERROR(mention(&mentions, &f->scratch, item->as.expose.parameter, i, false));
        else if (!item && !record->data && record->type.count && record->file_id) {
            named_node_t *node = nmf_arena_alloc(&f->scratch, sizeof(*node));
            if (!node)
                return NMO_ERR_NOMEM;
            *node = (named_node_t){record->symbol.text, i};
            if (!nmf_set_add(&nodes, nmf_hash_text(node->name), node))
                return NMO_ERR_NOMEM;
        }
    }
    fold_t *folds = NULL;
    size_t fold_count = 0, fold_capacity = 0;
    for (size_t i = 0; i < *count; i++) {
        const nmf_ast_record_t *record = &records[i];
        const nmf_ast_item_t *item = record->item;
        if (!item || item->kind != NMF_ITEM_PORT || item->as.port.pulse ||
            item->as.port.lane != NMF_PORT_LOCAL || !item->as.port.value || !record->file_id ||
            !wanted(f, record->file_id))
            continue;
        const mention_t key = {.name = record->symbol.text};
        const mention_t *used = nmf_set_find(&mentions, nmf_hash_text(key.name), &key);
        nmf_text_t node_name;
        uint32_t index;
        if (!used || used->count != 1 || !used->source ||
            !pin_endpoint(records[used->link].item->as.connect.to, &node_name, &index))
            continue;
        const named_node_t node_key = {.name = node_name};
        const named_node_t *node = nmf_set_find(&nodes, nmf_hash_text(node_name), &node_key);
        if (!node)
            continue;
        fold_t fold = {.node = node->record, .local = i, .link = used->link};
        if (!foldable(f, record->file_id, records[node->record].file_id, index, &fold.value))
            continue;
        fold.value.value = item->as.port.value;
        if (fold_count == fold_capacity) {
            fold_capacity = fold_capacity ? fold_capacity * 2 : 8;
            fold_t *grown = nmf_arena_alloc(&f->scratch, fold_capacity * sizeof(*grown));
            if (!grown)
                return NMO_ERR_NOMEM;
            if (fold_count)
                memcpy(grown, folds, fold_count * sizeof(*grown));
            folds = grown;
        }
        folds[fold_count++] = fold;
    }
    if (!fold_count)
        return NMO_OK;
    qsort(folds, fold_count, sizeof(*folds), by_node_and_pin);
    bool *removed = nmf_arena_alloc(&f->scratch, *count * sizeof(*removed));
    if (!removed)
        return NMO_ERR_NOMEM;
    memset(removed, 0, *count * sizeof(*removed));
    for (size_t i = 0; i < fold_count;) {
        size_t end = i;
        while (end < fold_count && folds[end].node == folds[i].node)
            end++;
        nmf_ast_pin_value_t *values = nmf_arena_alloc(&f->tree->arena, (end - i) * sizeof(*values));
        if (!values)
            return NMO_ERR_NOMEM;
        for (size_t k = i; k < end; k++) {
            values[k - i] = folds[k].value;
            removed[folds[k].local] = removed[folds[k].link] = true;
        }
        records[folds[i].node].pin_values = values;
        records[folds[i].node].pin_value_count = end - i;
        i = end;
    }
    size_t kept = 0;
    for (size_t i = 0; i < *count; i++)
        if (!removed[i])
            records[kept++] = records[i];
    *count = kept;
    return NMO_OK;
}

nmo_status_t nmf_libnmo_fold_constants(nmf_ast_t *tree, const nmo_object_repository_t *repo,
                                       const uint32_t *only, size_t count)
{
    if (!tree || !repo)
        return NMO_ERR_INVALID_ARGUMENT;
    if (only && !count)
        return NMO_OK;
    folding_t f = {.tree = tree, .repo = repo, .only = only, .only_count = count};
    f.uses = (nmf_set_t){.arena = &f.scratch, .same = same_use};
    nmo_status_t status = count_uses(&f);
    for (size_t i = 0; status == NMO_OK && i < tree->root_count; i++) {
        nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            status = fold_records(&f, root->as.script.records, &root->as.script.record_count);
    }
    nmf_arena_release(&f.scratch);
    return status;
}

typedef struct ids {
    uint32_t *items;
    size_t count, capacity;
} ids_t;

static nmo_status_t collect(ids_t *ids, const nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_record_t *record = &records[i];
        if (record->item && record->item->kind == NMF_ITEM_GRAPH)
            NMO_RETURN_IF_ERROR(collect(ids, record->item->as.graph.records, record->item->as.graph.record_count));
        for (size_t k = 0; k < record->pin_value_count; k++) {
            if (ids->count == ids->capacity) {
                const size_t capacity = ids->capacity ? ids->capacity * 2 : 16;
                uint32_t *grown = realloc(ids->items, capacity * sizeof(*grown));
                if (!grown)
                    return NMO_ERR_NOMEM;
                ids->items = grown;
                ids->capacity = capacity;
            }
            ids->items[ids->count++] = record->pin_values[k].file_id;
        }
    }
    return NMO_OK;
}

static int by_id(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

nmo_status_t nmf_libnmo_folded_locals(const nmf_ast_t *source, uint32_t **out, size_t *count)
{
    ids_t ids = {0};
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; status == NMO_OK && i < source->root_count; i++) {
        const nmf_ast_root_t *root = source->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            status = collect(&ids, root->as.script.records, root->as.script.record_count);
    }
    if (status != NMO_OK) {
        free(ids.items);
        return status;
    }
    if (ids.count > 1)
        qsort(ids.items, ids.count, sizeof(*ids.items), by_id);
    *out = ids.items;
    *count = ids.count;
    return NMO_OK;
}
