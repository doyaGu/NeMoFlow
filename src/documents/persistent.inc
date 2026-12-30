/* The editor saves objects in allocation runs, independently of graph
 * nesting or execution order. Keep only the breaks between consecutive
 * IDs. A node may own the immediately preceding objects in its run. */
typedef struct {
    uint32_t id;
    size_t pos;
} disk_id;

typedef struct {
    const uint32_t *ids;
    disk_id *sorted;
    size_t count;
    val **objects;
    unsigned char *occupied;
    nmf_arena_t *arena;
    val *bindings;
    const nmf_ast_t *source;
    const nmf_catalog_t *catalog;
} saved_file;

static int disk_cmp(const void *a, const void *b)
{
    uint32_t x = ((const disk_id *)a)->id, y = ((const disk_id *)b)->id;
    return (x > y) - (x < y);
}

static bool disk_init(saved_file *f, nmf_arena_t *a, const uint32_t *ids, size_t n)
{
    if (!n || n > UINT32_MAX)
        return false;
    *f = (saved_file){.ids = ids,
                      .count = n,
                      .arena = a,
                      .sorted = nmf_arena_alloc(a, n * sizeof(disk_id)),
                      .objects = nmf_arena_alloc(a, n * sizeof(val *)),
                      .occupied = nmf_arena_alloc(a, n)};
    if (a->failed)
        return false;
    for (size_t i = 0; i < n; ++i)
        f->sorted[i] = (disk_id){ids[i], i};
    qsort(f->sorted, n, sizeof(disk_id), disk_cmp);
    for (size_t i = 0; i < n; ++i)
        if (!f->sorted[i].id || (i && f->sorted[i - 1].id == f->sorted[i].id))
            return false;
    return true;
}

static size_t disk_pos(const saved_file *f, const val *id)
{
    if (!is(id, UNSIGNED) || id->as.unsigned_integer > UINT32_MAX)
        return SIZE_MAX;
    disk_id key = {(uint32_t)id->as.unsigned_integer, 0};
    disk_id *r = bsearch(&key, f->sorted, f->count, sizeof(key), disk_cmp);
    return r ? r->pos : SIZE_MAX;
}

static const val *persistent_item(const item *x)
{
    for (size_t i = 0; x->annotations && i < x->annotations->count; ++i)
        if (nmf_text_is(x->annotations->items[i].name.text, "persist"))
            return x->annotations->items[i].value;
    return NULL;
}

/* Object names here are private references, never inferred from a user
 * identifier. Drawings use file IDs to refer across sibling graphs. */
static val *disk_ref(saved_file *f, size_t i)
{
    char text[32];
    int n = snprintf(text, sizeof(text), "$saved.%u", (unsigned)f->ids[i]);
    return ref(f->arena, nmf_arena_text(f->arena, text, (size_t)n));
}

static val *saved_identity(saved_file *f, const val *id, const val *name, size_t packed, size_t pos)
{
    if (pos >= f->count || f->occupied[pos] || (name && !is(name, STRING) && !is(name, BYTES)))
        return NULL;
    val *v = make(f->arena, NMF_VALUE_RECORD, 14);
    if (!v)
        return NULL;
    f->occupied[pos] = 1;
    v->span = id ? id->span : name->span;
    put(v, "id", id);
    put(v, "name", name);
    put(v, "symbol", disk_ref(f, pos));
    if (!packed)
        put(v, "index", number(f->arena, pos));
    else if (id)
        f->objects[pos] = (val *)get(v, "symbol");
    return f->arena->failed ? NULL : v;
}

/* A packed instance owns its prototype's standard ports and parameters.
 * Only a different lane, a separately saved port or a parameter shared
 * with another declaration needs an explicit identity. */
typedef struct {
    nmf_prototype_info_t info;
    nmf_entry_t entry;
} saved_shape;

static saved_shape instance_shape(saved_file *f, const item *node)
{
    saved_shape shape = {0};
    if (node && node->kind == NMF_ITEM_NODE && f->catalog && f->catalog->slot) {
        const val *proto = resolve_prototype(f->arena, f->source, f->catalog, node);
        if (!describe_entry(f->catalog, proto, &shape.info, &shape.entry))
            return (saved_shape){0};
    }
    return shape;
}

/* An unannotated prototype instance follows its preceding sibling in
 * allocation order. No search for holes or dependence on the spelling of
 * its name. Extra records (constant feeders, dynamic ports) are explicit. */
static size_t private_width(const saved_shape *shape)
{
    size_t n = 0;
    for (int k = 0; k < NMF_SLOT_KINDS; ++k) {
        if (shape->info.slots[k] > UINT32_MAX - n)
            return 0;
        n += shape->info.slots[k];
    }
    return n;
}

static const val *next_instance(saved_file *f, const item *x, const val *previous)
{
    const val *spec = persistent_item(x), *id = get(previous, "id");
    if (spec || x->kind != NMF_ITEM_NODE || !is(id, UNSIGNED) || id->as.unsigned_integer >= UINT32_MAX)
        return spec;
    saved_shape shape = instance_shape(f, x);
    size_t n = private_width(&shape);
    if (!n || n >= UINT32_MAX - id->as.unsigned_integer)
        return NULL;
    val *result = make(f->arena, NMF_VALUE_RECORD, 2);
    if (result) {
        result->span = x->span;
        put(result, "id", number(f->arena, id->as.unsigned_integer + n + 1));
        put(result, "pack", number(f->arena, n));
    }
    return result;
}

static const val *name_interface(void *ctx, const item *x, const val *previous)
{
    return next_instance(ctx, x, previous);
}

bool nmf_document_names(nmf_ast_t *source, const nmf_catalog_t *catalog, nmf_readable_kept_t *out)
{
    saved_file f = {.source = source, .catalog = catalog, .arena = &source->arena};
    return nmf_readable_keep(source, f.arena, out, name_interface, &f);
}

static const char *port_label(saved_file *f, const saved_shape *shape, int output, size_t i)
{
    nmf_slot_kind_t kind = output ? NMF_SLOT_PULSE_OUT : NMF_SLOT_PULSE_IN;
    nmf_slot_info_t slot = {0};
    if (i >= shape->info.slots[kind] || f->catalog->slot(f->catalog->user, shape->entry, kind, i, &slot))
        return NULL;
    return slot.name;
}

static val *instance_slots(saved_file *f, const saved_shape *shape, size_t pos, size_t pack, const val *slots)
{
    val *result = slots ? copy_except(f->arena, slots, (const char *[]){"pins", "pouts", "locals", NULL}, 3)
                        : make(f->arena, NMF_VALUE_RECORD, 3);
    for (int k = NMF_SLOT_IN; k < NMF_SLOT_KINDS; k++) {
        const char *key = slot_list((nmf_slot_kind_t)k);
        const val *list = get(slots, key);
        if (list && !is(list, ARRAY))
            return NULL;
        if (!list && pack && shape->info.slots[k]) {
            size_t n = shape->info.slots[k];
            if (n > pack)
                return NULL;
            val *private = make(f->arena, NMF_VALUE_ARRAY, n);
            for (size_t i = 0; i < n; ++i) {
                char name[80];
                int len = snprintf(name, sizeof(name), "$saved.%u.%s.%zu", (unsigned)f->ids[pos], key, i);
                push(private, ref(f->arena, nmf_arena_text(f->arena, name, (size_t)len)));
            }
            list = private;
        }
        if (length(list))
            put(result, key, list);
    }
    return f->arena->failed ? NULL : result;
}

/* Graph allocation is links in physical order, inputs, outputs, graph.
 * A flow step connects the Cartesian product of its adjacent groups.
 * A choice starts each path with a single output, even for an empty arm. */
static size_t graph_edges(nmf_ast_items_t items, size_t limit)
{
    size_t n = 0;
    for (size_t i = 0; i < items.count; ++i) {
        const item *x = items.data[i];
        if (x->kind == NMF_ITEM_CONNECT) {
            if (++n > limit)
                return SIZE_MAX;
        } else if (x->kind == NMF_ITEM_FLOW) {
            const nmf_ast_expr_t *src = x->as.flow.source;
            size_t arms = x->as.flow.count;
            for (size_t j = 0; j < (arms ? arms : 1); ++j) {
                nmf_ast_route_t path = arms ? x->as.flow.choices[j].path : x->as.flow.path;
                size_t from = !arms && src->kind == NMF_EXPR_LIST ? src->as.list.count : 1;
                for (size_t k = 0; k < path.count; ++k) {
                    const nmf_ast_expr_t *step = path.steps[k];
                    size_t to = step->kind == NMF_EXPR_LIST ? step->as.list.count : 1;
                    if (from && to > (limit - n) / from)
                        return SIZE_MAX;
                    n += from * to;
                    from = to;
                }
            }
        }
    }
    return n;
}

static size_t graph_ports(const val *b)
{
    return length(get(b, "inputs")) + length(get(b, "outputs"));
}

static bool load_interface(saved_file *f, const item *node, const val *spec, nmf_text_t path, nmf_ast_items_t items)
{
    if (!is(spec, RECORD) || !path.data || length(f->bindings) == f->count)
        return false;
    const val *id = get(spec, "id"), *pack = get(spec, "pack"), *slots = get(spec, "slots");
    size_t pos = disk_pos(f, id);
    if (pos == SIZE_MAX ||
        (pack && (!is(pack, UNSIGNED) || !pack->as.unsigned_integer || pack->as.unsigned_integer > pos)) ||
        (slots && !is(slots, RECORD)))
        return false;
    size_t n = pack ? pack->as.unsigned_integer : 0;
    val *b = saved_identity(f, id, get(spec, "name"), n, pos);
    if (!b)
        return false;
    push(f->bindings, b);
    put(b, "instance", ref(f->arena, path));
    saved_shape shape = instance_shape(f, node);
    val *settings = instance_slots(f, &shape, pos, n, slots);
    if (!settings)
        return false;
    put(b, "settings", settings);
    put(b, "activity", get(spec, "activity"));
    size_t fields = 1 + !!pack + !!slots + !!get(spec, "name") + !!get(spec, "activity");
    size_t cursor = pos - n;
    bool graph = !node || node->kind == NMF_ITEM_GRAPH;
    size_t ports = graph_ports(spec), first = ports < f->ids[pos] ? f->ids[pos] - ports : 0;
    for (int k = 0; k < 3; k++) {
        const char *key = k == 2 ? "edges" : lane(k);
        const val *list = get(spec, key);
        if (list)
            ++fields;
        else if (k == 2 && graph) {
            size_t count = graph_edges(items, f->count);
            if (!count)
                continue;
            if (count >= first)
                return false;
            val *edges = make(f->arena, NMF_VALUE_ARRAY, count);
            for (size_t j = 0; j < count; ++j)
                push(edges, number(f->arena, first - count + j));
            list = edges;
        } else if (k != 2 && n && shape.info.slots[k]) {
            if (shape.info.slots[k] > n)
                return false;
            val *ports = make(f->arena, NMF_VALUE_ARRAY, shape.info.slots[k]);
            for (size_t i = 0; i < shape.info.slots[k]; ++i) {
                const char *label = port_label(f, &shape, k, i);
                if (!label)
                    return false;
                push(ports, string_value(f->arena, label));
            }
            list = ports;
        } else
            continue;
        if (k != 2 && is(list, ARRAY) && !length(list))
            continue;
        if (k == 2 && is(list, RECORD)) {
            const val *start = get(list, "first"), *count = get(list, "count");
            if (list->as.record.count != 2 || !is(start, UNSIGNED) || !is(count, UNSIGNED) ||
                start->as.unsigned_integer > UINT32_MAX || count->as.unsigned_integer > f->count)
                return false;
            val *edges = make(f->arena, NMF_VALUE_ARRAY, count->as.unsigned_integer);
            for (size_t j = 0; j < count->as.unsigned_integer; ++j)
                push(edges, number(f->arena, start->as.unsigned_integer + j));
            list = edges;
        }
        if (!length(list))
            return false;
        val *dest = make(f->arena, NMF_VALUE_ARRAY, length(list));
        put(b, k == 2 ? "routes" : key, dest);
        each(i, list)
        {
            const val *v = at(list, i);
            const val *key_id = is(v, UNSIGNED) ? v : get(v, "id");
            const val *name = (is(v, STRING) || is(v, BYTES)) ? v : get(v, "name");
            const val *current = get(v, "current_delay"), *initial = get(v, "initial_delay");
            const val *path = get(v, "path"), *policy = get(v, "pending");
            size_t extra = k == 2 ? !!current + !!initial + !!path + !!policy : !!get(v, "flags");
            if (is(v, RECORD) && v->as.record.count != !!key_id + !!name + extra)
                return false;
            if (graph && k != 2 && !key_id && first)
                key_id = number(f->arena, first + (k ? length(get(spec, "inputs")) : 0) + i);
            if (k != 2 && !name && is(v, UNSIGNED)) {
                const char *label = port_label(f, &shape, k, i);
                if (label)
                    name = string_value(f->arena, label);
            }
            if (k == 2 && !name)
                name = string_value(f->arena, "");
            if (!name || (!key_id && (k == 2 || cursor == pos)))
                return false;
            val *row = saved_identity(f, key_id, name, !key_id, key_id ? disk_pos(f, key_id) : cursor++);
            if (!row)
                return false;
            if (k != 2)
                put(row, "flags", get(v, "flags"));
            else if (extra) {
                put(row, "path", path);
                put(row, "pending", policy);
                put(row, "current_delay", current);
                put(row, "initial_delay", initial);
            }
            push(dest, row);
        }
    }
    if (fields != spec->as.record.count || f->arena->failed)
        return false;
    for (; cursor < pos; ++cursor) {
        if (f->occupied[cursor])
            return false;
        f->occupied[cursor] = 2;
    }
    const val *previous = NULL;
    for (size_t i = 0; i < items.count; ++i) {
        const item *x = items.data[i];
        if (x->kind != NMF_ITEM_GRAPH && x->kind != NMF_ITEM_NODE)
            continue;
        const val *child = next_instance(f, x, previous);
        previous = child;
        if (child && !load_interface(f, x, child, nmf_ref_join(f->arena, path, item_name(x)->text),
                                     x->kind == NMF_ITEM_GRAPH ? x->as.graph.items : (nmf_ast_items_t){0}))
            return false;
    }
    return true;
}

typedef struct {
    nmf_text_t key;
    size_t pos;
} drawn_ref;

/* A drawing may refer to a behavior, a pulse or a wire. Other references
 * (parameters and ordinary objects) keep their source names. */
static val *drawing(saved_file *f, const val *v, const nmf_set_t *names)
{
    nmf_arena_t *a = f->arena;
    if (names && is(v, REF)) {
        const drawn_ref *r = nmf_set_find(names, nmf_hash_text(v->as.text), &v->as.text);
        if (r) {
            val *target = make(a, NMF_VALUE_RECORD, 1);
            put(target, "ref", number(a, f->ids[r->pos]));
            return target;
        }
    }
    if (!names && is(v, RECORD) && get(v, "ref")) {
        size_t pos = disk_pos(f, get(v, "ref"));
        if (v->as.record.count != 1 || pos >= f->count || f->occupied[pos] != 1)
            return NULL;
        return disk_ref(f, pos);
    }
    if (!is(v, ARRAY) && !is(v, RECORD))
        return (val *)v;
    bool list = is(v, ARRAY);
    size_t count = list ? length(v) : v->as.record.count;
    val *r = make(a, v->kind, count);
    if (!r)
        return NULL;
    r->span = v->span;
    for (size_t i = 0; i < count; ++i) {
        val *child = drawing(f, list ? at(v, i) : v->as.record.fields[i].value, names);
        if (!child)
            return NULL;
        if (list)
            push(r, child);
        else {
            nmf_ast_field_t field = v->as.record.fields[i];
            field.value = child;
            r->as.record.fields[r->as.record.count++] = field;
        }
    }
    return r;
}

static bool load_editor(saved_file *f, const val *editor, bool save_empty)
{
    if (!is(editor, ARRAY))
        return false;
    val **nodes = nmf_arena_alloc(f->arena, f->count * sizeof(val *));
    if (!nodes)
        return false;
    each(i, f->bindings)
    {
        val *b = at(f->bindings, i);
        nodes[disk_pos(f, get(b, "id"))] = b;
    }
    each(i, editor)
    {
        const val *v = at(editor, i);
        size_t pos = disk_pos(f, is(v, UNSIGNED) ? v : get(v, "id"));
        if (pos >= f->count || !nodes[pos] || get(nodes[pos], "layout"))
            return false;
        if (is(v, UNSIGNED)) {
            put(nodes[pos], "layout", make(f->arena, NMF_VALUE_NONE, 0));
            continue;
        }
        val *parts;
        if (get(v, "drawings")) {
            if (v->as.record.count != 2)
                return false;
            parts = drawing(f, get(v, "drawings"), NULL);
        } else {
            if (v->as.record.count != 3 || !get(v, "position") || !get(v, "size"))
                return false;
            val *box = make(f->arena, NMF_VALUE_RECORD, 9);
            put(box, "node", disk_ref(f, pos));
            put(box, "style", number(f->arena, 512));
            put(box, "index", number(f->arena, 1));
            put(box, "position", get(v, "position"));
            put(box, "size", get(v, "size"));
            val *zero = make(f->arena, NMF_VALUE_ARRAY, 2);
            push(zero, number(f->arena, 0));
            push(zero, number(f->arena, 0));
            put(box, "expanded", zero);
            put(box, "routes", make(f->arena, NMF_VALUE_ARRAY, 0));
            put(box, "operations", make(f->arena, NMF_VALUE_ARRAY, 0));
            put(box, "comments", make(f->arena, NMF_VALUE_ARRAY, 0));
            parts = make(f->arena, NMF_VALUE_ARRAY, 1);
            push(parts, box);
        }
        if (f->arena->failed || !length(parts))
            return false;
        put(nodes[pos], "layout", parts);
    }
    each(i, f->bindings)
    {
        val *b = at(f->bindings, i);
        if (save_empty && !get(b, "layout"))
            put(b, "layout", make(f->arena, NMF_VALUE_NONE, 0));
    }
    return !f->arena->failed;
}

/* Dense files partition the allocation space at each run start. The
 * numeric successor determines the end, independently of visit order. */
static const val *allocation_ranges(lowering *l, const val *doc, const val *ranges)
{
    const val *max = get(doc, "max_id");
    if (ranges && (!length(ranges) || !is(at(ranges, 0), UNSIGNED)))
        return ranges;
    if (!is(max, UNSIGNED) || !max->as.unsigned_integer || max->as.unsigned_integer > UINT32_MAX)
        return NULL;
    size_t n = ranges ? length(ranges) : 1;
    disk_id *starts = nmf_arena_alloc(l->arena, n * sizeof(*starts));
    val *runs = make(l->arena, NMF_VALUE_ARRAY, n);
    if (!starts || !runs)
        return NULL;
    runs->span = ranges ? ranges->span : doc->span;
    runs->as.array.count = n;
    for (size_t i = 0; i < n; ++i) {
        const val *v = ranges ? at(ranges, i) : number(l->arena, 1);
        if (!is(v, UNSIGNED) || !v->as.unsigned_integer || v->as.unsigned_integer > max->as.unsigned_integer)
            return NULL;
        starts[i] = (disk_id){(uint32_t)v->as.unsigned_integer, i};
    }
    qsort(starts, n, sizeof(*starts), disk_cmp);
    for (size_t i = 0; i < n; ++i) {
        if (i && starts[i - 1].id == starts[i].id)
            return NULL;
        val *run = make(l->arena, NMF_VALUE_ARRAY, 2);
        if (!run)
            return NULL;
        run->span = ranges ? at(ranges, starts[i].pos)->span : doc->span;
        push(run, number(l->arena, starts[i].id));
        push(run, number(l->arena, i + 1 < n ? starts[i + 1].id - 1 : max->as.unsigned_integer));
        at(runs, starts[i].pos) = run;
    }
    return l->arena->failed ? NULL : runs;
}

static bool restore_persistent(lowering *l)
{
    const nmf_ast_t *a = l->source;
    const val *doc = l->document->as.object.fields, *ranges = get(doc, "id_ranges");
    size_t scripts = 0;
    for (size_t i = 0; i < a->root_count; ++i)
        if (a->roots[i]->kind == NMF_ROOT_SCRIPT && nmf_ast_attribute(a->roots[i], "persist"))
            scripts++;
    if (!scripts && !ranges)
        return true;
    ranges = allocation_ranges(l, doc, ranges);
    if (!ranges)
        return reject(l, doc->span, "expected distinct allocation starts within max_id");
    if (!scripts || !length(ranges) || get(doc, "script_bindings") || get(doc, "object_order") || get(doc, "layout"))
        return reject(l, doc->span, "expected persistent scripts and id_ranges without native binding tables");
    /* Bound expansion by the source, including omitted prototype slots.
     * Count before allocating, even for a single enormous range. */
    size_t count = 0;
    each(i, ranges)
    {
        const val *r = at(ranges, i);
        if (length(r) != 2 || !is(at(r, 0), UNSIGNED) || !is(at(r, 1), UNSIGNED))
            return reject(l, r->span, "expected an inclusive [first, last] file ID range");
        uint64_t lo = at(r, 0)->as.unsigned_integer, hi = at(r, 1)->as.unsigned_integer;
        if (!lo || hi > UINT32_MAX || hi < lo || hi - lo + 1 > l->entry->source.size - count)
            return reject(l, r->span, "invalid or excessive file ID range");
        count += hi - lo + 1;
    }
    uint32_t *ids = nmf_arena_alloc(l->arena, count * sizeof(uint32_t));
    if (!ids)
        return false;
    size_t cursor = 0;
    each(i, ranges)
    {
        const val *r = at(ranges, i);
        for (uint64_t id = at(r, 0)->as.unsigned_integer; id <= at(r, 1)->as.unsigned_integer; ++id)
            ids[cursor++] = (uint32_t)id;
    }
    saved_file f;
    if (!disk_init(&f, l->arena, ids, count))
        return reject(l, ranges->span, "overlapping file ID ranges");
    f.source = l->entry;
    f.catalog = l->st->native_catalog;
    f.bindings = make(l->arena, NMF_VALUE_ARRAY, count);
    for (size_t i = 0; i < a->root_count; ++i) {
        const root *r = a->roots[i];
        if (r->kind != NMF_ROOT_SCRIPT)
            continue;
        const nmf_ast_attribute_t *spec = nmf_ast_attribute(r, "persist");
        if (spec && !load_interface(&f, NULL, spec->value, r->name.text, r->as.script.items))
            return reject(l, spec->value->span, "invalid saved interface, duplicate or misplaced file ID");
    }
    const val *empty = get(doc, "empty_drawings");
    if (empty && (!is(empty, BOOL) || !get(doc, "editor")))
        return reject(l, empty->span, "expected empty_drawings flag with editor");
    if (get(doc, "editor") && !load_editor(&f, get(doc, "editor"), empty && empty->as.boolean))
        return reject(l, get(doc, "editor")->span, "invalid drawing, duplicate or unknown editor object");
    for (size_t i = 0; i < a->root_count; ++i) {
        const root *r = a->roots[i];
        if (r->kind != NMF_ROOT_OBJECT)
            continue;
        size_t pos = disk_pos(&f, get(r->as.object.fields, "id"));
        if (pos >= count || f.occupied[pos] == 1)
            return reject(l, r->span, "unknown or duplicate persistent object ID");
        if (!f.occupied[pos])
            f.objects[pos] = ref(l->arena, r->name.text);
        f.occupied[pos] = 1;
    }
    val *order = make(l->arena, NMF_VALUE_ARRAY, count);
    for (size_t i = 0; i < count; ++i) {
        if (!f.occupied[i])
            return reject(l, ranges->span, "unclaimed file ID in id_ranges");
        push(order, f.objects[i]);
    }
    val *fields = copy_except(l->arena, doc, (const char *[]){"editor", "empty_drawings", "id_ranges", NULL}, 2);
    put(fields, "script_bindings", f.bindings);
    put(fields, "object_order", order);
    if (l->arena->failed)
        return false;
    l->document->as.object.fields = fields;
    l->expected_ids = ids;
    l->expected_count = count;
    return true;
}
