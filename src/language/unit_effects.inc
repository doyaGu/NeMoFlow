/* Interface effects are collected on the linked, unspecialized tree. A
 * binding is an edge, never a read. Follow only the queried member back
 * through the caller. Thus mutually importing files and two-way graph
 * wiring don't cause recursive expansion of unrelated members. */
#include "block_effects.h"
#include "operation.h"
#include "static.h"
#include "literal.h"
#include <stdlib.h>

typedef struct {
    linker_t *link;
    nmf_effects_t *out;
    const char *module, *definition;
    const expr_t *len_operand;
    size_t work, limit;
    bool synchronous, events;
} summary_t;

typedef struct effect_scope {
    summary_t *summary;
    const struct effect_scope *parent, *lexical;
    const root_t *block;
    nmf_ast_items_t items;
    nmf_ast_arguments_t args;
    nmf_dependencies_t inputs;
    const char *path;
    size_t unit;
} effect_scope_t;

typedef struct {
    const char *role, *name;
} effect_target_t;

static const char *effect_text(summary_t *s, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    size_t n;
    char *tmp = nmf_vformat(format, args, &n);
    va_end(args);
    const char *text = tmp ? nmf_arena_text(s->link->arena, tmp, n).data : NULL;
    free(tmp);
    if (text)
        return text;
    s->link->status = NMF_OUT_OF_MEMORY;
    return "?";
}

/* A quoted name containing a dot is one component, even in the public
 * view. Never merge it with a nested path or split an escaped tab into
 * another column. */
static const char *effect_name(summary_t *s, nmf_text_t name)
{
    if (nmf_literal_word(name))
        return name.data;
    nmf_buffer_t b = {0};
    nmf_literal_write_string(&b, name);
    const char *result = b.failed ? NULL : nmf_arena_text(s->link->arena, b.data, b.size).data;
    free(b.data);
    if (!result)
        s->link->status = NMF_OUT_OF_MEMORY;
    return result ? result : "?";
}

static const char *effect_path(summary_t *s, const char *prefix, nmf_text_t name)
{
    if (!name.size)
        return prefix;
    const char *part = effect_name(s, name);
    return prefix ? effect_text(s, "%s.%s", prefix, part) : part;
}

/* Use the linked namespace, including module aliases in the callee's
 * file, even when the same template is used by two different modules. */
static const root_t *effect_block(const effect_scope_t *f, nmf_ast_type_name_t type, size_t *unit)
{
    linker_t *l = f->summary->link;
    *unit = f->unit;
    if (type.count == 2 && !nmf_text_is(type.segments[0].text, "file")) {
        for (size_t i = 0; i < l->files->import_count; ++i) {
            const nmf_import_t *p = l->files->imports + i;
            if (p->from == f->unit && nmf_text_is(type.segments[0].text, p->alias)) {
                *unit = p->to;
                return lookup(l, *unit, type.segments[1].text, BLOCK);
            }
        }
        return NULL;
    }
    if (!type.count || type.count > 2)
        return NULL;
    nmf_text_t key = type.segments[type.count - 1].text;
    if (type.count == 1)
        for (size_t i = 0; i < f->items.count; ++i) {
            const nmf_ast_item_t *v = f->items.data[i];
            if (v->kind == NMF_ITEM_DECLARATION && v->as.definition->kind == NMF_ROOT_BLOCK &&
                nmf_text_equal(key, v->as.definition->name.text))
                return v->as.definition;
        }
    return lookup(l, *unit, key, BLOCK);
}

static effect_scope_t effect_child(const effect_scope_t *f, const nmf_ast_item_t *v)
{
    const name_t *n = nmf_ast_item_name(v);
    effect_scope_t child = {.summary = f->summary, .unit = f->unit, .parent = f,
        .path = n ? effect_path(f->summary, f->path, n->text) : f->path};
    if (v->kind == NMF_ITEM_NODE) {
        child.block = effect_block(f, v->as.node.type, &child.unit);
        if (child.block)
            child.items = child.block->as.block.items;
        child.args = v->as.node.arguments;
    } else if (v->kind == NMF_ITEM_GRAPH) {
        child.items = v->as.graph.items;
        child.inputs = v->as.graph.bindings;
        child.args = v->as.graph.arguments;
    }
    return child;
}

static const expr_t *effect_actual(const effect_scope_t *f, nmf_text_t key, const nmf_dependency_t **param)
{
    *param = field_named(f->inputs, key);
    if (*param)
        return f->parent ? (*param)->argument : NULL;
    if (!f->block)
        return NULL;
    for (size_t i = 0; i < f->block->as.block.parameter_count; ++i) {
        const nmf_dependency_t *d = f->block->as.block.parameters[i].dependency;
        if (d && nmf_text_equal(d->name.text, key)) {
            *param = d;
            break;
        }
    }
    for (size_t i = 0; *param && i < f->args.count; ++i) {
        const expr_t *label = f->args.items[i].key;
        if (label && ((label->kind == NMF_EXPR_PATH && nmf_text_equal(key, label->as.path.name.text)) ||
                      (label->kind == NMF_EXPR_VALUE && label->as.value->kind == NMF_VALUE_STRING &&
                       nmf_text_equal(key, label->as.value->as.text))))
            return f->args.items[i].value;
    }
    return NULL;
}

static effect_scope_t effect_script(summary_t *s, const root_t *r, size_t u)
{
    return (effect_scope_t){.unit = u, .summary = s, .items = r->as.script.items,
        .path = effect_text(s, "%s#%s", s->link->files->units[u].path, effect_name(s, r->name.text))};
}

static const root_t *effect_identity(summary_t *s, nmf_text_t key)
{
    for (size_t u = 0; u < s->link->files->count; ++u) {
        const nmf_ast_t *t = s->link->files->units[u].tree;
        for (size_t i = 0; i < t->root_count; ++i) {
            const root_t *r = t->roots[i];
            if (r->site && nmf_text_equal(r->site->key, key))
                return r;
        }
    }
    return NULL;
}

/* Native read aliases live in the surrounding graph. Resolve to the
 * producer and selector, even when it is declared after the consumer.
 * A publication destination does not become the producer of a read. */
static effect_target_t effect_alias(const effect_scope_t *f, nmf_text_t key)
{
    summary_t *s = f->summary;
    for (size_t i = 0; i < f->items.count; ++i) {
        const nmf_ast_item_t *v = f->items.data[i];
        if (v->kind != NMF_ITEM_NODE)
            continue;
        if (v->as.node.alias.text.size && nmf_text_equal(key, v->as.node.alias.text))
            return (effect_target_t){"slot", effect_text(s, "%s.pout[0]",
                effect_path(s, f->path, v->as.node.name.text))};
        for (size_t j = 0; j < v->as.node.body.count; ++j) {
            const nmf_ast_item_t *p = v->as.node.body.data[j];
            if (p->kind != NMF_ITEM_PORT || !p->as.port.alias.text.size ||
                !nmf_text_equal(key, p->as.port.alias.text))
                continue;
            const char *path = effect_path(s, f->path, v->as.node.name.text);
            const expr_t *index = p->as.port.override_index;
            if (index && index->kind == NMF_EXPR_VALUE && index->as.value->kind == NMF_VALUE_UNSIGNED)
                return (effect_target_t){"slot", effect_text(s, "%s.pout[%llu]", path,
                    (unsigned long long)index->as.value->as.unsigned_integer)};
            return (effect_target_t){"slot", effect_text(s, "%s.pout[%s]", path,
                effect_name(s, p->as.port.name.text))};
        }
    }
    return (effect_target_t){0};
}

static effect_target_t effect_resolve(const effect_scope_t *f, const expr_t *x, nmf_text_t field, size_t depth)
{
    effect_target_t unknown = {"dynamic", "*"};
    if (!f || !x || depth > 4 * NMF_GRAPH_DEPTH_MAX)
        return unknown; /* Invalid/cyclic projections are diagnosed by binding. */
    summary_t *s = f->summary;
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_RECORD &&
        !x->as.value->record_base && field.size) {
        for (size_t i = 0; i < x->as.value->as.record.count; ++i) {
            const nmf_ast_field_t *entry = &x->as.value->as.record.fields[i];
            if (!nmf_text_equal(entry->key, field))
                continue;
            if (entry->value->kind == NMF_VALUE_EXPRESSION)
                return effect_resolve(f, entry->value->as.expression, (nmf_text_t){0}, depth + 1);
            expr_t carrier = {.kind = NMF_EXPR_VALUE, .span = entry->value->span, .as.value = entry->value};
            return effect_resolve(f, &carrier, (nmf_text_t){0}, depth + 1);
        }
        return unknown;
    }
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF) {
        const root_t *r = effect_identity(s, x->as.value->as.text);
        if (!r)
            return unknown;
        return (effect_target_t){script(r) ? "script" : "object",
            effect_text(s, "%s#%s", s->link->files->units[r->site->unit].path, effect_name(s, r->name.text))};
    }
    if (x->kind != NMF_EXPR_PATH || x->as.path.base)
        return unknown;
    nmf_text_t key = x->as.path.name.text;
    if (nmf_text_is(key, "self"))
        return (effect_target_t){"host", effect_path(s, f->path, key)};
    size_t count = x->as.path.count;
    if (x->as.path.field && count) {
        field = x->as.path.field->name.text;
        --count;
    }
    const nmf_ast_item_t *v = named_item(f->items, key);
    if (!v && !count) {
        effect_target_t alias = effect_alias(f, key);
        if (alias.role)
            return alias;
    }
    if (v && v->kind == NMF_ITEM_EXPOSE)
        return effect_resolve(f, v->as.expose.parameter, field, depth + 1);
    if (v && count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_PORT) {
        const nmf_ast_postfix_t *port = x->as.path.postfix;
        const expr_t *at = port->as.port.index;
        nmf_text_t lane = port->as.port.lane.text;
        if (at && at->kind == NMF_EXPR_VALUE && !nmf_text_is(lane, "in") && !nmf_text_is(lane, "out")) {
            const char *owner = effect_path(s, f->path, key);
            if (at->as.value->kind == NMF_VALUE_UNSIGNED)
                return (effect_target_t){"slot", effect_text(s, "%s.%s[%llu]", owner, lane.data,
                    (unsigned long long)at->as.value->as.unsigned_integer)};
            if (at->as.value->kind == NMF_VALUE_STRING)
                return (effect_target_t){"slot", effect_text(s, "%s.%s[%s]", owner, lane.data,
                    effect_name(s, at->as.value->as.text))};
        }
    }
    if (!v && f->lexical)
        return effect_resolve(f->lexical, x, field, depth + 1);
    effect_scope_t child;
    if (count && x->as.path.postfix->kind == NMF_POSTFIX_MEMBER) {
        if (x->as.path.script_site) {
            const root_t *r = effect_identity(s, key);
            if (!r || r->kind != NMF_ROOT_SCRIPT)
                return unknown;
            child = effect_script(s, r, r->site->unit);
        } else if (v && (v->kind == NMF_ITEM_GRAPH || v->kind == NMF_ITEM_NODE))
            child = effect_child(f, v);
        else
            return unknown;
        f = &child;
        key = x->as.path.postfix->as.member.text;
        v = named_item(f->items, key);
    }
    if (v && v->kind == NMF_ITEM_VIEW)
        return effect_resolve(f, v->as.binding.declaration.argument, field, depth + 1);
    if (v && v->kind == NMF_ITEM_BINDING) {
        const nmf_dependency_t *a = field_named(v->as.binding.fields, field);
        return effect_resolve(f, a ? a->argument : v->as.binding.declaration.argument,
                              a ? (nmf_text_t){0} : field, depth + 1);
    }
    const nmf_dependency_t *d;
    const expr_t *actual = effect_actual(f, key, &d);
    if (actual) {
        if (d && d->is_bank && actual->kind == NMF_EXPR_LIST) {
            if (x->as.path.count && x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX) {
                const expr_t *idx = x->as.path.postfix[0].as.index;
                if (idx && idx->kind == NMF_EXPR_VALUE && idx->as.value->kind == NMF_VALUE_UNSIGNED &&
                    idx->as.value->as.unsigned_integer < actual->as.list.count)
                    return effect_resolve(f->parent,
                                          actual->as.list.items[idx->as.value->as.unsigned_integer],
                                          field, depth + 1);
            }
            if (actual->as.list.count == 1)
                return effect_resolve(f->parent, actual->as.list.items[0], field, depth + 1);
            return unknown;
        }
        return effect_resolve(f->parent, actual, field, depth + 1);
    }
    if (d && field.size && d->schema && d->schema->kind == NMF_ROOT_BUNDLE)
        d = field_named(d->schema->as.bundle, field);
    if (d && (d->kind == NMF_DEP_SOURCE || d->kind == NMF_DEP_SINK))
        return (effect_target_t){0};
    if (d)
        return (effect_target_t){nmf_dep_word(d->kind), effect_path(s, effect_name(s, key), field)};
    if (v && (v->kind == NMF_ITEM_REG || v->kind == NMF_ITEM_WIRE || v->kind == NMF_ITEM_OPERATION ||
              (v->kind == NMF_ITEM_PORT && !v->as.port.pulse)))
        return (effect_target_t){"slot", effect_path(s, f->path, key)};
    return (effect_target_t){0};
}

typedef struct {
    const effect_scope_t *scope;
    const char *path, *contract;
    const expr_t *destination;
} effect_use_t;

static void effect_record(effect_use_t *use, const char *access, const char *member,
                          effect_target_t target, nmf_span_t span)
{
    const effect_scope_t *f = use->scope;
    summary_t *s = f->summary;
    nmf_effects_t *out = s->out;
    if (!target.role || s->link->status)
        return;
    if (out->count == out->capacity) {
        size_t n = out->capacity ? 2 * out->capacity : 32;
        nmf_unit_effect_t *rows = realloc(out->data, n * sizeof(*rows));
        if (!rows) {
            s->link->status = NMF_OUT_OF_MEMORY;
            return;
        }
        out->data = rows;
        out->capacity = n;
    }
    out->data[out->count++] = (nmf_unit_effect_t){
        s->module, s->definition, use->path, access, member, target.role, target.name,
        s->link->files->units[f->unit].path, use->contract, span.begin};
}

static void effect_access(effect_use_t *use, const expr_t *x, const char *access, bool resource)
{
    if (x && x->kind == NMF_EXPR_LIST) {
        for (size_t i = 0; i < x->as.list.count; ++i)
            effect_access(use, x->as.list.items[i], access, resource);
        return;
    }
    const char *member = "*";
    /* match has a path-shaped carrier with no name. Its subject and
     * arms are visited separately, just like constructor arguments. */
    if (x && x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->value_expr && x->as.path.name.text.size) {
        member = effect_name(use->scope->summary, x->as.path.script_site
                             ? x->as.path.script_site->spelling : x->as.path.name.text);
        for (size_t i = 0; i < x->as.path.count; ++i)
            if (x->as.path.postfix[i].kind == NMF_POSTFIX_MEMBER)
                member = effect_path(use->scope->summary, member, x->as.path.postfix[i].as.member.text);
    } else if (x && x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF)
        member = "&";
    else if (!resource)
        return;
    effect_target_t t = effect_resolve(use->scope, x, (nmf_text_t){0}, 0);
    if (resource && (!t.role || !strcmp(t.role, "slot") || !strcmp(t.role, "read") ||
                     !strcmp(t.role, "inout")))
        t = (effect_target_t){"dynamic", t.name ? t.name : "*"};
    effect_record(use, access, member, t, x ? x->span : (nmf_span_t){0});
}

static bool effect_read(const expr_t *x, void *user)
{
    effect_use_t *use = user;
    summary_t *s = use->scope->summary;
    if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1 &&
        nmf_text_is(nmf_ast_callee(x), "len") && x->as.path.postfix[0].as.call.count == 1)
        s->len_operand = x->as.path.postfix[0].as.call.items[0].value;
    bool call = x->kind == NMF_EXPR_PATH && x->as.path.count &&
                x->as.path.postfix[x->as.path.count - 1].kind == NMF_POSTFIX_CALL;
    if (x != use->destination && x != s->len_operand && !call && x->kind != NMF_EXPR_LIST)
        effect_access(use, x, "read", false);
    return s->link->status != NMF_OK;
}

static bool effect_statement(const nmf_ast_stmt_t *v, void *user)
{
    effect_use_t *use = user;
    if (v->kind == NMF_STMT_ASSIGN && !v->as.assign.declares) {
        expr_t x = {.kind = NMF_EXPR_PATH, .as.path.name = v->as.assign.name, .span = v->span};
        const expr_t *place = v->as.assign.place ? v->as.assign.place : &x;
        use->destination = v->as.assign.place;
        if (v->as.assign.compound)
            effect_access(use, place, "read", false);
        effect_access(use, place, "assign", false);
    } else if (v->kind == NMF_STMT_CALL)
        effect_record(use, "unknown", "call", (effect_target_t){"dynamic", "*"}, v->span);
    return false;
}

/* Mutating a table is distinct from replacing the parameter that points
 * to it. These structural operations are conservatively opaque to the
 * scheduler, which must still check them against other host effects. */
static bool parse_ast_effect(const nmf_ast_value_t *item, nmf_host_effect_t *eff)
{
    if (!item || item->kind != NMF_VALUE_RECORD || item->record_base)
        return false;
    *eff = (nmf_host_effect_t){0};
    bool has_dom = false, has_acc = false;
    for (size_t f = 0; f < item->as.record.count; f++) {
        const nmf_ast_field_t *field = &item->as.record.fields[f];
        const nmf_ast_value_t *v = field->value;
        if (nmf_text_is(field->key, "domain") && v->kind == NMF_VALUE_STRING &&
            nmf_effect_domain_parse(v->as.text, &eff->domain))
            has_dom = true;
        else if (nmf_text_is(field->key, "access") && v->kind == NMF_VALUE_STRING &&
                 nmf_effect_access_parse(v->as.text, &eff->access))
            has_acc = true;
        else if (nmf_text_is(field->key, "target") && v->kind == NMF_VALUE_BOOL && v->as.boolean)
            eff->on_target = true;
        else if (nmf_text_is(field->key, "pin") && v->kind == NMF_VALUE_STRING)
            eff->pin = v->as.text.data;
        else if (nmf_text_is(field->key, "hierarchy") && v->kind == NMF_VALUE_STRING)
            eff->hierarchy = v->as.text.data;
        else
            return false;
    }
    return has_dom && has_acc && !(eff->on_target && eff->pin);
}

static void effect_native(effect_use_t use, const nmf_ast_item_t *v, const root_t *decl)
{
    summary_t *s = use.scope->summary;
    nmf_ast_type_name_t type = v->as.node.type;
    nmf_text_t name = type.count ? type.segments[type.count - 1].text : (nmf_text_t){0};
    nmf_guid_t guid = {0};
    const nmf_ast_attribute_t *id = decl ? nmf_ast_attribute(decl, "guid") : NULL;
    const nmf_ast_attribute_t *version = decl ? nmf_ast_attribute(decl, "version") : NULL;
    const nmf_ast_attribute_t *he = decl ? nmf_ast_attribute(decl, "host_effects") : NULL;
    uint64_t rev = version && version->value && version->value->kind == NMF_VALUE_UNSIGNED
                   ? version->value->as.unsigned_integer : 0;
    bool explicit_id = id || v->as.node.prototype_guid;
    if (explicit_id)
        nmf_ast_guid(id ? id->value : v->as.node.prototype_guid, &guid);
    nmf_text_t fallback = !decl && !explicit_id ? name : (nmf_text_t){0};
    const nmf_block_effect_spec_t *spec =
        nmf_block_effect_find(guid, (uint32_t)rev, version != NULL, fallback);
    nmf_guid_t selected = spec ? spec->guid : guid;
    /* Source-only inspection has no installed plugin registry. A name
     * match is a possible effect, never evidence that a plugin is pure. */
    bool verified = spec && explicit_id && version && rev == spec->version;
    if (verified && he && he->value && he->value->kind == NMF_VALUE_ARRAY) {
        if (he->value->as.array.count != spec->effect_count)
            verified = false;
        for (size_t i = 0; verified && i < spec->effect_count; i++) {
            nmf_host_effect_t parsed;
            if (!parse_ast_effect(he->value->as.array.items[i], &parsed) ||
                !nmf_host_effect_equal(&parsed, &spec->effects[i]))
                verified = false;
        }
    }
    bool unknown = !verified;
    use.contract = effect_text(s, "%s/%08x-%08x/v%llu/%s", name.size ? name.data : "prototype",
                               selected.d1, selected.d2, (unsigned long long)rev,
                               unknown ? "unverified" : "catalog-1");
    nmf_ast_search_t walk = {.expression = effect_read, .user = &use, .values_only = true};
    for (size_t i = 0; i < v->as.node.arguments.count; ++i) {
        const expr_t *arg = v->as.node.arguments.items[i].value;
        if (arg->mode == NMF_ARG_WRITES) {
            effect_access(&use, arg, "publish", false);
            continue;
        }
        nmf_ast_search_expr(&walk, arg);
        if (unknown)
            effect_access(&use, arg, "unknown", true);
    }
    effect_access(&use, v->as.node.destination, "publish", false);
    for (size_t j = 0; j < v->as.node.body.count; ++j) {
        const nmf_ast_item_t *p = v->as.node.body.data[j];
        if (p->kind != NMF_ITEM_PORT)
            continue;
        nmf_ast_search_expr(&walk, p->as.port.value);
        effect_access(&use, p->as.port.destination, "publish", false);
        if (unknown && p->as.port.value &&
            (p->as.port.value->kind == NMF_EXPR_PATH || p->as.port.lane == NMF_PORT_TARGET))
            effect_access(&use, p->as.port.value, "unknown", true);
    }
    size_t eff_count = spec ? spec->effect_count
                            : (he && he->value && he->value->kind == NMF_VALUE_ARRAY
                                   ? he->value->as.array.count : 0);
    for (size_t k = 0; k < eff_count; ++k) {
        nmf_host_effect_t eff;
        if (spec)
            eff = spec->effects[k];
        else if (!parse_ast_effect(he->value->as.array.items[k], &eff))
            continue;
        const char *access = nmf_effect_access_summary(eff.access);
        bool matched = false;
        for (size_t j = 0; j < v->as.node.body.count; ++j) {
            const nmf_ast_item_t *p = v->as.node.body.data[j];
            if (p->kind != NMF_ITEM_PORT || !p->as.port.value)
                continue;
            if ((eff.on_target && p->as.port.lane == NMF_PORT_TARGET) ||
                (eff.pin && p->as.port.lane == NMF_PORT_IN && !p->as.port.pulse &&
                 nmf_text_is(p->as.port.name.text, eff.pin))) {
                matched = true;
                effect_access(&use, p->as.port.value, access, true);
            }
        }
        if (!matched)
            effect_record(&use, access, "*", (effect_target_t){"dynamic", "*"}, v->span);
    }
    if (unknown)
        effect_record(&use, "unknown", "*", (effect_target_t){"dynamic", "*"}, v->span);
}

#include "sync_effects.inc"

/* Definition and instance views use the same visitor. Traverse call edges,
 * not import edges. Graph feedback is a reference to an existing slot,
 * never a call. No specialization is necessary to union branch effects. */
static void effect_walk(const effect_scope_t *f, size_t depth)
{
    summary_t *s = f->summary;
    linker_t *l = s->link;
    if (s->synchronous && f->block && !f->lexical)
        sync_shape(f, f->block);
    for (size_t i = 0; i < f->items.count && !l->status; ++i) {
        const nmf_ast_item_t *v = f->items.data[i];
        const name_t *n = nmf_ast_item_name(v);
        effect_use_t use = {f, n ? effect_path(s, f->path, n->text) : f->path, "source-1", NULL};
        if (++s->work > s->limit || depth > NMF_GRAPH_DEPTH_MAX) {
            l->unit = f->unit;
            fail(l, v->span, "EFFECT", "effect expansion budget exceeded in", (nmf_text_t){f->path, strlen(f->path)});
            return;
        }
        nmf_ast_search_t walk = {.expression = effect_read, .statement = effect_statement,
                                 .user = &use, .values_only = true, .shallow = true};
        if (s->events && v->kind == NMF_ITEM_NODE) {
            effect_scope_t child = effect_child(f, v);
            sync_t site = {.use = {f, use.path, "event-1", NULL}};
            for (size_t j = 0; j < child.args.count; j++) {
                const nmf_ast_argument_t *arg = &child.args.items[j];
                const expr_t *x = arg->value;
                const nmf_dependency_t *dep = NULL;
                if (arg->key && arg->key->kind == NMF_EXPR_PATH)
                    effect_actual(&child, arg->key->as.path.name.text, &dep);
                if (dep)
                    effect_access(&site.use, x, "bind", false);
                else
                    event(&site, "configuration", sync_source(&site, x->span), x->span);
            }
        }
        if (s->synchronous && (v->kind == NMF_ITEM_VIEW || v->kind == NMF_ITEM_PULSE ||
                                v->kind == NMF_ITEM_TIMER || v->kind == NMF_ITEM_FSM ||
                                v->kind == NMF_ITEM_REG || v->kind == NMF_ITEM_WIRE)) {
            sync_t bound = {.use = {f, f->path, "sync-1", NULL}};
            if (v->kind == NMF_ITEM_VIEW)
                sync_schema(&bound, &v->as.binding.declaration);
            event(&bound, "contract", sync_source(&bound, v->span), v->span);
        }
        if (s->events && v->kind == NMF_ITEM_NODE && v->as.node.suffix) {
            sync_t specialization = {.use = {f, use.path, "event-1", NULL}};
            nmf_span_t at = v->as.node.suffix->span;
            event(&specialization, "specialize", sync_source(&specialization, at), at);
        }
        if (s->synchronous && !f->block && v->kind == NMF_ITEM_PORT && v->as.port.lane != NMF_PORT_LOCAL) {
            sync_t port = {.use = {f, f->path, "sync-1", NULL}};
            event(&port, "port", sync_source(&port, v->span), v->span);
        }
        if (s->synchronous && (v->kind == NMF_ITEM_FLOW || v->kind == NMF_ITEM_ACTIVATION ||
                               v->kind == NMF_ITEM_ORDER || v->kind == NMF_ITEM_LIFECYCLE)) {
            /* A synchronous prefix cannot stand in for its delivery topology. */
            sync_t route = {.use = {f, f->path, "sync-1", NULL}};
            event(&route, "schedule", sync_source(&route, v->span), v->span);
        }
        if (s->synchronous && v->kind == NMF_ITEM_HANDLER) {
            sync_entry(use, NULL, v->as.handler.event->span, v->as.handler.body, v);
            continue;
        }
        switch (v->kind) {
        case NMF_ITEM_BINDING:
        case NMF_ITEM_DECLARATION:
        case NMF_ITEM_ACTIVATION:
        case NMF_ITEM_FLOW:
            break;
        case NMF_ITEM_GRAPH:
        case NMF_ITEM_NODE: {
            effect_scope_t child = effect_child(f, v);
            if (v->kind == NMF_ITEM_NODE && (!child.block || child.block->as.block.external)) {
                effect_native(use, v, child.block);
                break;
            }
            for (size_t j = 0; j < child.args.count; ++j) {
                const nmf_ast_argument_t *arg = child.args.items + j;
                size_t at;
                if (nmf_component_port(child.items, arg->key, &at) != 1)
                    continue;
                effect_use_t port = use;
                port.path = effect_path(s, use.path, nmf_ast_item_name(child.items.data[at])->text);
                effect_access(&port, arg->value, arg->value->mode == NMF_ARG_WRITES ? "publish" : "read", false);
            }
            const effect_scope_t *p = f;
            while (p && (!child.block || p->block != child.block))
                p = p->parent;
            if (p) /* The ordinary recursion checker owns the diagnostic. */
                effect_record(&use, "unknown", "*", (effect_target_t){"dynamic", "*"}, v->span);
            else
                effect_walk(&child, depth + 1);
            break;
        }
        case NMF_ITEM_EXPOSE:
            effect_access(&use, v->as.expose.binding, v->as.expose.output ? "publish" : "read", false);
            break;
        case NMF_ITEM_OPERATION:
            for (size_t j = 0; j < v->as.operation.bindings.count; ++j) {
                const nmf_ast_item_t *p = v->as.operation.bindings.data[j];
                effect_access(&use, p->as.port.value, "read", false);
                effect_access(&use, p->as.port.destination, "publish", false);
            }
            break;
        case NMF_ITEM_CONNECT:
            effect_access(&use, v->as.connect.from, "read", false);
            effect_access(&use, v->as.connect.to, "publish", false);
            break;
        case NMF_ITEM_PORT:
            nmf_ast_search_expr(&walk, v->as.port.value);
            effect_access(&use, v->as.port.destination, "publish", false);
            break;
        default: {
            nmf_ast_search_items(&walk, (nmf_ast_items_t){f->items.data + i, 1});
            nmf_ast_items_t body;
            if (nmf_ast_item_children(v, &body)) {
                effect_scope_t nested = *f;
                nested.lexical = f;
                nested.items = body;
                nested.path = use.path;
                effect_walk(&nested, depth + 1);
            }
            break;
        }
        }
    }
}

static bool typed_endpoint(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    return (v->kind == NMF_ITEM_PULSE && v->payload_type.name.text.size) ||
           (v->kind == NMF_ITEM_PORT && v->as.port.pulse && v->as.port.type.name.text.size);
}

static void summarize(linker_t *l, nmf_effects_t *out)
{
    summary_t s = {.link = l, .out = out, .limit = NMF_STATIC_WORK};
    for (size_t u = 0; u < l->files->count; ++u) {
        const nmf_ast_t *t = l->files->units[u].tree;
        s.limit += t->source.size;
        const nmf_ast_search_t scan = {.item = typed_endpoint};
        for (size_t i = 0; !s.events && i < t->root_count; ++i) {
            nmf_ast_items_t items;
            if (nmf_ast_root_children(t->roots[i], &items))
                s.events = nmf_ast_search_items(&scan, items);
        }
        s.synchronous |= s.events;
        for (size_t i = 0; i < t->root_count; ++i)
            s.synchronous |= t->roots[i]->kind == NMF_ROOT_INTERFACE || t->roots[i]->kind == NMF_ROOT_ACTION ||
                             (t->roots[i]->kind == NMF_ROOT_BLOCK && t->roots[i]->exported &&
                              !t->roots[i]->as.block.external);
    }
    for (size_t u = 0; u < l->files->count && !l->status; ++u) {
        const nmf_ast_t *t = l->files->units[u].tree;
        for (size_t j = 0; j < t->root_count && !l->status; ++j) {
            const root_t *r = t->roots[j];
            if (!script(r) &&
                (r->kind != NMF_ROOT_ACTION || r->as.block.external) &&
                r->kind != NMF_ROOT_INTERFACE &&
                (r->kind != NMF_ROOT_BLOCK || r->as.block.external))
                continue;
            s.work = 0;
            s.module = l->files->units[u].path;
            s.definition = effect_name(&s, r->name.text);
            effect_scope_t f = {.unit = u, .summary = &s, .path = s.definition};
            effect_scope_t caller = f;
            if (r->kind == NMF_ROOT_ACTION || r->kind == NMF_ROOT_INTERFACE) {
                f.block = r;
                f.items = r->as.block.items;
                sync_shape(&f, r);
                if (r->kind == NMF_ROOT_ACTION)
                    sync_entry((effect_use_t){&f, f.path, NULL, NULL}, f.path, r->name.span, r->as.block.body, NULL);
                continue;
            }
            if (r->kind == NMF_ROOT_SCRIPT)
                f = effect_script(&s, r, u);
            else if (r->kind == NMF_ROOT_BLOCK) {
                f.block = r;
                f.items = r->as.block.items;
            } else {
                f.block = effect_block(&caller, r->as.script.type, &f.unit);
                if (f.block) {
                    f.items = f.block->as.block.items;
                    f.args = r->as.script.arguments;
                    f.parent = &caller;
                }
            }
            bool assembled = s.synchronous && script(r) && r->site;
            sync_t root = {.use = {&f, f.path, "sync-1", NULL}};
            if (assembled)
                event(&root, "script", s.definition, r->name.span);
            if (assembled && s.events) {
                event(&root, "protocol", "ordered-event-1", r->name.span);
                if (r->type_args)
                    event(&root, "specialize", sync_source(&root, r->type_args->span), r->type_args->span);
            }
            effect_walk(&f, 0);
            if (assembled)
                event(&root, "end-script", s.definition, r->name.span);
        }
    }
}
