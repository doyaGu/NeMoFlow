/* Native scripts in indexed documents. The script is the only description of containment,
 * prototypes and control flow. Bindings hold the persistent identities and
 * editor/parameter state which have no counterpart in executable syntax. */
#include "objects.h"
#include "../language/readable.h"
#include "../language/literal.h"
#include "../language/selector.h"
#include "../language/setting_slots.h"
#include "../language/type.h"
#include "../model/angle.h"
#include "../model/member_text.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"
#include "../model/behavior_flags.h"
#include "../model/path.h"
#include "nmf/host.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef nmf_ast_value_t val;
typedef nmf_ast_root_t root;
typedef nmf_ast_item_t item;
#define get nmf_ast_record_field
#define at(v, i) ((v)->as.array.items[i])
#define is(v, k) ((v) && (v)->kind == NMF_VALUE_##k)
#define each(i, v) for (size_t i = 0; i < length(v); ++i)
static size_t length(const val *v)
{
    return is(v, ARRAY) ? v->as.array.count : 0;
}
static nmf_text_t word(const char *s)
{
    return (nmf_text_t){.data = s, .size = strlen(s)};
}
/* A native prototype or operation by its catalog name: bare, as nothing
 * else in a lifted source can have it, unless the name is a word the
 * language reserves. */
static void write_native(nmf_buffer_t *out, const char *name)
{
    if (nmf_reserved_word(name, strlen(name)))
        nmf_printf(out, "virtools.");
    nmf_literal_write_name(out, word(name));
}
/* A source calls a parameter operation through the operations it imports. */
#define OPERATIONS_ALIAS "O"
static void write_operation(nmf_buffer_t *out, bool *imported, const char *name)
{
    if (imported)
        *imported = true;
    nmf_printf(out, OPERATIONS_ALIAS ".");
    nmf_literal_write_name(out, word(name));
}
static val *make(nmf_arena_t *a, nmf_value_kind_t kind, size_t capacity)
{
    val *v = nmf_arena_alloc(a, sizeof(*v));
    if (!v)
        return NULL;
    v->kind = kind;
    if (capacity && kind == NMF_VALUE_ARRAY) {
        v->as.array.items = nmf_arena_alloc(a, capacity * sizeof(val *));
        if (!v->as.array.items)
            return NULL;
    }
    if (capacity && kind == NMF_VALUE_RECORD) {
        v->as.record.fields = nmf_arena_alloc(a, capacity * sizeof(nmf_ast_field_t));
        if (!v->as.record.fields)
            return NULL;
    }
    return v;
}
static val *ref(nmf_arena_t *a, nmf_text_t symbol)
{
    val *v = make(a, NMF_VALUE_REF, 0);
    if (v)
        v->as.text = symbol;
    return v;
}
static val *number(nmf_arena_t *a, size_t n)
{
    val *v = make(a, NMF_VALUE_UNSIGNED, 0);
    if (v)
        v->as.unsigned_integer = n;
    return v;
}
static void put(val *v, const char *key, const val *x)
{
    if (v && x)
        v->as.record.fields[v->as.record.count++] = (nmf_ast_field_t){word(key), (val *)x};
}
static void push(val *v, val *x)
{
    if (v && x)
        at(v, v->as.array.count++) = x;
}
static val *string_value(nmf_arena_t *a, const char *text)
{
    val *v = make(a, NMF_VALUE_STRING, 0);
    if (v)
        v->as.text = nmf_arena_text(a, text, strlen(text));
    return v && v->as.text.data ? v : NULL;
}
/* Leave a field out of a record made here. */
static void drop(val *v, const char *key)
{
    for (size_t i = 0; v && i < v->as.record.count; i++)
        if (nmf_text_is(v->as.record.fields[i].key, key)) {
            memmove(v->as.record.fields + i, v->as.record.fields + i + 1,
                    (v->as.record.count - i - 1) * sizeof(*v->as.record.fields));
            v->as.record.count--;
            return;
        }
}
static bool same_number(const val *v, uint64_t n)
{
    return is(v, UNSIGNED) && v->as.unsigned_integer == n;
}
/* The prototype a guid names, as the catalog describes it. */
static bool describe_entry(const nmf_catalog_t *c, const val *proto, nmf_prototype_info_t *info, nmf_entry_t *out)
{
    nmf_guid_t guid;
    *info = (nmf_prototype_info_t){0};
    if (!c || !c->lookup || !c->describe || !nmf_ast_guid(proto, &guid))
        return false;
    nmf_entry_t entry = c->lookup(c->user, guid);
    if (out)
        *out = entry;
    return entry && !c->describe(c->user, entry, info);
}
static bool describe_prototype(const nmf_catalog_t *c, const val *proto, nmf_prototype_info_t *info)
{
    return describe_entry(c, proto, info, NULL);
}
/* A behavior's list of slots of one kind: pins, outputs, then locals. */
static const char *slot_list(nmf_slot_kind_t kind)
{
    return kind == NMF_SLOT_IN ? "pins" : kind == NMF_SLOT_OUT ? "pouts" : "locals";
}
/* The record of a parameter object that holds its type: a pin's own value,
 * or the pin it shares one with. */
static const char *value_field(const nmf_ast_root_t *r)
{
    if (!nmf_text_is(r->as.object.type.name.text, "ParameterIn"))
        return "parameter";
    return nmf_ast_record_field(r->as.object.fields, "shared") ? "shared" : "direct";
}
/* Behaviors of any object class (CKCID_BEOBJECT) save none. */
#define NMF_ANY_OBJECT_CLASS 19
/* The class a native behavior saves, from its prototype; 0 for none. */
static uint64_t saved_class(const nmf_prototype_info_t *info)
{
    return info->compatible_class == NMF_ANY_OBJECT_CLASS || info->compatible_class < 0 ? 0
                                                                                      : (uint64_t)info->compatible_class;
}
/* The flags a native behavior saves: its prototype's, and that it was made
 * from one (0x8000) with parameter inputs (0x8); one restricted to a class
 * also takes a target (CKBEHAVIOR_TARGETABLE, 0x10). */
static uint64_t saved_flags(const nmf_prototype_info_t *info)
{
    return info->flags | 0x8008u | (saved_class(info) ? 0x10u : 0);
}
/* The settings of a native behavior a binding gives, with the flags,
 * version and class its prototype gives where the binding leaves them out;
 * `none` stands for a field the behavior did not save. Fields keep the
 * order the lift writes them in. */
static val *completed_settings(nmf_arena_t *a, const val *settings, const nmf_prototype_info_t *info)
{
    static const char *const head[] = {"flags", "version", "compatible_class", NULL};
    val *r = make(a, NMF_VALUE_RECORD, settings->as.record.count + 3);
    if (!r)
        return NULL;
    for (int k = 0; head[k]; k++) {
        const val *v = get(settings, head[k]);
        if (!v && k < 2)
            v = number(a, k == 0 ? saved_flags(info) : info->version);
        else if (!v && saved_class(info))
            v = number(a, saved_class(info));
        if (v && !is(v, NONE))
            put(r, head[k], v);
    }
    for (size_t i = 0; i < settings->as.record.count; i++) {
        nmf_ast_field_t f = settings->as.record.fields[i];
        if (!nmf_text_is(f.key, "flags") && !nmf_text_is(f.key, "version") && !nmf_text_is(f.key, "compatible_class"))
            r->as.record.fields[r->as.record.count++] = f;
    }
    return r;
}
static val *copy_except(nmf_arena_t *a, const val *v, const char *const *omit, size_t extra)
{
    if (!is(v, RECORD))
        return NULL;
    val *r = make(a, NMF_VALUE_RECORD, v->as.record.count + extra);
    if (!r)
        return NULL;
    for (size_t i = 0; i < v->as.record.count; i++) {
        nmf_ast_field_t f = v->as.record.fields[i];
        size_t j = 0;
        while (omit[j] && !nmf_text_is(f.key, omit[j]))
            j++;
        if (!omit[j])
            r->as.record.fields[r->as.record.count++] = f;
    }
    return r;
}
static const char *const topology[] = {"prototype", "nodes", "links", "inputs", "outputs", NULL};
static bool type(const root *r, const char *t)
{
    return r->kind == NMF_ROOT_OBJECT && nmf_text_is(r->as.object.type.name.text, t);
}
typedef struct symbol {
    root *object;
    size_t index;
    nmf_text_t label;
    nmf_text_t want; /* The readable name before it is made unique in its graph. */
    nmf_text_t path; /* Dotted prefix of synthesized parameter names. */
    nmf_text_t instance; /* Segmented identity of this binding. */
    bool used, edited, written;
    bool kept;      /* Its name is one an earlier source gave it. */
    bool script;    /* A script's own behavior, which a value names by the script's name. */
    bool folded;    /* Its constant is shown in the pin it feeds. */
    bool declared;  /* A graph's pin or local declared in the graph's body. */
    bool linked;    /* A pin whose source is shown in its node. */
    bool disabled_shown; /* A pin whose line says it is disabled. */
    bool routed;    /* An output whose destinations are shown in its node. */
    /* An output a pin reads by its name, which its node then declares,
     * `pout NAME: TYPE as SYMBOL;`, unless a statement writes it. */
    bool named_read, stated, aliased;
    /* A pin of an Identity or Parameter Selector whose value one assignment
     * shows, `x = VALUE via node;`, instead of its node: what the pin's
     * line would say after ` = `, and whether that statement was written. */
    bool via, via_written;
    /* A native node's slot saved under another name than its block gives
     * it: the block's name, which its with line writes before the saved
     * one; `name_shown` once a line has. */
    const char *block_name;
    bool name_shown;
    /* An output saved with another type than its block gives it: a
     * statement naming it leaves the type to its node, `pout NAME: TYPE;`. */
    bool retyped;
    bool added; /* A pulse the node has beyond its block's. */
    bool extra; /* A pin or output the node has beyond its block's. */
    bool lined; /* A slot a with line shows. */
    nmf_text_t via_text;
    /* ` = VALUE` of an output saved holding other than its block's default. */
    nmf_text_t value_text;
    /* A pin or output of a block that has others of its name: lines give it
     * by its place among the block's, `pin[N]`. */
    bool by_place;
    size_t place;
    bool labelled; /* A Switch On Parameter's label pin its case statement shows. */
    size_t assigned; /* Plain assignments that read it. */
    const val *link_hint; /* The one parameter a linked or routed slot named. */
    /* A slot of a native node, or the local holding a pin's constant, with
     * the name and type of its prototype's slot: both are left out, and its
     * name goes to the readable pass as a hint. */
    bool derived;
    nmf_text_t display; /* A derived slot's saved name, for that hint. */
    /* A derived output or local, whose value its prototype's default gives
     * when the source leaves the value out. */
    bool defaulted;
    nmf_guid_t slot_type;
    const char *slot_default;
    /* An Op that names its operation, and the two locals keeping that
     * operation's guid, which then leave their values out. */
    const char *op_name;
    bool op_key;
    /* A derived setting or local whose value its node's line shows, which
     * its record then leaves out. */
    bool line_value;
    /* A native node whose records are saved together, with consecutive
     * file IDs, packs them: its binding saves no positions and object_order
     * names it once, at the first. A member a source need not declare is
     * implied. */
    val *record;          /* A behavior's binding. */
    bool packed, member, implied, constant_line;
    bool chained; /* A member whose file ID follows from the next one's. */
    bool output_of; /* A behavior lists it as one of its outputs. */
    size_t pin_readers; /* Pins fed directly by it. */
    const struct symbol *value_of; /* An implied constant's pin. */
    const val *run_head;  /* The node a run starts at, on its first record. */
    size_t readers; /* References to it, other than as a behavior's local. */
    const val *port_owner;
    const val *lookup_name;
    /* A bound non-script behavior, named by its path under its script. */
    nmf_text_t beh_path;
    /* A pulse of a bound behavior, named by its behavior's path. */
    nmf_text_t pulse_path;
    const nmf_ast_ref_port_t *pulse;
} symbol;
static int compare_symbols(const void *a, const void *b)
{
    return strcmp(((const symbol *)a)->object->name.text.data, ((const symbol *)b)->object->name.text.data);
}
typedef struct {
    nmf_arena_t *arena;
    nmf_buffer_t *out;
    const nmf_catalog_t *catalog;
    symbol *symbols;
    size_t count;
    val *bindings;
    val *layouts; /* {instance, parts} of each node that has an editor layout */
    bool readable;
    nmf_set_t names;
    const nmf_readable_kept_t *kept; /* Names an earlier source gave, or NULL. */
    const nmf_loop_ports_t *loops; /* Loops an emit marks, or NULL. */
    bool via_shown; /* The statement being written shows a pin's value. */
    bool chained;       /* The next statement follows `then ` on the line already begun. */
    bool chain_wrapped; /* The chain being written gives each link a line. */
    const val *messages; /* The document's message names, or NULL. */
    const val *attributes; /* Its attribute names, or NULL. */
    bool *operations; /* Set when a parameter operation is called: the source imports them. */
    /* The libraries nodes name their blocks through, `import L as L;` each:
     * names from the table of setting slots, at most one per entry. */
    struct imports {
        const char **names;
        size_t count;
    } *imports;
    /* The class of the graph around the behavior being shown, which a
     * child graph takes unless it saved its own; 0 outside a graph. */
    uint64_t around_class;
} projection;
static symbol *lookup(projection *p, const val *v)
{
    if (!is(v, REF) || memchr(v->as.text.data, 0, v->as.text.size))
        return NULL;
    root key = {.name.text = v->as.text};
    symbol match = {.object = &key};
    return bsearch(&match, p->symbols, p->count, sizeof(symbol), compare_symbols);
}
/* Behaviors, their ports, parameters and links become script text, not declarations. */
static bool script_made(const root *r)
{
    return type(r, "Behavior") || type(r, "BehaviorIO") || type(r, "BehaviorLink") ||
           type(r, "ParameterOperation") || type(r, "ParameterIn") || type(r, "ParameterOut") ||
           type(r, "ParameterLocal");
}
/* An object a script names as the document declares it: a plain name of an
 * object that is not script text. */
static bool named_in_document(projection *p, const val *v)
{
    const symbol *held = lookup(p, v);
    return held && !script_made(held->object) && nmf_literal_plain_name(v->as.text);
}
static nmf_text_t label(nmf_arena_t *a, const root *r, size_t id, const char *prefix)
{
    const val *s = get(r->as.object.fields, "name");
    char buf[96];
    size_t start = strlen(prefix), n = start;
    memcpy(buf, prefix, start);
    if (is(s, STRING) && !nmf_text_is(s->as.text, prefix)) {
        if (start)
            buf[n++] = '_';
        for (size_t i = 0; i < s->as.text.size && n < 60; i++) {
            char ch = s->as.text.data[i];
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) {
                if (!n && ch <= '9')
                    buf[n++] = '_';
                buf[n++] = ch;
            } else if (n && buf[n - 1] != '_')
                buf[n++] = '_';
        }
    }
    if (n > start && buf[n - 1] == '_')
        n--;
    snprintf(buf + n, sizeof(buf) - n, "%s_%zu", n ? "" : "Native", id);
    return nmf_arena_text(a, buf, strlen(buf));
}
static nmf_text_t text_label(nmf_set_t *names, nmf_text_t text, const char *prefix)
{
    if (!*prefix)
        return nmf_readable_name(names, text.size ? text : word("native"), "", "");
    bool output = !strcmp(prefix, "Out");
    if (!text.size || nmf_text_is(text, prefix) || nmf_text_is(text, output ? "Out 0" : "In 0"))
        return nmf_readable_name(names, word(output ? "output" : "input"), "", "");
    if (text.size > strlen(prefix) && !memcmp(text.data, prefix, strlen(prefix)) &&
        (text.data[strlen(prefix)] == ' ' || text.data[strlen(prefix)] == '_')) {
        text.data += strlen(prefix) + 1;
        text.size -= strlen(prefix) + 1;
    }
    bool number = text.size && text.data[0] >= '0' && text.data[0] <= '9';
    return nmf_readable_name(names, text, number ? (output ? "output" : "input") : "", "");
}
static nmf_text_t display_label(nmf_set_t *names, const root *r, const char *prefix)
{
    const val *s = get(r->as.object.fields, "name");
    return text_label(names, is(s, STRING) ? s->as.text : (nmf_text_t){0}, prefix);
}
/* Name a behavior from a display text. Its label is unique in the document
 * until its graph is written, where it only has to be unique among the
 * graph's ports and other children; `want` keeps the name to start from. */
static bool name_behavior(projection *p, symbol *s, nmf_text_t display, const char *prefix)
{
    if (s->kept)
        return true;
    nmf_set_t fresh = {.arena = p->arena, .same = nmf_set_same_text};
    s->want = nmf_readable_name(&fresh, display, prefix, "");
    s->label = nmf_readable_name(&p->names, display, prefix, "");
    return s->want.data && s->label.data;
}
/* A name an earlier source kept for a behavior, unless it is only the name
 * the file gives it with a number after it, which the lift made rather
 * than an author: then the lift names it again. */
static nmf_text_t kept_behavior(projection *p, const root *r)
{
    nmf_text_t kept = nmf_readable_kept(p->kept, get(r->as.object.fields, "id"));
    const val *name = get(r->as.object.fields, "name");
    if (!kept.size || !is(name, STRING))
        return kept;
    nmf_set_t fresh = {.arena = p->arena, .same = nmf_set_same_text};
    nmf_text_t made = nmf_readable_name(&fresh, name->as.text.size ? name->as.text : word("native"), "", "");
    size_t n = made.size;
    if (kept.size < n || memcmp(kept.data, made.data, n))
        return kept;
    if (n < kept.size && kept.data[n] == '_')
        n++;
    while (n < kept.size && kept.data[n] >= '0' && kept.data[n] <= '9')
        n++;
    return n == kept.size ? (nmf_text_t){0} : kept;
}
static val *identity(projection *p, symbol *s, const char *cls)
{
    if (!s || s->used || !type(s->object, cls))
        return NULL;
    s->used = true;
    val *r = make(p->arena, NMF_VALUE_RECORD, 11);
    const val *v = s->object->as.object.fields;
    put(r, "symbol", ref(p->arena, s->object->name.text));
    put(r, "index", number(p->arena, s->index));
    put(r, "id", get(v, "id"));
    put(r, "name", get(v, "name"));
    return r;
}
static const val *behavior(symbol *s)
{
    return s ? get(s->object->as.object.fields, "behavior") : NULL;
}
static const char *lane(bool output)
{
    return output ? "outputs" : "inputs";
}
static const char *port(bool output)
{
    return output ? "Out" : "In";
}
/* A pulse the original calls only by its direction, maybe with a number:
 * "In", "Out 1" or no name. A native node's such pulse reads by its place. */
static bool generic_pulse(const symbol *io, bool output)
{
    const val *name = get(io->object->as.object.fields, "name");
    if (io->kept || !is(name, STRING))
        return false;
    nmf_text_t text = name->as.text;
    const char *word = output ? "Out" : "In";
    size_t n = strlen(word);
    if (!text.size)
        return true;
    if (text.size < n || memcmp(text.data, word, n))
        return false;
    if (text.size == n)
        return true;
    if (text.data[n] != ' ' || text.size == n + 1)
        return false;
    for (size_t i = n + 1; i < text.size; i++)
        if (text.data[i] < '0' || text.data[i] > '9')
            return false;
    return true;
}
/* A pulse of a child in quotes: a native node's by the name it saved, when
 * that names it alone in its lane, as a host's prototype names it; others
 * by the name the source declares. */
static void pulse_name(projection *p, const val *owner, const symbol *io, bool output)
{
    const val *name = get(io->object->as.object.fields, "name");
    bool saved = get(owner, "prototype") && !io->kept && is(name, STRING) && name->as.text.size &&
                 !memchr(name->as.text.data, 0, name->as.text.size);
    if (saved) {
        size_t same = 0;
        const val *ports = get(owner, lane(output));
        each(i, ports)
        {
            symbol *other = lookup(p, at(ports, i));
            const val *n = other ? get(other->object->as.object.fields, "name") : NULL;
            same += is(n, STRING) && nmf_text_equal(n->as.text, name->as.text);
        }
        saved = same == 1;
    }
    nmf_literal_write_string(p->out, saved ? name->as.text : io->label);
}

static bool pulse_endpoint(projection *p, const val *b, const val *target, bool dest, nmf_text_t *action)
{
    if (!is(target, REF))
        return false;
    const val *ports = get(b, lane(dest)), *children = get(b, "nodes");
    each(i, ports) if (nmf_text_equal(at(ports, i)->as.text, target->as.text))
    {
        symbol *io = lookup(p, target);
        if (!io || !io->label.data)
            return false;
        if (action)
            *action = nmf_readable_name(&p->names, io->label, dest ? "delay" : "when", "");
        else
            nmf_printf(p->out, "%s", io->label.data);
        return true;
    }
    each(i, children)
    {
        symbol *child = lookup(p, at(children, i));
        if (!child)
            return false;
        ports = get(behavior(child), lane(!dest));
        each(j, ports) if (nmf_text_equal(at(ports, j)->as.text, target->as.text))
        {
            if (p->readable) {
                symbol *io = lookup(p, target);
                if (!io || !io->label.data)
                    return false;
                if (action) {
                    bool generic = nmf_text_is(io->label, dest ? "input" : "output");
                    *action = nmf_readable_name(&p->names, child->label, dest ? "delay" : "after",
                                                generic ? "" : io->label.data);
                } else if (get(behavior(child), "prototype") && generic_pulse(io, !dest))
                    nmf_printf(p->out, "%s.%s[%zu]", child->label.data, dest ? "in" : "out", j);
                else
                    nmf_printf(p->out, "%s.%s[", child->label.data, dest ? "in" : "out"),
                        pulse_name(p, behavior(child), io, !dest), nmf_append(p->out, "]", 1);
            } else
                nmf_printf(p->out, "%s.%s[%zu]", child->label.data, dest ? "in" : "out", j);
            return true;
        }
    }
    return false;
}
static bool endpoint(projection *p, const val *b, const val *target, bool dest)
{
    return pulse_endpoint(p, b, target, dest, NULL);
}
typedef struct {
    const val *src, *dst;
    val *identity;
    int current, initial;
    bool written, queued;
    /* A readable lift writes it in a `then` after the one statement that
     * starts the node it leaves; `start` is that statement's edge. */
    bool merged;
    size_t start;
    const val *from_graph, *to_graph;
} route;
static bool delay(const val *v, int *out)
{
    if (is(v, UNSIGNED) && v->as.unsigned_integer <= INT16_MAX)
        *out = (int)v->as.unsigned_integer;
    else if (is(v, SIGNED) && v->as.signed_integer >= INT16_MIN && v->as.signed_integer <= INT16_MAX)
        *out = (int)v->as.signed_integer;
    else
        return false;
    return true;
}
static bool native_delay(const val *v, int *out)
{
    if (!is(v, UNSIGNED) || v->as.unsigned_integer > UINT16_MAX)
        return false;
    int raw = (int)v->as.unsigned_integer;
    *out = raw > INT16_MAX ? raw - 65536 : raw;
    return true;
}

static bool same_ref(const val *x, const val *y)
{
    return is(x, REF) && is(y, REF) && nmf_text_equal(x->as.text, y->as.text);
}
typedef const val *(*fields_of)(void *, const val *);
static const val *project_fields(void *ctx, const val *v)
{
    symbol *s = lookup(ctx, v);
    return s ? s->object->as.object.fields : NULL;
}
static bool guid_is(const val *v, const char *s)
{
    return is(v, GUID) && nmf_text_is(v->as.text, s);
}
static const char *const comparisons[] = {NULL, "==", "!=", "<", "<=", ">", ">="};
static const char *predicate(const val *proto, const val *pins, fields_of resolve, void *ctx)
{
    if (!length(pins))
        return NULL;
    const val *pin = resolve(ctx, at(pins, 0)), *input = get(pin, "direct");
    if (!input)
        input = get(pin, "shared");
    if (guid_is(proto, "eb506901-984afccc") && length(pins) == 1 &&
        guid_is(get(input, "type"), "1ad52a8e-5e741920"))
        return "";
    if (!guid_is(proto, "17d66d26-726b7dec") || length(pins) != 3 ||
        !guid_is(get(input, "type"), "79b90856-75d070ff"))
        return NULL;
    const val *param = get(resolve(ctx, get(input, "source")), "parameter");
    const val *code = get(param, "value");
    if (!guid_is(get(param, "type"), "79b90856-75d070ff") || !is(code, UNSIGNED) ||
        code->as.unsigned_integer >= sizeof(comparisons) / sizeof(*comparisons))
        return NULL;
    return comparisons[code->as.unsigned_integer];
}
typedef struct {
    const char *op, *type, *infix;
    bool unary;
} signature;

static bool parameter_type(const val *fields, nmf_guid_t *out)
{
    const val *v = get(fields, "parameter");
    if (!v)
        v = get(fields, "direct");
    if (!v)
        v = get(fields, "shared");
    return nmf_ast_guid(get(v, "type"), out);
}
static bool accepts(const nmf_catalog_t *c, nmf_guid_t a, nmf_guid_t b)
{
    if (nmf_guid_equal(a, b))
        return true;
    /* Native casts between scalar parameters are broader than the declared
     * operation overloads. Never infer a cast while checking a lifted wire. */
    if (nmf_guid_equal(a, NMF_GUID_BOOL) || nmf_guid_equal(b, NMF_GUID_BOOL) ||
        nmf_guid_equal(a, NMF_GUID_INT) || nmf_guid_equal(b, NMF_GUID_INT) ||
        nmf_guid_equal(a, NMF_GUID_FLOAT) || nmf_guid_equal(b, NMF_GUID_FLOAT))
        return false;
    return c->compatible && c->compatible(c->user, a, b);
}
static bool signature_of(const nmf_catalog_t *c, const val *key, const val *left, const val *right,
                         const val *result, signature *out)
{
    nmf_guid_t guid, x, y, z;
    if (!c || c->size != sizeof(*c) || !c->operation || !c->operation_function || !c->type_name ||
        !nmf_ast_guid(key, &guid) || !parameter_type(left, &x) || !parameter_type(right, &y) ||
        !parameter_type(result, &z))
        return false;
    size_t count = 0;
    out->op = c->operation(c->user, guid, &count);
    bool builtin = nmf_guid_equal(z, NMF_GUID_INT) || nmf_guid_equal(z, NMF_GUID_BOOL) ||
                   nmf_guid_equal(z, NMF_GUID_FLOAT) || nmf_guid_equal(z, NMF_GUID_STRING);
    out->type = nmf_guid_equal(z, NMF_GUID_INT)      ? "int"
                : nmf_guid_equal(z, NMF_GUID_BOOL)   ? "bool"
                : nmf_guid_equal(z, NMF_GUID_FLOAT)  ? "float"
                : nmf_guid_equal(z, NMF_GUID_STRING) ? "str"
                                                     : c->type_name(c->user, z);
    nmf_guid_t back;
    if (!builtin && out->type && c->type && (!c->type(c->user, out->type, &back) || !nmf_guid_equal(z, back)))
        return false;
    out->infix = guid_is(key, "33cc6b49-3589282b") ? "+" : guid_is(key, "67641171-6499077a") ? "-" : NULL;
    out->unary = nmf_guid_equal(y, NMF_GUID_NONE);
    if (!out->op || !*out->op || !out->type || !*out->type)
        return false;
    for (size_t i = 0; i < count; i++) {
        nmf_operation_function_t f;
        if (!c->operation_function(c->user, guid, i, &f))
            break;
        if (accepts(c, x, f.input1) && accepts(c, f.result, z) &&
            (accepts(c, y, f.input2) || (out->unary && !f.input2.d1 && !f.input2.d2)))
            return true;
    }
    return false;
}
/* Op stores its registry key in two signed int locals. Match the full
 * input/result signature, just as for a lazy ParameterOperation. */
static bool integer_value(const val *v, int32_t *out)
{
    if (is(v, UNSIGNED) && v->as.unsigned_integer <= INT32_MAX)
        *out = (int32_t)v->as.unsigned_integer;
    else if (is(v, SIGNED) && v->as.signed_integer >= INT32_MIN && v->as.signed_integer <= INT32_MAX)
        *out = (int32_t)v->as.signed_integer;
    else
        return false;
    return true;
}
static bool local_integer(const val *fields, int32_t *out)
{
    const val *param = get(fields, "parameter");
    return guid_is(get(param, "type"), "5a5716fd-44e276d7") && integer_value(get(param, "value"), out);
}
/* The guid of the operation the host gives a name; false where it cannot
 * look one up. */
static bool operation_named(const nmf_catalog_t *c, const char *name, nmf_guid_t *out)
{
    return c && c->size >= offsetof(nmf_catalog_t, operation_named) + sizeof(c->operation_named) &&
           c->operation_named && c->operation_named(c->user, name, out);
}
static bool block_operation(const nmf_catalog_t *catalog, const val *proto, const val *body,
                            fields_of resolve, void *ctx, signature *sig)
{
    const val *locals = get(body, "locals"), *pins = get(body, "pins"), *outs = get(body, "pouts");
    int32_t hi, lo;
    if (!guid_is(proto, "2d5d6d01-6a353eb0") || length(pins) != 2 || length(outs) != 1 ||
        length(locals) < 3 || !local_integer(resolve(ctx, at(locals, 1)), &hi) ||
        !local_integer(resolve(ctx, at(locals, 2)), &lo))
        return false;
    char text[18];
    snprintf(text, sizeof(text), "%08x-%08x", (uint32_t)hi, (uint32_t)lo);
    val key = {.kind = NMF_VALUE_GUID, .as.text = word(text)};
    return signature_of(catalog, &key, resolve(ctx, at(pins, 0)), resolve(ctx, at(pins, 1)),
                        resolve(ctx, at(outs, 0)), sig);
}

/* Switch On Parameter uses output zero for no match and output i for
 * pin i. Only constant, distinct integer labels have ordinary case semantics. */
static bool switch_labels(const val *proto, const val *pins, size_t n, fields_of resolve, void *ctx,
                          int32_t *labels)
{
    if (!guid_is(proto, "4c42aace-1da45635") || length(pins) != n || n < 2)
        return false;
    for (size_t i = 0; i < n; i++) {
        const val *f = resolve(ctx, at(pins, i)), *in = get(f, "direct");
        if (!i && !in)
            in = get(f, "shared");
        if (!guid_is(get(in, "type"), "5a5716fd-44e276d7"))
            return false;
        if (!i)
            continue;
        if (!local_integer(resolve(ctx, get(in, "source")), &labels[i]))
            return false;
        for (size_t j = 1; j < i; j++)
            if (labels[j] == labels[i])
                return false;
    }
    return true;
}

static bool selector(const val *proto, const val *body, size_t inputs, fields_of resolve, void *ctx)
{
    const val *pins = get(body, "pins"), *outs = get(body, "pouts");
    nmf_guid_t result, input;
    if (!guid_is(proto, "63eb2b0c-27e2767e") || !inputs || length(pins) != inputs ||
        length(outs) != 1 || !parameter_type(resolve(ctx, at(outs, 0)), &result))
        return false;
    each(i, pins)
        if (!parameter_type(resolve(ctx, at(pins, i)), &input) || !nmf_guid_equal(result, input))
            return false;
    return true;
}

typedef struct {
    symbol *node;
    const char *op;
    size_t pin;
    symbol *target;
    signature computation;
    int32_t *labels;
    size_t parent, arm, group; /* one-based parent and fan-in leader, zero for a root */
} fold;

static bool immediate(const route *r)
{
    return !r->initial && !r->current;
}

/* A set of distinct, exclusive immediate sources activating exactly the
 * same native input has a single latch. Keep every edge identity in any(). */
static void group_inputs(route *edges, size_t count, fold *plan)
{
    for (size_t i = 0; i < count; i++) {
        if (plan[i].group || !immediate(edges + i))
            continue;
        size_t n = 0;
        bool exclusive = true;
        for (size_t j = 0; j < count && exclusive; j++) {
            if (!same_ref(edges[j].dst, edges[i].dst))
                continue;
            if (j < i || plan[j].parent || !immediate(edges + j)) {
                exclusive = false;
                break;
            }
            n++;
            for (size_t k = 0; k < count; k++)
                if (k != j && immediate(edges + k) && same_ref(edges[k].src, edges[j].src)) {
                    exclusive = false;
                    break;
                }
        }
        if (n > 1 && exclusive)
            for (size_t j = i; j < count; j++)
                if (same_ref(edges[j].dst, edges[i].dst))
                    plan[j].group = i + 1;
    }
}

static size_t entry_edge(route *edges, size_t count, fold *plan, const val *port)
{
    size_t first = count;
    for (size_t i = 0; i < count; i++) {
        if (!same_ref(edges[i].dst, port))
            continue;
        if (!immediate(edges + i) || (first != count && plan[i].group != first + 1))
            return count;
        if (first == count)
            first = i;
    }
    return first;
}
static size_t output_index(const val *ports, const val *symbol)
{
    each(i, ports) if (same_ref(at(ports, i), symbol)) return i;
    return SIZE_MAX;
}
typedef enum { SINGLE_ACTIONS, SHARED_ACTIONS } action_pass;

static bool plan_actions(projection *p, const val *b, route *edges, size_t count, fold *plan, action_pass pass)
{
    const val *nodes = get(b, "nodes");
    each(k, nodes)
    {
        symbol *s = lookup(p, at(nodes, k));
        if (!s)
            continue;
        const val *body = behavior(s), *in = get(body, "inputs"), *out = get(body, "outputs");
        if (length(in) != 1)
            continue;
        size_t entry = entry_edge(edges, count, plan, at(in, 0));
        if (entry == count || (plan[entry].group != 0) != (pass == SHARED_ACTIONS))
            continue;
        const val *proto = get(body, "prototype"), *pins = get(body, "pins");
        if (block_operation(p->catalog, proto, body, project_fields, p, &plan[entry].computation)) {
            plan[entry].node = s;
            plan[entry].target = lookup(p, at(get(body, "pouts"), 0));
            if (!plan[entry].target)
                return false;
            continue;
        }
        const char *op = predicate(proto, pins, project_fields, p);
        int32_t *labels = NULL;
        if (!op || length(out) != 2) {
            if (!guid_is(proto, "4c42aace-1da45635") || length(out) < 2)
                continue;
            labels = nmf_arena_alloc(p->arena, length(out) * sizeof(*labels));
            if (!labels)
                return false;
            if (!switch_labels(proto, pins, length(out), project_fields, p, labels))
                continue;
            bool constant = true;
            for (size_t i = 1; i < length(pins); i++) {
                symbol *local = lookup(p, get(get(project_fields(p, at(pins, i)), "direct"), "source"));
                if (!local || !type(local->object, "ParameterLocal") || local->written)
                    constant = false;
            }
            if (!constant)
                continue;
        }
        bool valid = true;
        size_t exits = 0;
        for (size_t i = 0; i < count; i++) {
            if (output_index(out, edges[i].src) == SIZE_MAX)
                continue;
            if (!immediate(edges + i) || plan[i].group || plan[i].parent) {
                valid = false;
                break;
            }
            exits++;
        }
        /* Leave feedback explicit: a cycle of nested branches has no
         * outer event from which to print the component. */
        for (size_t i = entry; valid; i = plan[i].parent - 1) {
            if (output_index(out, edges[i].src) != SIZE_MAX)
                valid = false;
            if (!plan[i].parent)
                break;
        }
        if (!valid || !exits)
            continue;
        plan[entry].node = s;
        plan[entry].labels = labels;
        plan[entry].op = op;
        for (size_t i = 0; i < count; i++) {
            size_t arm = output_index(out, edges[i].src);
            if (arm != SIZE_MAX) {
                plan[i].parent = entry + 1;
                plan[i].arm = arm;
            }
        }
    }
    /* Split very deep trees at a native port rather than exceeding the
     * source nesting limit or recursing indefinitely. */
    for (size_t i = 0; i < count; i++) {
        size_t depth = 0;
        for (size_t j = i; plan[j].parent; j = plan[j].parent - 1) {
            if (++depth <= 16)
                continue;
            size_t parent = plan[j].parent;
            plan[parent - 1].node = NULL;
            for (size_t k = 0; k < count; k++)
                if (plan[k].parent == parent)
                    plan[k].parent = 0;
            break;
        }
    }
    return true;
}

/* A single scalar Identity copies its pin to its output and a single
 * receiving local. Move that destination into the assignment, so changing
 * the left hand side changes the graph. Retain the node's completion pulse. */
static bool scalar_type(const val *v)
{
    return guid_is(v, "1ad52a8e-5e741920") || guid_is(v, "5a5716fd-44e276d7");
}
static void assignments(projection *p, const val *b, route *edges, size_t count, fold *plan)
{
    const val *nodes = get(b, "nodes");
    each(k, nodes)
    {
        symbol *s = lookup(p, at(nodes, k));
        if (!s)
            continue;
        const val *body = behavior(s), *ins = get(body, "inputs"), *pins = get(body, "pins"),
                  *pouts = get(body, "pouts");
        if (selector(get(body, "prototype"), body, length(ins), project_fields, p)) {
            symbol *output = lookup(p, at(pouts, 0));
            if (!output || !type(output->object, "ParameterOut"))
                continue;
            /* Each activation retains its original input latch, even if
             * multiple routes share it or another route has a delay. */
            for (size_t edge = 0; edge < count; edge++) {
                size_t i = output_index(ins, edges[edge].dst);
                if (!immediate(edges + edge) || i == SIZE_MAX)
                    continue;
                plan[edge].node = s;
                plan[edge].target = output;
                plan[edge].pin = i;
            }
            continue;
        }
        if (!guid_is(get(body, "prototype"), "15151652-aeefffd5") || length(ins) != 1 || length(pins) != 1 ||
            length(pouts) != 1)
            continue;
        size_t index = entry_edge(edges, count, plan, at(ins, 0));
        if (index == count)
            continue;
        symbol *output = lookup(p, at(pouts, 0));
        /* An output whose destinations its node already shows is left there. */
        if (!output || !type(output->object, "ParameterOut") || output->edited || output->routed)
            continue;
        const val *f = output->object->as.object.fields, *dest = get(f, "destinations");
        const val *t = get(get(f, "parameter"), "type");
        if (!scalar_type(t) || length(dest) != 1 ||
            !nmf_ast_value_equal(t, get(get(project_fields(p, at(pins, 0)), "direct"), "type")))
            continue;
        symbol *local = lookup(p, at(dest, 0));
        if (!local || !type(local->object, "ParameterLocal") ||
            !nmf_ast_value_equal(t, get(get(local->object->as.object.fields, "parameter"), "type")))
            continue;
        val *trimmed = copy_except(p->arena, f, (const char *[]){"destinations", NULL}, 0);
        if (!trimmed)
            return;
        output->object->as.object.fields = trimmed;
        output->edited = true;
        plan[index].node = s;
        plan[index].target = local;
    }
}

/* A pin name belongs to one native node. Look up the ParameterIn's
 * saved name, independent of the symbol chosen for the object declaration.
 * Projection and restoration must agree even for shared or repeated pins. */
typedef enum { PIN_UNIQUE, PIN_MISSING, PIN_AMBIGUOUS, PIN_WRONG_POSITION } pin_match;

static pin_match match_pin(const val *pins, fields_of resolve, void *ctx, nmf_text_t name, size_t expected,
                           size_t *position)
{
    if (!name.size || memchr(name.data, 0, name.size))
        return PIN_MISSING;
    size_t found = SIZE_MAX;
    each(i, pins)
    {
        const val *other = get(resolve(ctx, at(pins, i)), "name");
        if (!is(other, STRING) || !nmf_text_equal(other->as.text, name))
            continue;
        if (found != SIZE_MAX)
            return PIN_AMBIGUOUS;
        found = i;
    }
    if (found == SIZE_MAX)
        return PIN_MISSING;
    if (position)
        *position = found;
    return position || found == expected ? PIN_UNIQUE : PIN_WRONG_POSITION;
}

static bool write_pin(projection *p, symbol *node, size_t index)
{
    const val *pins = get(behavior(node), "pins");
    symbol *pin = index < length(pins) ? lookup(p, at(pins, index)) : NULL;
    if (pin && pin->via_text.size) {
        /* The value the pin's line would give; the statement ends `via`.
         * A Selector's input started from more than one place gives it
         * in each statement that starts it. */
        const val *body = behavior(node);
        if (pin->via_written &&
            !selector(get(body, "prototype"), body, length(get(body, "inputs")), project_fields, p))
            return false;
        pin->via_written = p->via_shown = true;
        nmf_append(p->out, pin->via_text.data, pin->via_text.size);
        return !p->out->failed;
    }
    const val *name = p->readable && index < length(pins)
                          ? get(project_fields(p, at(pins, index)), "name") : NULL;
    nmf_printf(p->out, "%s.pin[", node->label.data);
    if (is(name, STRING) && match_pin(pins, project_fields, p, name->as.text, index, NULL) == PIN_UNIQUE)
        nmf_literal_write_string(p->out, name->as.text);
    else
        nmf_printf(p->out, "%zu", index);
    nmf_append(p->out, "]", 1);
    return !p->out->failed;
}
/* Ends a statement with `tail`, after ` via node` when it shows a pin's
 * value, or `via node.in[k]` for one input of several. `via` starts the
 * next line when the line would be long. */
static bool end_statement(projection *p, const val *b, const fold *f, size_t line, int depth, const char *tail)
{
    const val *ins = get(behavior(f->node), "inputs");
    bool via = p->via_shown;
    p->via_shown = false;
    /* The line the statement ends on, which may start before it: `then `. */
    while (line && p->out->data[line - 1] != '\n')
        line--;
    for (int wrap = 0; wrap < 2; wrap++) {
        size_t mark = p->out->size;
        if (via && wrap)
            nmf_printf(p->out, "\n%*svia ", depth + 4, "");
        else if (via)
            nmf_printf(p->out, " via ");
        if (via && length(ins) == 1)
            nmf_printf(p->out, "%s", f->node->label.data);
        else if (via && !endpoint(p, b, at(ins, f->pin), true))
            return false;
        nmf_printf(p->out, "%s", tail);
        size_t end = p->out->size;
        while (end > mark && p->out->data[end - 1] == '\n')
            end--;
        if (!via || wrap || end - line <= 100)
            break;
        p->out->size = mark;
    }
    return !p->out->failed;
}

/* The k-th link a body looks at. Of the nodes an output starts, the one it
 * links last runs first, so a readable body lists its links last first and
 * its statements run in the order written. */
static size_t body_link(const projection *p, size_t count, size_t k)
{
    return p->readable ? count - 1 - k : k;
}
static bool write_action(projection *p, const val *b, route *edges, size_t count, fold *plan, size_t i,
                         int depth, val *routes);
/* After the statement edge i writes, what the node it starts runs from
 * each output: `then x.in[k]` for one emit from its only output, else a
 * `then { ... }` or `then out[k] { ... }` per output; then the end. */
/* The edge a statement's node runs next when the statement reads as a
 * link of a chain: one emit or assignment from the node's only output. */
static size_t chained_edge(projection *p, const route *edges, size_t count, const fold *plan, size_t i)
{
    symbol *in = lookup(p, edges[i].dst);
    size_t merged = 0, only = SIZE_MAX;
    for (size_t j = 0; j < count; j++)
        if (edges[j].merged && edges[j].start == i)
            merged++, only = j;
    bool statement = only != SIZE_MAX && (!plan[only].node || plan[only].target);
    return merged == 1 && in && length(get(in->port_owner, "outputs")) == 1 && statement ? only : SIZE_MAX;
}
static bool marks_loop(projection *p, const val *b, const route *edges, size_t count, const fold *plan,
                       size_t link);
static bool write_thens(projection *p, const val *b, route *edges, size_t count, fold *plan, size_t i,
                        int depth, val *routes)
{
    symbol *in = lookup(p, edges[i].dst);
    const val *node = in ? in->port_owner : NULL, *outs = get(node, "outputs");
    size_t next = chained_edge(p, edges, count, plan, i);
    bool wrapped = p->chain_wrapped;
    p->chain_wrapped = false;
    if (next != SIZE_MAX) {
        /* Each link of a chain starts a line, unless the chain is one emit
         * that fits on the statement's line. */
        bool emit = !plan[next].node;
        bool wrap = wrapped || !emit || chained_edge(p, edges, count, plan, next) != SIZE_MAX;
        if (!emit) {
            nmf_printf(p->out, "\n%*sthen ", depth + 4, "");
            p->chained = p->chain_wrapped = true;
            return write_action(p, b, edges, count, plan, next, depth, routes);
        }
        size_t line = p->out->size;
        while (line && p->out->data[line - 1] != '\n')
            line--;
        for (int w = wrap; w < 2; w++) {
            size_t mark = p->out->size;
            nmf_printf(p->out, w ? "\n%*sthen " : " then ", depth + 4, "");
            if (!endpoint(p, b, edges[next].dst, true))
                return false;
            if (marks_loop(p, b, edges, count, plan, next))
                nmf_printf(p->out, " loops");
            wrap = w;
            if (w || p->out->size - line + 1 <= 100)
                break;
            p->out->size = mark;
        }
        push(routes, edges[next].identity);
        edges[next].written = true;
        p->chain_wrapped = wrap;
        return write_thens(p, b, edges, count, plan, next, depth, routes);
    }
    /* After a chain that took lines, its blocks sit under its links. */
    int base = wrapped ? depth + 4 : depth;
    bool first = true;
    each(k, outs) {
        bool any = false;
        for (size_t j = 0; j < count; j++)
            any = any || (edges[j].merged && edges[j].start == i && same_ref(edges[j].src, at(outs, k)));
        if (!any)
            continue;
        nmf_printf(p->out, first ? " then " : "%*s} then ", base, "");
        first = false;
        if (length(outs) != 1) {
            symbol *io = lookup(p, at(outs, k));
            if (!io || !io->label.data)
                return false;
            if (get(node, "prototype") && generic_pulse(io, true))
                nmf_printf(p->out, "out[%zu] ", k);
            else {
                nmf_append(p->out, "out[", 4);
                pulse_name(p, node, io, true);
                nmf_append(p->out, "] ", 2);
            }
        }
        nmf_printf(p->out, "{\n");
        for (size_t n = 0; n < count; n++) {
            const size_t j = body_link(p, count, n);
            if (edges[j].merged && edges[j].start == i && same_ref(edges[j].src, at(outs, k)) &&
                !edges[j].written && !write_action(p, b, edges, count, plan, j, base + 4, routes))
                return false;
        }
    }
    if (first)
        nmf_printf(p->out, ";\n");
    else
        nmf_printf(p->out, "%*s}\n", base, "");
    return !p->out->failed;
}
/* Consume identities in source order. An edge can simultaneously be the
 * exit of one decision and the activation of the next. */
static bool write_action(projection *p, const val *b, route *edges, size_t count, fold *plan, size_t i,
                         int depth, val *routes)
{
    fold *f = plan + i;
    int pad = p->chained ? 0 : depth; /* A chain's link follows `then `. */
    p->chained = false;
    if (edges[i].written)
        return false;
    for (size_t j = i; j < count; j++) {
        if (j != i && (!f->group || plan[j].group != i + 1))
            continue;
        push(routes, edges[j].identity);
        edges[j].written = true;
        if (!f->group)
            break;
    }
    if (!f->node) {
        nmf_printf(p->out, "%*semit ", pad, "");
        if (!endpoint(p, b, edges[i].dst, true))
            return false;
        /* An emit that closes a loop says so, which lets the loop compile. */
        if (marks_loop(p, b, edges, count, plan, i))
            nmf_printf(p->out, " loops");
        return write_thens(p, b, edges, count, plan, i, depth, routes);
    }
    size_t line = p->out->size;
    p->via_shown = false;
    if (f->target) {
        signature sig = f->computation;
        /* A Local is written; the node's own output gets its name here. */
        nmf_printf(p->out, "%*s%s%s = ", pad, "", type(f->target->object, "ParameterOut") ? "let " : "",
                   f->target->object->name.text.data);
        if (sig.op && !sig.infix) {
            write_operation(p->out, p->operations, sig.op);
            nmf_append(p->out, "(", 1);
        }
        if (!write_pin(p, f->node, f->pin))
            return false;
        if (sig.infix) {
            nmf_printf(p->out, " %s ", sig.infix);
            if (!write_pin(p, f->node, 1))
                return false;
        } else if (sig.op) {
            if (!sig.unary) {
                nmf_append(p->out, ", ", 2);
                if (!write_pin(p, f->node, 1))
                    return false;
            }
            nmf_append(p->out, ")", 1);
        }
        return end_statement(p, b, f, line, depth, "") && write_thens(p, b, edges, count, plan, i, depth, routes);
    }
    nmf_printf(p->out, "%*s%s ", depth, "", f->labels ? "case" : "if");
    bool written = true;
    if (!f->labels && *f->op) {
        written = write_pin(p, f->node, 1);
        nmf_printf(p->out, " %s ", f->op);
        written = written && write_pin(p, f->node, 2);
    } else
        written = write_pin(p, f->node, 0);
    if (!written || !end_statement(p, b, f, line, depth, " {\n"))
        return false;
    size_t n = length(get(behavior(f->node), "outputs"));
    for (size_t k = 0; k < n; k++) {
        size_t arm = f->labels ? (k + 1) % n : k;
        if (f->labels) {
            if (arm)
                nmf_printf(p->out, "%*s%d: {\n", depth + 4, "", f->labels[arm]);
            else
                nmf_printf(p->out, "%*sdefault: {\n", depth + 4, "");
        } else if (arm) {
            size_t j = 0;
            while (j < count && !(plan[j].parent == i + 1 && plan[j].arm == arm))
                j++;
            if (j == count)
                break;
            nmf_printf(p->out, "%*s} else {\n", depth, "");
        }
        for (size_t m = 0; m < count; m++) {
            const size_t j = body_link(p, count, m);
            if (plan[j].parent == i + 1 && plan[j].arm == arm &&
                !write_action(p, b, edges, count, plan, j, depth + (f->labels ? 8 : 4), routes))
                return false;
        }
        if (f->labels)
            nmf_printf(p->out, "%*s}\n", depth + 4, "");
    }
    nmf_printf(p->out, "%*s}\n", depth, "");
    return true;
}
/* The library a node names its block through: one whose settings add
 * slots the node has, which only the library's declaration lists. */
static const char *setting_library(projection *p, const val *body, const val *proto, const char *name)
{
    const char *library = nmf_setting_slots_library(name);
    const nmf_catalog_t *c = p->catalog;
    nmf_guid_t guid;
    nmf_prototype_info_t info = {0};
    nmf_entry_t entry = library && c && c->lookup && c->describe && nmf_ast_guid(proto, &guid)
                            ? c->lookup(c->user, guid) : 0;
    if (!entry || c->describe(c->user, entry, &info))
        return NULL;
    return length(get(body, "pins")) > info.slots[NMF_SLOT_IN] ||
                   length(get(body, "pouts")) > info.slots[NMF_SLOT_OUT]
               ? library : NULL;
}
static const char *prototype_name(projection *p, const val *v)
{
    const nmf_catalog_t *c = p->catalog;
    nmf_guid_t guid;
    if (!c || !c->lookup || !c->find || !c->describe || !nmf_ast_guid(v, &guid))
        return NULL;
    nmf_entry_t entry = c->lookup(c->user, guid);
    nmf_prototype_info_t info = {0};
    if (!entry || c->describe(c->user, entry, &info) || !info.name || !*info.name ||
        c->find(c->user, info.name) != entry)
        return NULL;
    return info.name;
}

/* Only used on generated port lists, headers and single emits.
 * All literals here have already been escaped. Leave long forms intact. */
static bool single_line(nmf_buffer_t *out, size_t start, bool join_previous)
{
    char line[100];
    size_t n = 0;
    if (out->failed || out->size <= start || out->data[out->size - 1] != '\n')
        return false;
    for (size_t i = start; i < out->size - 1; i++) {
        if (n == sizeof(line))
            return false;
        char c = out->data[i];
        if (c == '\n') {
            while (i + 1 < out->size && out->data[i + 1] == ' ')
                i++;
            if ((n && line[n - 1] == '(') || out->data[i + 1] == ')')
                continue;
            c = ' ';
        }
        line[n++] = c;
    }
    /* Adjacent relays read as a chain. Drop the intervening blank line. */
    out->size = join_previous && start ? start - 1 : start;
    nmf_append(out, line, n);
    nmf_append(out, "\n", 1);
    return true;
}

/* Present the graph from its entry pulses outwards. Use edge indices as
 * a queue, leaving the folding plan and the order of simultaneous emits
 * untouched. Unreachable components keep their relative file order. */
static size_t *reading_order(projection *p, const val *b, route *edges, size_t count)
{
    size_t *order = nmf_arena_alloc(p->arena, count * sizeof(*order));
    if (!order)
        return NULL;
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        symbol *src = lookup(p, edges[i].src), *dst = lookup(p, edges[i].dst);
        if (!src || !dst || !src->port_owner || !dst->port_owner)
            return NULL;
        edges[i].from_graph = src->port_owner;
        edges[i].to_graph = dst->port_owner;
        if (src->port_owner == b) {
            order[n++] = i;
            edges[i].queued = true;
        }
    }
    for (size_t head = 0; head < n; head++) {
        const val *next = edges[order[head]].to_graph;
        for (size_t i = 0; i < count; i++)
            if (!edges[i].queued && edges[i].from_graph == next) {
                order[n++] = i;
                edges[i].queued = true;
            }
    }
    for (size_t i = 0; i < count; i++)
        if (!edges[i].queued)
            order[n++] = i;
    return order;
}

/* How a graph's links read: which edges become statements, and of what kind.
 * Planning prints nothing, so a graph plans before its children print and
 * they can leave to its statements what those show. */
typedef struct {
    route *edges;
    fold *plan;
} link_plan;
static bool plan_links(projection *p, const val *b, link_plan *out)
{
    const val *links = get(b, "links");
    *out = (link_plan){0};
    if (!length(links))
        return true;
    route *edges = nmf_arena_alloc(p->arena, length(links) * sizeof(route));
    if (!edges)
        return false;
    each(i, links)
    {
        symbol *s = lookup(p, at(links, i));
        route *e = edges + i;
        if (!s)
            return false;
        const val *c = get(s->object->as.object.fields, "connection");
        e->src = get(c, "from");
        e->dst = get(c, "to");
        if (!is(e->src, REF) || !is(e->dst, REF) || !native_delay(get(c, "current_delay"), &e->current) ||
            !native_delay(get(c, "initial_delay"), &e->initial))
            return false;
    }
    fold *plan = nmf_arena_alloc(p->arena, length(links) * sizeof(*plan));
    if (!plan)
        return false;
    /* A branch with several destinations may feed a shared input. Keep
     * the decision in its parent body before grouping remaining fan-in. */
    if (!plan_actions(p, b, edges, length(links), plan, SINGLE_ACTIONS))
        return false;
    group_inputs(edges, length(links), plan);
    if (!plan_actions(p, b, edges, length(links), plan, SHARED_ACTIONS))
        return false;
    assignments(p, b, edges, length(links), plan);
    out->edges = edges;
    out->plan = plan;
    return true;
}
/* The pins of its node a statement reads, in the order it writes them. */
static size_t statement_pins(const fold *f, size_t pins[2])
{
    if (f->target) {
        pins[0] = f->pin;
        pins[1] = 1;
        return f->computation.infix || (f->computation.op && !f->computation.unary) ? 2 : 1;
    }
    if (!f->labels && f->op && *f->op) {
        pins[0] = 1;
        pins[1] = 2;
        return 2;
    }
    pins[0] = 0;
    return 1;
}
/* A pin one statement alone reads shows its value there. Only a plain
 * assignment can name one input of several, `via node.in[k]`. */
static void mark_via(projection *p, const val *b, const link_plan *lp)
{
    const val *links = get(b, "links");
    for (int pass = 0; lp->plan && pass < 2; pass++)
        each(i, links) {
            const fold *f = lp->plan + i;
            if (!f->node || (f->group && f->group != i + 1))
                continue;
            size_t read[2], n = statement_pins(f, read);
            bool plain = f->target && !f->computation.op && !f->computation.infix;
            size_t weight = plain || length(get(behavior(f->node), "inputs")) == 1 ? 1 : 2;
            bool shows_via = false;
            /* Each statement that starts a Selector's input gives its value. */
            const val *body = behavior(f->node);
            bool select = plain && selector(get(body, "prototype"), body, length(get(body, "inputs")),
                                            project_fields, p);
            for (size_t k = 0; k < n; k++) {
                symbol *pin = lookup(p, at(get(body, "pins"), read[k]));
                if (pin && !pass)
                    pin->assigned += weight;
                else if (pin)
                    pin->via = pin->assigned == 1 || select;
                shows_via = shows_via || (pin && pin->via);
            }
            /* The statement names the output it writes. */
            if (pass && f->target && type(f->target->object, "ParameterOut"))
                f->target->stated = true;
            /* A case statement shows its switch's labels, a comparison its
             * Test's operator. */
            for (size_t k = 1; pass && shows_via && f->labels && k < length(get(behavior(f->node), "pins")); k++) {
                symbol *pin = lookup(p, at(get(behavior(f->node), "pins"), k));
                if (pin)
                    pin->labelled = true;
            }
            symbol *operator = pass && shows_via && !f->target && !f->labels && f->op && *f->op
                                   ? lookup(p, at(get(behavior(f->node), "pins"), 0)) : NULL;
            if (operator)
                operator->labelled = true;
        }
}

/* Which outputs read as `then` after the statement starting their node: a
 * child started by one immediate link, from its own statement rather than
 * a decision's, whose output's links all run at once, each written alone.
 * Following each such output back to its statement must reach a handler,
 * not loop. */
static void plan_thens(projection *p, const val *b, route *edges, size_t count, const fold *plan)
{
    for (size_t i = 0; i < count; i++) {
        edges[i].merged = false;
        symbol *out = lookup(p, edges[i].src);
        const val *node = out ? out->port_owner : NULL;
        if (!node || node == b)
            continue;
        size_t starts = 0, start = 0;
        for (size_t j = 0; j < count; j++) {
            symbol *in = lookup(p, edges[j].dst);
            if (in && in->port_owner == node)
                starts++, start = j;
        }
        if (starts != 1 || !immediate(edges + start) || plan[start].group ||
            (plan[start].node && !plan[start].target))
            continue;
        bool alone = true;
        for (size_t j = 0; j < count && alone; j++)
            if (same_ref(edges[j].src, edges[i].src))
                alone = immediate(edges + j) && !plan[j].parent && !plan[j].group;
        edges[i].merged = alone;
        edges[i].start = start;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < count; i++) {
            size_t e = i, steps = 0;
            while (steps++ <= count) {
                if (edges[e].merged)
                    e = edges[e].start;
                else if (plan[e].group && plan[e].group - 1 != e)
                    e = plan[e].group - 1;
                else if (plan[e].parent)
                    e = plan[e].parent - 1;
                else
                    break;
            }
            if (steps <= count + 1 && !edges[e].merged && !(plan[e].group && plan[e].group - 1 != e) &&
                !plan[e].parent)
                continue;
            for (size_t j = 0; j < count; j++)
                if (edges[j].merged && same_ref(edges[j].src, edges[i].src)) {
                    edges[j].merged = false;
                    changed = true;
                }
        }
    }
}

/* Whether a delayed link closes a loop in its graph: its destination
 * reaches its source through the graph's links, any node passing a pulse
 * from each of its inputs to each of its outputs. */
static uint64_t file_id(const symbol *s);
static uint64_t port_id(projection *p, const val *port)
{
    const symbol *s = lookup(p, port);
    return s ? file_id(s) : 0;
}
/* Whether the ports `from` and `to` follow one another in the loop of
 * `ids` from `begin` to `end`. */
static bool on_loop(const uint32_t *ids, size_t begin, size_t end, uint64_t from, uint64_t to)
{
    for (size_t i = begin; from && to && i < end; i++)
        if (ids[i] == from && ids[i + 1 < end ? i + 1 : begin] == to)
            return true;
    return false;
}
/* Whether emit `link` marks a same-frame loop the saved document has and
 * no proof bounds: the loop's other emits are written already, so a loop
 * has one mark, on the emit that closes it. */
static bool counter_loop(projection *p, const val *b, const route *edges, size_t count, const fold *plan,
                         size_t link);
static bool marks_loop(projection *p, const val *b, const route *edges, size_t count, const fold *plan,
                       size_t link)
{
    if (counter_loop(p, b, edges, count, plan, link))
        return true;
    if (!p->loops)
        return false;
    uint64_t from = port_id(p, edges[link].src), to = port_id(p, edges[link].dst);
    for (size_t begin = 0, end; begin < p->loops->count; begin = end + 1) {
        for (end = begin; end < p->loops->count && p->loops->ids[end];)
            end++;
        if (!on_loop(p->loops->ids, begin, end, from, to))
            continue;
        bool last = true;
        for (size_t k = 0; last && k < count; k++)
            last = k == link || edges[k].written || plan[k].node ||
                   !on_loop(p->loops->ids, begin, end, port_id(p, edges[k].src), port_id(p, edges[k].dst));
        if (last)
            return true;
    }
    return false;
}
/* Whether emit `link` closes a same-frame loop through a Counter, which the
 * compiler bounds only when it models every block on the loop: the loop's
 * other links have no delay and are written already, so a loop has one
 * mark, on the emit that closes it. */
/* Whether a node is a Counter, or a graph that holds one. */
static bool holds_counter(projection *p, const val *body, int depth)
{
    if (guid_is(get(body, "prototype"), "998f000f-f000f899"))
        return true;
    if (depth > 64)
        return false;
    each(i, get(body, "nodes")) if (holds_counter(p, behavior(lookup(p, at(get(body, "nodes"), i))), depth + 1))
        return true;
    return false;
}
static bool counter_loop(projection *p, const val *b, const route *edges, size_t count, const fold *plan,
                         size_t link)
{
    const val *nodes = get(b, "nodes");
    size_t size = count ? count : 1;
    uint8_t *seen = nmf_arena_alloc(p->arena, size * sizeof(*seen));
    size_t *queue = nmf_arena_alloc(p->arena, 2 * size * sizeof(*queue));
    uint8_t *qcounted = nmf_arena_alloc(p->arena, 2 * size * sizeof(*qcounted));
    if (!seen || !queue || !qcounted)
        return false;
    memset(seen, 0, size * sizeof(*seen));
    size_t head = 0, tail = 0;
    queue[tail] = link;
    qcounted[tail++] = 0;
    seen[link] = 1;
    while (head < tail) {
        size_t from = queue[head];
        uint8_t had_counter = qcounted[head++];
        const val *in = edges[from].dst;
        each(i, nodes) {
            const val *body = behavior(lookup(p, at(nodes, i)));
            bool enters = false;
            each(j, get(body, "inputs")) enters = enters || nmf_text_equal(at(get(body, "inputs"), j)->as.text, in->as.text);
            if (!enters)
                continue;
            const uint8_t counter = (uint8_t)(had_counter || holds_counter(p, body, 0));
            const uint8_t bit = (uint8_t)(1u << counter);
            each(j, get(body, "outputs")) {
                const val *out = at(get(body, "outputs"), j);
                if (counter && nmf_text_equal(out->as.text, edges[link].src->as.text))
                    return true;
                for (size_t k = 0; k < count; k++)
                    if (!(seen[k] & bit) && nmf_text_equal(edges[k].src->as.text, out->as.text) &&
                        (edges[k].written || plan[k].node) && !edges[k].current && !edges[k].initial) {
                        seen[k] |= bit;
                        queue[tail] = k;
                        qcounted[tail++] = counter;
                    }
            }
        }
    }
    return false;
}
/* Whether link `link` closes a loop back to itself. */
static bool closes_loop(projection *p, const val *b, const route *edges, size_t count, size_t link)
{
    const val *nodes = get(b, "nodes");
    bool *seen = nmf_arena_alloc(p->arena, (count ? count : 1) * sizeof(*seen));
    size_t *queue = nmf_arena_alloc(p->arena, (count ? count : 1) * sizeof(*queue));
    if (!seen || !queue)
        return false;
    memset(seen, 0, count * sizeof(*seen));
    size_t head = 0, tail = 0;
    queue[tail++] = link;
    seen[link] = true;
    while (head < tail) {
        const val *in = edges[queue[head++]].dst;
        /* The node the pulse enters, and the links that leave it. */
        each(i, nodes) {
            const val *body = behavior(lookup(p, at(nodes, i)));
            bool enters = false;
            each(j, get(body, "inputs")) enters = enters || nmf_text_equal(at(get(body, "inputs"), j)->as.text, in->as.text);
            if (!enters)
                continue;
            each(j, get(body, "outputs")) {
                const val *out = at(get(body, "outputs"), j);
                if (nmf_text_equal(out->as.text, edges[link].src->as.text))
                    return true;
                for (size_t k = 0; k < count; k++)
                    if (!seen[k] && nmf_text_equal(edges[k].src->as.text, out->as.text)) {
                        seen[k] = true;
                        queue[tail++] = k;
                    }
            }
        }
    }
    return false;
}
/* Group immediate fan-out by event. The binding follows emission order.
 * The graph's link order is independent of object-table position. */
static bool handlers(projection *p, const val *b, val *binding, const link_plan *planned, int depth)
{
    const val *links = get(b, "links");
    if (!length(links))
        return true;
    link_plan own;
    if (!planned && !plan_links(p, b, &own))
        return false;
    route *edges = (planned ? planned : &own)->edges;
    fold *plan = (planned ? planned : &own)->plan;
    val *routes = make(p->arena, NMF_VALUE_ARRAY, length(links));
    if (!edges || !plan || !routes)
        return false;
    put(binding, "routes", routes);
    each(i, links)
    {
        edges[i].identity = identity(p, lookup(p, at(links, i)), "BehaviorLink");
        if (!edges[i].identity)
            return false;
    }
    size_t *order = p->readable ? reading_order(p, b, edges, length(links)) : NULL;
    if (p->readable && !order)
        return false;
    if (p->readable)
        plan_thens(p, b, edges, length(links), plan);
    bool previous_short = false;
    each(pos, links)
    {
        size_t i = order ? order[pos] : pos;
        if (plan[i].group)
            i = plan[i].group - 1;
        route *e = edges + i;
        if (e->written || e->merged || plan[i].parent)
            continue;
        nmf_text_t action = {0};
        if (p->readable) {
            bool delayed = e->current || e->initial;
            if (!pulse_endpoint(p, b, delayed ? e->dst : e->src, delayed, &action) || !action.data)
                return false;
            nmf_printf(p->out, "\n");
        }
        if (e->current || e->initial) {
            previous_short = false;
            size_t start = p->out->size;
            if (p->readable)
                nmf_printf(p->out, "%*slink %s =\n%*s", depth, "", action.data, depth + 4, "");
            else
                nmf_printf(p->out, "%*slink delayed_%zu = ", depth, "", i + 1);
            if (!endpoint(p, b, e->src, false))
                return false;
            nmf_printf(p->out, " -> ");
            if (!endpoint(p, b, e->dst, true))
                return false;
            /* A link that closes a loop says so, which lets the loop compile. */
            const bool loops = closes_loop(p, b, edges, length(links), i);
            if (p->readable) {
                nmf_printf(p->out, " {\n");
                int indent = single_line(p->out, start, false) ? depth : depth + 4;
                nmf_printf(p->out, "%*scurrent_delay: %d,\n%*sinitial_delay: %d%s\n", indent + 4, "", e->current,
                           indent + 4, "", e->initial, loops ? "," : "");
                if (loops)
                    nmf_printf(p->out, "%*sloops: true\n", indent + 4, "");
                nmf_printf(p->out, "%*s};\n", indent, "");
            } else
                nmf_printf(p->out, " { current_delay: %d, initial_delay: %d%s };\n", e->current, e->initial,
                           loops ? ", loops: true" : "");
            push(routes, e->identity);
            continue;
        }
        size_t first = length(routes), line = p->out->size;
        nmf_printf(p->out, "%*sflow (", depth, ""); /* Forwarding links in both print modes. */
        if (plan[i].group) {
            nmf_printf(p->out, "any(");
            for (size_t j = i; j < length(links); j++)
                if (plan[j].group == i + 1) {
                    if (p->readable)
                        nmf_printf(p->out, "%s\n%*s", j == i ? "" : ",", depth + 4, "");
                    else if (j != i)
                        nmf_printf(p->out, ", ");
                    if (!endpoint(p, b, edges[j].src, false))
                        return false;
                }
            if (p->readable)
                nmf_printf(p->out, "\n%*s", depth, "");
            nmf_printf(p->out, ")");
        } else {
            size_t start = p->out->size;
            if (!endpoint(p, b, e->src, false))
                return false;
            if (p->readable && p->out->size - line + 3 > 100) {
                p->out->size = start;
                nmf_printf(p->out, "\n%*s", depth + 4, "");
                if (!endpoint(p, b, e->src, false))
                    return false;
                nmf_printf(p->out, "\n%*s", depth, "");
            }
        }
        nmf_printf(p->out, ") {\n");
        if (p->readable && plan[i].group)
            single_line(p->out, line, false);
        for (size_t k = 0; k < length(links); k++) {
            const size_t j = body_link(p, length(links), k);
            route *r = edges + j;
            if (!immediate(r) || plan[j].parent || r->written || !same_ref(r->src, e->src))
                continue;
            if (!write_action(p, b, edges, length(links), plan, j, depth + 4, routes))
                return false;
        }
        if (length(routes) > first + 1)
            put(at(routes, first), "width", number(p->arena, length(routes) - first));
        nmf_printf(p->out, "%*s}\n", depth, "");
        previous_short = p->readable && !plan[i].node && length(routes) == first + 1 &&
                         single_line(p->out, line, previous_short);
    }
    if (length(routes) != length(links))
        return false;
    each(i, links)
    {
        if (at(routes, i) != edges[i].identity)
            put(edges[i].identity, "order", number(p->arena, i));
    }
    return !p->arena->failed;
}

static bool keys_within(const val *record, const char *const *keys);
static bool plain_parameter(projection *p, const val *v);
/* The parameter of the graph an operation's pin only reads, which a wire may
 * name instead of the pin; NULL for a pin that says more. An object of a
 * class related to the pin's is named with the pin's type, `*cast`. */
static const val *shown_operand(projection *p, const val *pin, const char **cast)
{
    *cast = NULL;
    symbol *s = is(pin, REF) ? lookup(p, pin) : NULL;
    const val *f = s && type(s->object, "ParameterIn") ? s->object->as.object.fields : NULL;
    /* A pin that shares another pin's value reads that pin. */
    const char *link = get(f, "direct") ? "direct" : "shared";
    const val *direct = get(f, link), *source = get(direct, "source");
    if (!f || !is(source, REF) || !plain_parameter(p, source) ||
        !keys_within(f, (const char *[]){"id", "name", link, NULL}) ||
        !keys_within(direct, (const char *[]){"type", "source", NULL}))
        return NULL;
    /* Only a source of the pin's own type: the operation's overload is
     * chosen by its operands' types. */
    symbol *read = lookup(p, source);
    nmf_guid_t want, have;
    if (!read || (*link == 's' && !type(read->object, "ParameterIn")) ||
        !(type(read->object, "ParameterLocal") || type(read->object, "ParameterOut") ||
          type(read->object, "ParameterIn")) ||
        !parameter_type(f, &want) || !parameter_type(read->object->as.object.fields, &have))
        return NULL;
    if (nmf_guid_equal(want, have))
        return source;
    const nmf_catalog_t *c = p->catalog;
    nmf_type_info_t x = {0}, y = {0};
    if (!c || !c->type_info || !c->compatible || !c->type_name || !c->type_info(c->user, want, &x) ||
        !x.object_class || !c->type_info(c->user, have, &y) || !y.object_class ||
        !c->compatible(c->user, want, have))
        return NULL;
    *cast = c->type_name(c->user, want);
    return *cast ? source : NULL;
}
static void write_operand(projection *p, const val *name, const char *cast)
{
    if (cast) {
        nmf_literal_write_name(p->out, word(cast));
        nmf_printf(p->out, "(%s)", name->as.text.data);
    } else
        nmf_printf(p->out, "%s", name->as.text.data);
}

/* Wire expressions own their operands and result. The operation object keeps
 * the registry key, format flags, any unused placeholder input and the pins
 * of operands the wire names by what they read. */
static bool project_wires(projection *p, const val *b, int depth)
{
    const val *ops = get(b, "operations");
    bool first = true;
    each(i, ops)
    {
        symbol *s = lookup(p, at(ops, i));
        if (!s || s->edited || !type(s->object, "ParameterOperation"))
            continue;
        const val *f = s->object->as.object.fields, *op = get(f, "operation");
        const val *left = get(op, "left"), *right = get(op, "right"), *result = get(op, "result");
        signature sig;
        if (!signature_of(p->catalog, get(op, "guid"), project_fields(p, left), project_fields(p, right),
                          project_fields(p, result), &sig))
            continue;
        if (first && p->readable && (length(get(b, "inputs")) || length(get(b, "outputs"))))
            nmf_printf(p->out, "\n");
        first = false;
        /* An operand that only reads a parameter of the graph names that
         * parameter; the operation keeps its own pin, which restoring checks. */
        const char *casts[2] = {NULL, NULL};
        const val *shown[2] = {shown_operand(p, left, &casts[0]),
                               sig.unary ? NULL : shown_operand(p, right, &casts[1])};
        const val *a = shown[0] ? shown[0] : left, *z = shown[1] ? shown[1] : right;
        nmf_printf(p->out, "%*swire %s: ", depth, "", result->as.text.data);
        nmf_literal_write_name(p->out, word(sig.type));
        nmf_printf(p->out, " = ");
        /* A wire's own int arithmetic is checked: the compiler must prove
         * it cannot overflow, which it cannot for operands that are
         * parameters. The saved operation wraps as CK's does, so int and
         * other types call it; bool keeps its operator. */
        if (sig.infix && !strcmp(sig.type, "bool"))
            nmf_printf(p->out, "%s %s %s", a->as.text.data, sig.infix, z->as.text.data);
        else {
            write_operation(p->out, p->operations, sig.op);
            nmf_printf(p->out, "(");
            write_operand(p, a, casts[0]);
            if (!sig.unary) {
                nmf_printf(p->out, ", ");
                write_operand(p, z, casts[1]);
            }
            nmf_printf(p->out, ")");
        }
        nmf_printf(p->out, ";\n");
        const char *drop[4] = {"result"};
        size_t dropped = 1;
        if (!shown[0])
            drop[dropped++] = "left";
        if (!sig.unary && !shown[1])
            drop[dropped++] = "right";
        val *trimmed = copy_except(p->arena, op, drop, 0);
        if (!trimmed)
            return false;
        *(val *)op = *trimmed;
        s->edited = true;
    }
    return true;
}

static bool constant_value(const val *v)
{
    return is(v, STRING) || is(v, UNSIGNED) || is(v, SIGNED) || is(v, REAL) || is(v, BOOL);
}
static bool number_value(const val *v)
{
    return is(v, UNSIGNED) || is(v, SIGNED) || is(v, REAL);
}
/* A vector, color, rectangle or matrix: numbers a source writes as its
 * type's constructor, `Color(1, 1, 1, 0.5)`. */
static bool composite_value(const val *v)
{
    if (!is(v, ARRAY) || length(v) < 2)
        return false;
    each(i, v) if (!number_value(at(v, i))) return false;
    return true;
}
static bool keys_within(const val *record, const char *const *keys)
{
    if (!is(record, RECORD))
        return false;
    for (size_t i = 0; i < record->as.record.count; i++) {
        size_t k = 0;
        while (keys[k] && !nmf_text_is(record->as.record.fields[i].key, keys[k]))
            k++;
        if (!keys[k])
            return false;
    }
    return true;
}
/* The messages a document's message manager names, in index order, and
 * the attributes its attribute manager names. */
#define MESSAGE_MANAGER "466a0fac-00000000"
#define ATTRIBUTE_MANAGER "3d242466-00000000"
static const val *manager_list(const val *document_fields, const char *manager, const char *list)
{
    const val *managers = get(document_fields, "managers");
    each(i, managers) if (guid_is(get(at(managers, i), "guid"), manager)) return get(at(managers, i), list);
    return NULL;
}
static const val *message_list(const val *document_fields)
{
    return manager_list(document_fields, MESSAGE_MANAGER, "messages");
}
/* The index of the one message with this name; SIZE_MAX for none or several. */
static size_t message_named(const val *messages, nmf_text_t name)
{
    size_t found = SIZE_MAX;
    each(i, messages) {
        const val *n = get(at(messages, i), "name");
        if (!is(n, STRING) || !nmf_text_equal(n->as.text, name))
            continue;
        if (found != SIZE_MAX)
            return SIZE_MAX;
        found = i;
    }
    return found;
}
static const char *key_name(const nmf_catalog_t *c, uint32_t code)
{
    return c && c->size >= offsetof(nmf_catalog_t, key_name) + sizeof(c->key_name) && c->key_name && c->key
               ? c->key_name(c->user, code) : NULL;
}
/* A key or a message a source writes by its name, key("Up") or
 * message("Pause Level"), when the name reads back to the same value. */
/* Whether a value is an entry of the manager that saves its type, which
 * is not the message or attribute manager. */
static bool manager_saved(const nmf_catalog_t *c, const val *param)
{
    nmf_guid_t type, manager;
    nmf_type_info_t info = {0};
    return c && c->type_info && nmf_ast_guid(get(param, "type"), &type) &&
           nmf_ast_guid(get(param, "manager"), &manager) && c->type_info(c->user, type, &info) &&
           nmf_guid_equal(info.saved_by, manager) && !guid_is(get(param, "manager"), MESSAGE_MANAGER) &&
           !guid_is(get(param, "manager"), ATTRIBUTE_MANAGER);
}
/* A saved Dependency Options state, as CK2's CKDependenciesSaver writes
 * one: none or full, by the identifier it holds. */
static const struct {
    const char *name;
    uint32_t tag;
} dependency_states[] = {{"none", 0x12248766u}, {"full", 0x12248767u}};
static bool dependency_type(nmf_text_t type)
{
    static const char *const names[] = {"Copy Dependencies", "Delete Dependencies", "Replace Dependencies",
                                        "Save Dependencies"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if (nmf_text_is(type, names[i]))
            return true;
    return false;
}
static bool named_value(projection *p, const val *param, const char *type_name, nmf_buffer_t *out)
{
    static const char *const message_keys[] = {"type", "manager", "index", NULL};
    static const char *const state_keys[] = {"type", "state", NULL};
    const val *state = get(param, "state");
    if (type_name && dependency_type((nmf_text_t){type_name, strlen(type_name)}) && is(state, RECORD) &&
        keys_within(param, state_keys)) {
        static const char *const fields[] = {"class", "type", NULL};
        const val *cls = get(state, "class"), *tag = get(state, "type");
        if (!keys_within(state, fields) || !is(cls, UNSIGNED) || cls->as.unsigned_integer || !is(tag, UNSIGNED))
            return false;
        for (size_t i = 0; i < sizeof(dependency_states) / sizeof(*dependency_states); i++)
            if (tag->as.unsigned_integer == dependency_states[i].tag) {
                nmf_printf(out, "dependencies(\"%s\")", dependency_states[i].name);
                return !out->failed;
            }
        return false;
    }
    const val *v = get(param, "value"), *index = get(param, "index");
    const char *name = NULL;
    const char *kind = NULL;
    if (type_name && !strcmp(type_name, "Keyboard Key") && is(v, UNSIGNED) && v->as.unsigned_integer &&
        v->as.unsigned_integer <= UINT32_MAX) {
        name = key_name(p->catalog, (uint32_t)v->as.unsigned_integer);
        if (!name || !*name || p->catalog->key(p->catalog->user, name) != v->as.unsigned_integer)
            return false;
        kind = "key";
    } else if (manager_saved(p->catalog, param) && keys_within(param, message_keys) && is(index, UNSIGNED) &&
               index->as.unsigned_integer <= INT32_MAX) {
        /* Any other manager's entry is written by its index. */
        nmf_printf(out, "%llu", (unsigned long long)index->as.unsigned_integer);
        return !out->failed;
    } else if ((guid_is(get(param, "manager"), MESSAGE_MANAGER) ||
                guid_is(get(param, "manager"), ATTRIBUTE_MANAGER)) &&
               keys_within(param, message_keys) && is(index, UNSIGNED)) {
        bool message = guid_is(get(param, "manager"), MESSAGE_MANAGER);
        const val *list = message ? p->messages : p->attributes;
        if (index->as.unsigned_integer >= length(list))
            return false;
        const val *n = get(at(list, index->as.unsigned_integer), "name");
        if (!is(n, STRING) || !n->as.text.size || message_named(list, n->as.text) != index->as.unsigned_integer)
            return false;
        nmf_printf(out, message ? "message(" : "attribute(");
        nmf_literal_write_string(out, n->as.text);
        nmf_printf(out, ")");
        return !out->failed;
    } else
        return false;
    nmf_printf(out, "%s(", kind);
    nmf_literal_write_string(out, word(name));
    nmf_printf(out, ")");
    return !out->failed;
}
/* A saved string's text before its first NUL, when only NULs follow it:
 * the buffer it was saved in, which the record keeps as text_size. Its
 * size for a string without NUL; SIZE_MAX for one with text after a NUL. */
static size_t c_string(const val *v)
{
    if (!is(v, STRING))
        return SIZE_MAX;
    const char *nul = memchr(v->as.text.data, 0, v->as.text.size);
    if (!nul)
        return v->as.text.size;
    for (const char *c = nul; c < v->as.text.data + v->as.text.size; c++)
        if (*c)
            return SIZE_MAX;
    return (size_t)(nul - v->as.text.data);
}
/* A member of an enum or flags type of the host, for reading names. */
typedef struct host_type {
    const nmf_catalog_t *catalog;
    nmf_guid_t type;
} host_type_t;
static bool host_member(void *user, size_t index, const char **name, int32_t *value)
{
    const host_type_t *t = user;
    nmf_type_member_t m;
    if (!t->catalog->member || !t->catalog->member(t->catalog->user, t->type, index, &m))
        return false;
    *name = m.name;
    *value = m.value;
    return true;
}
/* Whether a type's values have names, `flags` when several may be set. */
static bool named_members(const host_type_t *t, bool *flags)
{
    nmf_type_info_t info = {0};
    if (!t->catalog || !t->catalog->type_info || !t->catalog->type_info(t->catalog->user, t->type, &info))
        return false;
    *flags = info.flags & NMF_TYPE_FLAGS;
    return !(info.flags & NMF_TYPE_STRUCT) && (info.flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS));
}
/* A saved number as a value of `type` shows it: a time or an angle with its
 * unit, an enum's or flags' value by its members' names. False, with
 * nothing written, for any other. */
static bool write_typed_number(nmf_buffer_t *out, const nmf_catalog_t *c, nmf_guid_t type, const val *v)
{
    const double number = is(v, REAL)       ? v->as.real
                          : is(v, UNSIGNED) ? (double)v->as.unsigned_integer
                                            : (double)v->as.signed_integer;
    if (nmf_guid_equal(type, NMF_GUID_ANGLE)) {
        nmf_literal_write_degrees(out, nmf_angle_degrees((float)number));
        return true;
    }
    if (nmf_guid_equal(type, NMF_GUID_TIME)) {
        nmf_literal_write_float(out, (float)number);
        nmf_printf(out, "ms");
        return true;
    }
    host_type_t t = {c, type};
    bool flags;
    if (is(v, REAL) || number < INT32_MIN || number > INT32_MAX || !named_members(&t, &flags))
        return false;
    nmf_buffer_t name = {0};
    const bool named = nmf_member_text_write(&name, (int32_t)number, flags, host_member, &t);
    if (named)
        nmf_literal_write_string(out, (nmf_text_t){name.data, name.size});
    out->failed = out->failed || name.failed;
    free(name.data);
    return named;
}
static void write_value(projection *p, nmf_buffer_t *out, const char *type_name, const val *v)
{
    const nmf_catalog_t *c = p->catalog;
    nmf_ast_expr_t e = {.kind = NMF_EXPR_VALUE, .as.value = (val *)v};
    nmf_guid_t type = {0};
    const bool known = type_name && c && c->type && c->type(c->user, type_name, &type);
    if (!composite_value(v)) {
        if (!known || !number_value(v) || !write_typed_number(out, c, type, v))
            nmf_ast_write_expr(out, &e);
        return;
    }
    const bool angles = known && nmf_guid_equal(type, NMF_GUID_EULER_ANGLES);
    nmf_literal_write_name(out, word(type_name));
    nmf_printf(out, "(");
    each(i, v) {
        e.as.value = (val *)at(v, i);
        nmf_printf(out, i ? ", " : "");
        if (!angles || !write_typed_number(out, c, NMF_GUID_ANGLE, e.as.value))
            nmf_ast_write_expr(out, &e);
    }
    nmf_printf(out, ")");
}
/* The number an argument of a constructor writes, a negative one with a
 * sign, as a list of numbers would hold it. */
static const val *argument_number(nmf_arena_t *a, const nmf_ast_expr_t *e)
{
    if (e && e->kind == NMF_EXPR_VALUE && number_value(e->as.value))
        return e->as.value;
    double degrees;
    if (nmf_static_angle(e, &degrees)) {
        val *radians = make(a, NMF_VALUE_REAL, 0);
        if (radians)
            radians->as.real = nmf_angle_radians(degrees);
        return radians;
    }
    if (!e || e->kind != NMF_EXPR_UNARY || e->as.unary.op != '-' || !e->as.unary.operand ||
        e->as.unary.operand->kind != NMF_EXPR_VALUE || !number_value(e->as.unary.operand->as.value))
        return NULL;
    const val *n = e->as.unary.operand->as.value;
    val *out = make(a, is(n, REAL) ? NMF_VALUE_REAL : NMF_VALUE_SIGNED, 0);
    if (!out)
        return NULL;
    *out = *n;
    if (is(n, REAL))
        out->as.real = -n->as.real;
    else if (is(n, UNSIGNED) && n->as.unsigned_integer <= (uint64_t)INT64_MAX) {
        out->kind = NMF_VALUE_SIGNED;
        out->as.signed_integer = -(int64_t)n->as.unsigned_integer;
    } else
        return NULL;
    return out;
}
/* `Name(...)` or `"Name"(...)`: the name a call calls. */
static bool called_name(const nmf_ast_expr_t *e, nmf_text_t *name)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_CALL)
        return false;
    if (e->as.path.base)
        return false;
    *name = e->as.path.name.text;
    return true;
}
/* The list of numbers `Type(n, ...)` writes for a slot of type `type`. */
static const val *constructed(nmf_arena_t *a, const nmf_ast_expr_t *e, nmf_text_t type)
{
    nmf_text_t name;
    if (!called_name(e, &name) || !nmf_text_equal(name, type))
        return NULL;
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    val *list = args.count >= 2 ? make(a, NMF_VALUE_ARRAY, args.count) : NULL;
    for (size_t i = 0; list && i < args.count; i++) {
        const val *n = args.items[i].key ? NULL : argument_number(a, args.items[i].value);
        if (!n)
            return NULL;
        list->as.array.items[list->as.array.count++] = (val *)n;
    }
    return list;
}

/* A copy of a record with `key`'s value replaced in place, or added after
 * `after` (at the end when NULL or absent); NULL `value` drops the key. */
static val *replaced(nmf_arena_t *a, const val *record, const char *key, const val *value, const char *after)
{
    size_t n = record->as.record.count;
    val *v = make(a, NMF_VALUE_RECORD, n + 1);
    if (!v)
        return NULL;
    bool done = false;
    for (size_t i = 0; i < n; ++i) {
        const nmf_ast_field_t *f = record->as.record.fields + i;
        if (nmf_text_is(f->key, key)) {
            if (value && !done)
                put(v, key, value);
            done = true;
            continue;
        }
        v->as.record.fields[v->as.record.count++] = *f;
        if (!done && value && after && nmf_text_is(f->key, after)) {
            put(v, key, value);
            done = true;
        }
    }
    if (!done && value)
        put(v, key, value);
    return v;
}

/* Count the references to each object, leaving out a behavior's list of
 * its locals, which says only who owns them. */
static void count_readers(projection *p, const val *v)
{
    if (is(v, REF)) {
        symbol *s = lookup(p, v);
        if (s)
            s->readers++;
    } else if (is(v, ARRAY)) {
        each(i, v) count_readers(p, at(v, i));
    } else if (is(v, RECORD)) {
        for (size_t i = 0; i < v->as.record.count; ++i)
            if (!nmf_text_is(v->as.record.fields[i].key, "locals"))
                count_readers(p, v->as.record.fields[i].value);
    }
}

/* A native node's pin whose source is a constant local that nothing else
 * reads or writes shows the constant in the node's body:
 * `pin NAME: TYPE = VALUE;`. The local keeps its declaration; its value is
 * taken out once every script is written and put back when restoring. */
static bool is_parameter(const symbol *s)
{
    return s && (type(s->object, "ParameterLocal") || type(s->object, "ParameterOut") ||
                 type(s->object, "ParameterIn"));
}
/* Whether a pin was saved disabled (and should say so on its line). */
static bool is_disabled_pin(const symbol *s)
{
    if (!s || !type(s->object, "ParameterIn"))
        return false;
    const val *off = get(s->object->as.object.fields, "disabled");
    return is(off, BOOL) && off->as.boolean;
}
/* A with line's attributes, action and lane: `pin NAME`, `@[raw_name: "SAVED"] pin BLOCK`
 * for one saved under another name than its block's, `add pin NAME` for a dynamic
 * slot, or `pin[N]` for one whose block has others of its name. */
static void slot_word(projection *p, const char *lane_word, symbol *s, nmf_text_t name, bool with_disabled)
{
    if (s)
        s->lined = true;
    bool show_disabled = with_disabled && is_disabled_pin(s);
    bool show_raw = s && !s->by_place && s->block_name;
    if (show_disabled || show_raw) {
        nmf_printf(p->out, "@[");
        if (show_disabled) {
            nmf_printf(p->out, "disabled: true");
            s->disabled_shown = true;
        }
        if (show_disabled && show_raw)
            nmf_printf(p->out, ", ");
        if (show_raw) {
            nmf_printf(p->out, "raw_name: ");
            nmf_literal_write_string(p->out, name);
            s->name_shown = true;
        }
        nmf_printf(p->out, "] ");
    }
    if (s && s->by_place) {
        nmf_printf(p->out, "%s[%zu]", lane_word, s->place);
        s->name_shown = true;
        return;
    }
    if (s && (s->extra || s->added))
        nmf_printf(p->out, "add ");
    nmf_printf(p->out, "%s ", lane_word);
    nmf_literal_write_name(p->out, s && s->block_name ? word(s->block_name) : name);
}
static void slot_head(projection *p, const char *lane_word, symbol *s, nmf_text_t name, const char *type_name,
                      int depth)
{
    nmf_printf(p->out, "%*s", depth, "");
    slot_word(p, lane_word, s, name, strcmp(lane_word, "pout") != 0);
    nmf_printf(p->out, ": ");
    nmf_literal_write_name(p->out, word(type_name));
    if (!strcmp(lane_word, "pout") && s->value_text.size)
        nmf_append(p->out, s->value_text.data, s->value_text.size);
    nmf_printf(p->out, strcmp(lane_word, "pout") ? " = " : " -> ");
}
/* A data link reads as the name of the parameter at its other end, which
 * must be a plain identifier. */
static bool plain_parameter(projection *p, const val *v)
{
    symbol *s = is(v, REF) ? lookup(p, v) : NULL;
    return is_parameter(s) && nmf_literal_plain_name(v->as.text);
}
static bool clashes(projection *p, const val *b, nmf_text_t name)
{
    for (int k = 0; k < 2; k++) {
        const val *ports = get(b, lane(k));
        each(j, ports) {
            symbol *io = lookup(p, at(ports, j));
            if (io && io->label.data && nmf_text_equal(io->label, name))
                return true;
        }
    }
    return false;
}
/* A pin whose source is another parameter shows it: `pin NAME: TYPE =
 * SOURCE;`, or `= none` for no source. A pin that shares another pin's
 * value shows that pin the same way. Its declaration leaves out the
 * source, which restoring puts back. */
static const char *declared_type_guid(projection *p, nmf_guid_t t);
static const char *declared_type(projection *p, const val *fields);
static bool pin_named(projection *p, const val *pins, symbol *pin, nmf_text_t name, size_t i);
static bool link_pin(projection *p, const val *b, symbol *pin, size_t i, int depth)
{
    /* A node's target reads like a pin; it is its only one. */
    bool target = i == SIZE_MAX;
    const val *pins = get(b, "pins"), *pf = pin->object->as.object.fields, *name = get(pf, "name");
    const val *shared = get(pf, "direct") ? NULL : get(pf, "shared");
    const val *direct = shared ? shared : get(pf, "direct"), *source = get(direct, "source");
    symbol *read = shared && is(source, REF) ? lookup(p, source) : NULL;
    if (shared && (!read || !type(read->object, "ParameterIn")))
        return true;
    nmf_guid_t pt;
    bool typeless = is(source, NONE) && !target && parameter_type(pf, &pt) && nmf_guid_equal(pt, NMF_GUID_NONE);
    const char *type_name = typeless ? "none" : declared_type(p, pf);
    if (!direct || !type_name || !is(name, STRING) || (!is(source, NONE) && !plain_parameter(p, source)) ||
        (!target && !pin_named(p, pins, pin, name->as.text, i)) || clashes(p, b, name->as.text))
        return true;
    /* A typeless pin with nothing linked, such as a unary Op's second
     * operand, says only that; its record keeps the empty source. */
    if (is(source, NONE) && !strcmp(type_name, "none") && !target) {
        nmf_printf(p->out, "%*s", depth, "");
        slot_word(p, "pin", pin, name->as.text, true);
        nmf_printf(p->out, ": none;\n");
        return !p->out->failed;
    }
    /* An object pin nothing feeds has no value on its line; `= none` would
     * be the value none, and other types have no none to give. Its record
     * keeps the empty source, as a typeless pin's does. */
    nmf_guid_t t;
    nmf_type_info_t info = {0};
    bool unfed = is(source, NONE) && !target && parameter_type(pf, &t) && p->catalog->type_info &&
                 p->catalog->type_info(p->catalog->user, t, &info) && info.object_class;
    if (unfed) {
        nmf_printf(p->out, "%*s", depth, "");
        slot_word(p, "pin", pin, name->as.text, true);
        nmf_printf(p->out, ": ");
        nmf_literal_write_name(p->out, word(type_name));
        nmf_printf(p->out, ";\n");
        return !p->out->failed;
    }
    slot_head(p, target ? "target" : "pin", pin, name->as.text, type_name, depth);
    if (is(source, NONE))
        nmf_printf(p->out, "none");
    else
        nmf_append(p->out, source->as.text.data, source->as.text.size);
    nmf_printf(p->out, ";\n");
    pin->linked = true;
    return !p->out->failed;
}
/* An output that writes other parameters shows them: `pout NAME: TYPE ->
 * DESTINATION;`, or a list of them. */
static bool route_outputs(projection *p, const val *b, int depth)
{
    const val *pouts = get(b, "pouts");
    each(i, pouts)
    {
        symbol *out = lookup(p, at(pouts, i));
        if (!out || !type(out->object, "ParameterOut"))
            continue;
        const val *of = out->object->as.object.fields, *name = get(of, "name"), *dest = get(of, "destinations");
        const char *type_name = declared_type(p, of);
        bool usable = type_name && is(name, STRING) &&
                      (out->by_place || out->block_name ||
                       match_pin(pouts, project_fields, p, name->as.text, i, NULL) == PIN_UNIQUE) &&
                      !clashes(p, b, name->as.text);
        /* Pins read it by its symbol, which the node then gives it. */
        bool named = usable && out->named_read && !out->stated &&
                     nmf_literal_plain_name(out->object->name.text);
        /* A scalar Identity that writes one local may read as an assignment
         * in its graph's handlers instead; leave its output to them, when
         * one does. */
        const val *t = get(get(of, "parameter"), "type"), *pins = get(b, "pins");
        symbol *given = length(pins) == 1 ? lookup(p, at(pins, 0)) : NULL;
        bool routes = !(guid_is(get(b, "prototype"), "15151652-aeefffd5") && length(pouts) == 1 &&
                        length(dest) == 1 && scalar_type(t) && given && given->via);
        bool plain = routes && length(dest) > 0;
        each(j, dest) plain = plain && plain_parameter(p, at(dest, j));
        /* One the node adds, or one saved holding a value, has its line
         * here too: added slots come in the order of their lines. */
        bool held = !out->stated && (out->extra || out->value_text.size);
        if (!usable || (!plain && !named && !held))
            continue;
        if (plain) {
            slot_head(p, "pout", out, name->as.text, type_name, depth);
            if (length(dest) > 1)
                nmf_printf(p->out, "[");
            each(j, dest) {
                nmf_printf(p->out, "%s", j ? ", " : "");
                nmf_append(p->out, at(dest, j)->as.text.data, at(dest, j)->as.text.size);
            }
            nmf_printf(p->out, "%s", length(dest) > 1 ? "]" : "");
            out->routed = true;
        } else {
            nmf_printf(p->out, "%*s", depth, "");
            slot_word(p, "pout", out, name->as.text, false);
            nmf_printf(p->out, ": ");
            nmf_literal_write_name(p->out, word(type_name));
            nmf_append(p->out, out->value_text.data, out->value_text.size);
        }
        if (named) {
            nmf_printf(p->out, " as ");
            nmf_append(p->out, out->object->name.text.data, out->object->name.text.size);
            out->aliased = true;
        }
        nmf_printf(p->out, ";\n");
        out->name_shown = true;
    }
    return !p->out->failed;
}
/* How a parameter's record keeps a value of numbers, as the record codec
 * reads it: how many there are and of what kind; 0 for a value that is not
 * numbers. Like the codec, it goes by the type's first word. */
typedef enum { KEPT_INT, KEPT_BOOL, KEPT_WORD, KEPT_FLOAT } kept_kind;
static size_t kept_numbers(nmf_guid_t type, kept_kind *kind)
{
    *kind = KEPT_FLOAT;
    switch (type.d1) {
    case 0x5a5716fd:
        *kind = KEPT_INT;
        return 1;
    case 0x1ad52a8e:
        *kind = KEPT_BOOL;
        return 1;
    case 0x11262cf5:
    case 0x47884c3f:
    case 0x54b4422b:
    case 0xf3c84b4e:
        return 1;
    case 0x13b01b3c:
    case 0x48824eae:
        return 3;
    case 0x4efcb34a:
        return 2;
    case 0x57d42fee:
    case 0x7ab20d20:
    case 0x06c439ee:
        return 4;
    case 0x668649c8:
        return 6;
    case 0x643f046e:
        return 16;
    case 0x34517df5:
    case 0x6bd010e2:
    case 0x4d082c90:
        return 0;
    default:
        *kind = KEPT_WORD;
        return 1;
    }
}
/* The bytes a record's value of numbers saves; 0 for one that is not. */
static size_t record_bytes(nmf_guid_t type, const val *x, uint8_t *out)
{
    kept_kind k;
    size_t n = kept_numbers(type, &k);
    if (!n || (n > 1 && length(x) != n))
        return 0;
    for (size_t i = 0; i < n; i++) {
        const val *e = n > 1 ? at(x, i) : x;
        uint32_t w;
        double d = k == KEPT_INT || k == KEPT_FLOAT ? nmf_doc_number(e) : 0;
        if (k == KEPT_BOOL && is(e, BOOL))
            w = e->as.boolean;
        else if (k == KEPT_BOOL || k == KEPT_WORD) {
            if (!is(e, UNSIGNED) || e->as.unsigned_integer > UINT32_MAX)
                return 0;
            w = (uint32_t)e->as.unsigned_integer;
        } else if (k == KEPT_INT) {
            if (!isfinite(d) || d < INT32_MIN || d > INT32_MAX || d != trunc(d))
                return 0;
            int32_t n32 = (int32_t)d;
            memcpy(&w, &n32, 4);
        } else {
            float f = (float)d;
            if (!isfinite(d) || !isfinite(f))
                return 0;
            memcpy(&w, &f, 4);
        }
        memcpy(out + 4 * i, &w, 4);
    }
    return 4 * n;
}
/* A record's value for bytes record_bytes would give back. */
static val *record_value(nmf_arena_t *a, nmf_guid_t type, const uint8_t *bytes, size_t size)
{
    kept_kind k;
    size_t n = kept_numbers(type, &k);
    val *list = n > 1 ? make(a, NMF_VALUE_ARRAY, n) : NULL, *one = NULL;
    if (!n || size != 4 * n || (n > 1 && !list))
        return NULL;
    for (size_t i = 0; i < n; i++) {
        uint32_t w;
        int32_t signed_word;
        float f;
        memcpy(&w, bytes + 4 * i, 4);
        memcpy(&signed_word, &w, 4);
        memcpy(&f, &w, 4);
        val *e = make(a, k == KEPT_FLOAT ? NMF_VALUE_REAL
                         : k == KEPT_BOOL && w <= 1 ? NMF_VALUE_BOOL
                         : k == KEPT_INT && signed_word < 0 ? NMF_VALUE_SIGNED
                                                           : NMF_VALUE_UNSIGNED,
                      0);
        if (!e || (k == KEPT_FLOAT && !isfinite(f)))
            return NULL;
        if (e->kind == NMF_VALUE_REAL) {
            e->as.real = f;
            e->single = true;
        } else if (e->kind == NMF_VALUE_BOOL)
            e->as.boolean = w;
        else if (e->kind == NMF_VALUE_SIGNED)
            e->as.signed_integer = signed_word;
        else
            e->as.unsigned_integer = k == KEPT_INT ? (uint32_t)signed_word : w;
        if (list)
            list->as.array.items[list->as.array.count++] = e;
        else
            one = e;
    }
    return list ? list : one;
}
/* The bytes a slot's default gives a new value of it, when that value is
 * numbers its record keeps as such; 0 otherwise. */
static size_t default_bytes(const nmf_catalog_t *c, nmf_guid_t type, const char *text, uint8_t *out)
{
    kept_kind k;
    size_t n = kept_numbers(type, &k);
    nmf_type_info_t t = {0};
    const char *why;
    if (!n || !c || !c->type_info || !c->type_info(c->user, type, &t) || t.size != 4 * n ||
        !nmf_original_numbers(type, t.flags) || !nmf_original_default_numbers(c, type, &t, text, out, &why))
        return 0;
    for (size_t i = 0; k == KEPT_FLOAT && i < n; i++) {
        float f;
        memcpy(&f, out + 4 * i, 4);
        if (!isfinite(f))
            return 0;
    }
    return 4 * n;
}
static bool matches_slot(const root *r, const nmf_slot_info_t *slot)
{
    const val *name = get(r->as.object.fields, "name");
    nmf_guid_t t;
    return slot->name && is(name, STRING) && nmf_text_is(name->as.text, slot->name) &&
           nmf_ast_guid(get(get(r->as.object.fields, value_field(r)), "type"), &t) && nmf_guid_equal(t, slot->type);
}
/* The place among its block's slots of a native node's saved pin or output
 * `i`. A node saved with fewer than its block has lacks some: a saved slot
 * that is not the block's at its place but is a later one's, by name and
 * type, skips the ones between, as does the end of the list. SIZE_MAX for
 * one the node adds. `left` (optional) is set for a block slot it lacks. */
static size_t block_place(projection *p, const val *list, nmf_entry_t entry, nmf_slot_kind_t kind, size_t i,
                          size_t block_slot, bool *left)
{
    const nmf_catalog_t *c = p->catalog;
    size_t n = length(list), m = 0, j = 0, found = SIZE_MAX;
    nmf_slot_info_t slot = {0};
    while (!c->slot(c->user, entry, kind, m, &slot) && slot.name)
        m++;
    if (left)
        *left = false;
    if (n >= m)
        return left ? SIZE_MAX : i < m ? i : SIZE_MAX;
    for (size_t k = 0; k < n; k++) {
        symbol *s = lookup(p, at(list, k));
        size_t skip = 0;
        if (s && !c->slot(c->user, entry, kind, j, &slot) && !matches_slot(s->object, &slot))
            for (size_t d = 1; j + d < m && n - k <= m - j - d && !skip; d++)
                if (!c->slot(c->user, entry, kind, j + d, &slot) && matches_slot(s->object, &slot))
                    skip = d;
        if (left && block_slot >= j && block_slot < j + skip)
            *left = true;
        j += skip;
        if (k == i)
            found = j;
        j++;
    }
    if (left && block_slot >= j && block_slot < m)
        *left = true;
    return found;
}
/* A native node's slots that are its prototype's, and the locals holding
 * the constants its pins show: their names and types follow from it. */
/* The slots of a native node saved under other names than its block gives
 * them at their places, as the editor lets a user rename them. */
/* Whether a slot of `list` other than its `skip`th is saved as `name`. */
static bool name_taken(projection *p, const val *list, size_t skip, nmf_text_t name)
{
    each(j, list) {
        symbol *o = j == skip ? NULL : lookup(p, at(list, j));
        const val *n = o ? get(o->object->as.object.fields, "name") : NULL;
        if ((is(n, STRING) && nmf_text_equal(n->as.text, name)) ||
            (o && o->block_name && nmf_text_is(name, o->block_name)))
            return true;
    }
    return false;
}
static void label_slots(projection *p, const val *b, nmf_entry_t entry)
{
    static const char *const lists[] = {"inputs", "outputs", "pins", "pouts"};
    const nmf_catalog_t *c = p->catalog;
    for (int kind = NMF_SLOT_PULSE_IN; c->slot && kind <= NMF_SLOT_OUT; kind++) {
        const val *list = get(b, lists[kind]);
        each(i, list) {
            symbol *s = lookup(p, at(list, i));
            const val *name = s ? get(s->object->as.object.fields, "name") : NULL;
            nmf_slot_info_t slot = {0};
            if (!is(name, STRING))
                continue;
            size_t place = kind >= NMF_SLOT_IN ? block_place(p, list, entry, (nmf_slot_kind_t)kind, i, 0, NULL) : i;
            if (place == SIZE_MAX || c->slot(c->user, entry, (nmf_slot_kind_t)kind, place, &slot) || !slot.name) {
                s->added = kind <= NMF_SLOT_IN;
                s->extra = kind >= NMF_SLOT_IN;
                continue;
            }
            nmf_guid_t saved;
            if (kind == NMF_SLOT_IN && parameter_type(s->object->as.object.fields, &saved))
                s->retyped = !nmf_guid_equal(saved, slot.type);
            if (kind == NMF_SLOT_OUT &&
                nmf_ast_guid(get(get(s->object->as.object.fields, "parameter"), "type"), &saved))
                s->retyped = !nmf_guid_equal(saved, slot.type);
            nmf_slot_info_t other = {0};
            for (size_t j = 0; kind >= NMF_SLOT_IN && !s->by_place &&
                               !c->slot(c->user, entry, (nmf_slot_kind_t)kind, j, &other) && other.name;
                 j++)
                if (j != place && !strcmp(other.name, slot.name) && nmf_text_is(name->as.text, slot.name)) {
                    s->by_place = true;
                    s->place = place;
                }
            if (nmf_text_is(name->as.text, slot.name) || memchr(name->as.text.data, 0, name->as.text.size))
                continue;
            s->block_name = slot.name;
        }
        /* A pin or output the node adds under a name another of its slots
         * has goes by a name of its own, with its saved name in raw_name:
         * `@[raw_name: "Pin2"] add pin Pin2_2: T = x;`. */
        each(i, list) {
            symbol *s = kind >= NMF_SLOT_IN ? lookup(p, at(list, i)) : NULL;
            const val *name = s && s->extra ? get(s->object->as.object.fields, "name") : NULL;
            if (!is(name, STRING) || !name_taken(p, list, i, name->as.text))
                continue;
            nmf_buffer_t own = {0};
            for (unsigned k = 2; !own.failed; k++) {
                own.size = 0;
                nmf_printf(&own, "%.*s_%u", (int)name->as.text.size, name->as.text.data, k);
                if (!name_taken(p, list, SIZE_MAX, (nmf_text_t){own.data, own.size}))
                    break;
            }
            nmf_text_t kept = own.failed ? (nmf_text_t){0} : nmf_arena_text(p->arena, own.data, own.size);
            free(own.data);
            s->block_name = kept.data;
        }
    }
}
/* The line of each labelled slot no other line has named, of each pulse
 * the node adds, and of each pin or output a via statement gives or names
 * whose type its block does not give: `pin NAME: TYPE;`. */
static void label_lines(projection *p, const val *b, nmf_entry_t entry, int depth)
{
    static const char *const lists[] = {"inputs", "outputs", "pins", "pouts"};
    static const char *const words[] = {"in", "out", "pin", "pout"};
    /* `without target;` for a node of a block that takes one, which then
     * works on its script's owner (a file may save its target as none),
     * and `without pin NAME;` for each slot of its block the node lacks. */
    const nmf_catalog_t *c = p->catalog;
    nmf_prototype_info_t info;
    if (!is(get(b, "target"), REF) && describe_prototype(c, get(b, "prototype"), &info) &&
        (info.flags & NMF_BEHAVIOR_TARGETABLE))
        nmf_printf(p->out, "%*swithout target;\n", depth, "");
    /* Pulses: a node goes by its block's by place, so one that saved fewer
     * lacks the block's last ones. */
    for (int k = 0; c->slot && k < 2; k++) {
        nmf_slot_info_t slot = {0};
        for (size_t j = length(get(b, lists[k])); !c->slot(c->user, entry, (nmf_slot_kind_t)k, j, &slot) && slot.name;
             j++) {
            nmf_printf(p->out, "%*swithout %s ", depth, "", words[k]);
            nmf_literal_write_name(p->out, word(slot.name));
            nmf_printf(p->out, ";\n");
        }
    }
    /* Locals and settings: one of its block's no saved one is named after,
     * or, with unnamed ones, the last a node saved with fewer lacks. */
    {
        const val *locals = get(b, "locals");
        nmf_slot_info_t slot = {0};
        size_t proto_unnamed = 0, saved_unnamed = 0;
        for (size_t j = 0; c->slot && !c->slot(c->user, entry, NMF_SLOT_LOCAL, j, &slot) && slot.name; j++)
            proto_unnamed += !slot.name[0];
        each(i, locals) {
            symbol *l = lookup(p, at(locals, i));
            const val *n = l ? get(l->object->as.object.fields, "name") : NULL;
            saved_unnamed += !is(n, STRING) || !n->as.text.size;
        }
        bool named = saved_unnamed <= proto_unnamed;
        for (size_t j = 0; c->slot && !c->slot(c->user, entry, NMF_SLOT_LOCAL, j, &slot) && slot.name; j++) {
            if (!slot.name[0])
                continue;
            bool saved = !named && j < length(locals);
            each(i, locals) {
                symbol *l = named && !saved ? lookup(p, at(locals, i)) : NULL;
                const val *n = l ? get(l->object->as.object.fields, "name") : NULL;
                saved = saved || (is(n, STRING) && nmf_text_is(n->as.text, slot.name));
            }
            if (saved)
                continue;
            nmf_printf(p->out, "%*swithout %s ", depth, "", slot.setting ? "setting" : "local");
            nmf_literal_write_name(p->out, word(slot.name));
            nmf_printf(p->out, ";\n");
        }
    }
    for (int k = 2; c->slot && k < 4; k++) {
        nmf_slot_info_t slot = {0};
        for (size_t j = 0; !c->slot(c->user, entry, (nmf_slot_kind_t)k, j, &slot) && slot.name; j++) {
            bool left;
            block_place(p, get(b, lists[k]), entry, (nmf_slot_kind_t)k, SIZE_MAX, j, &left);
            if (!left)
                continue;
            nmf_printf(p->out, "%*swithout %s ", depth, "", words[k]);
            nmf_literal_write_name(p->out, word(slot.name));
            nmf_printf(p->out, ";\n");
        }
    }
    for (int k = 0; k < 4; k++) {
        const val *list = get(b, lists[k]);
        each(i, list) {
            symbol *s = lookup(p, at(list, i));
            /* A pin a via statement gives, or an output it names, of a type
             * other than its block's, or one the node adds. */
            bool valued = s && k == 3 && s->value_text.size;
            /* A pin or output the node adds that no other line shows. */
            bool lone = s && k >= 2 && s->extra && !s->lined && !s->via && !s->stated && !s->aliased &&
                        !s->named_read;
            /* A via statement's literal takes its pin's type, which this
             * line gives when the block's is another. */
            bool typed = s && ((k == 3 && s->stated && s->retyped) || valued || lone ||
                               (k == 2 && s->via && (s->retyped || s->added)));
            if (!s || (!s->block_name && !typed && !(k < 2 && s->added)) || s->name_shown)
                continue;
            const val *of = s->object->as.object.fields;
            const char *type_name = typed ? declared_type(p, of) : NULL;
            nmf_printf(p->out, "%*s", depth, "");
            slot_word(p, words[k], s, get(of, "name")->as.text, false);
            if (type_name) {
                nmf_printf(p->out, ": ");
                nmf_literal_write_name(p->out, word(type_name));
            }
            if (valued)
                nmf_append(p->out, s->value_text.data, s->value_text.size);
            nmf_printf(p->out, ";\n");
        }
    }
}
static const char *declared_type(projection *p, const val *fields);
static bool local_value(projection *p, const val *param, const char *type_name, nmf_buffer_t *out);
/* A native node's outputs saved holding other than their block's default,
 * or for one its block does not have, their type's, give it on their line,
 * `pout NAME: TYPE = VALUE ...;`, and their records leave it out. */
static void output_values(projection *p, const val *b, nmf_entry_t entry)
{
    const nmf_catalog_t *c = p->catalog;
    const val *pouts = get(b, "pouts");
    each(i, pouts) {
        symbol *s = lookup(p, at(pouts, i));
        nmf_slot_info_t slot = {0};
        size_t place = c->slot ? block_place(p, pouts, entry, NMF_SLOT_OUT, i, 0, NULL) : SIZE_MAX;
        if (!s || !type(s->object, "ParameterOut"))
            continue;
        const val *f = s->object->as.object.fields, *v = get(f, "parameter"), *x = get(v, "value");
        bool own = place != SIZE_MAX && !c->slot(c->user, entry, NMF_SLOT_OUT, place, &slot) &&
                   matches_slot(s->object, &slot);
        if (own && slot.literal)
            continue;
        nmf_guid_t t;
        if (!own && (!c->slot || !parameter_type(f, &t)))
            continue;
        uint8_t want[64], have[64];
        size_t size = x ? default_bytes(c, own ? slot.type : t, own ? slot.value : NULL, want) : 0;
        const char *type_name = declared_type(p, f);
        /* A string the record keeps in a larger buffer keeps it there. */
        /* Or an object, a message or a state, whichever it holds. */
        bool other = !x && ((get(v, "reference") && !is(get(v, "reference"), NONE)) || get(v, "index") ||
                            get(v, "state"));
        if ((!x && !other) || !type_name ||
            !keys_within(v, (const char *[]){"type", "value", "reference", "manager", "index", "state", "padding",
                                             NULL}) ||
            (is(x, STRING) && !own && !x->as.text.size) ||
            (size && record_bytes(own ? slot.type : t, x, have) == size && !memcmp(want, have, size)))
            continue;
        /* A string saved in a larger buffer of NULs shows its text; the
         * record keeps the buffer's size. One with other bytes after its
         * end shows them all. */
        if (is(x, STRING) && c_string(x) != SIZE_MAX && c_string(x) < x->as.text.size) {
            val *cut = make(p->arena, NMF_VALUE_STRING, 0);
            if (!cut || !(v = replaced(p->arena, v, "value", cut, NULL)))
                continue;
            cut->as.text = (nmf_text_t){x->as.text.data, c_string(x)};
        }
        nmf_buffer_t text = {0};
        /* A value on one line; a state of many keeps its record. */
        if (local_value(p, v, type_name, &text) && !text.failed && !memchr(text.data, '\n', text.size)) {
            s->value_text = nmf_arena_text(p->arena, text.data, text.size);
            s->line_value = s->value_text.data != NULL;
        }
        free(text.data);
    }
}
/* The place among its block's locals and settings of a node's `i`th saved
 * one: the slot of its name, for a named one, else `i`. */
static size_t local_place(projection *p, const val *locals, nmf_entry_t entry, size_t i)
{
    const nmf_catalog_t *c = p->catalog;
    symbol *s = lookup(p, at(locals, i));
    const val *n = s ? get(s->object->as.object.fields, "name") : NULL;
    nmf_slot_info_t slot = {0};
    if (is(n, STRING) && n->as.text.size) {
        for (size_t j = 0; c->slot && !c->slot(c->user, entry, NMF_SLOT_LOCAL, j, &slot) && slot.name; j++)
            if (nmf_text_is(n->as.text, slot.name))
                return j;
        return i;
    }
    size_t saved_unnamed = 0, earlier_unnamed = 0, proto_unnamed = 0;
    each(k, locals) {
        symbol *o = lookup(p, at(locals, k));
        const val *on = o ? get(o->object->as.object.fields, "name") : NULL;
        if (!is(on, STRING) || !on->as.text.size) {
            if (k < i)
                earlier_unnamed++;
            saved_unnamed++;
        }
    }
    for (size_t j = 0; c->slot && !c->slot(c->user, entry, NMF_SLOT_LOCAL, j, &slot) && slot.name; j++)
        proto_unnamed += !slot.name[0];
    if (saved_unnamed <= proto_unnamed) {
        size_t seen = 0;
        for (size_t j = 0; c->slot && !c->slot(c->user, entry, NMF_SLOT_LOCAL, j, &slot) && slot.name; j++)
            if (!slot.name[0] && seen++ == earlier_unnamed)
                return j;
    }
    return i;
}
static void mark_derived(projection *p, const val *b, nmf_entry_t entry)
{
    static const char *const types[] = {"ParameterIn", "ParameterOut", "ParameterLocal"};
    const nmf_catalog_t *c = p->catalog;
    for (int kind = NMF_SLOT_IN; c->slot && kind < NMF_SLOT_KINDS; kind++) {
        const val *list = get(b, slot_list((nmf_slot_kind_t)kind));
        each(i, list) {
            symbol *s = lookup(p, at(list, i));
            nmf_slot_info_t slot = {0};
            size_t place = kind == NMF_SLOT_LOCAL ? local_place(p, list, entry, i)
                                                  : block_place(p, list, entry, (nmf_slot_kind_t)kind, i, 0, NULL);
            if (!s || !type(s->object, types[kind - NMF_SLOT_IN]) || place == SIZE_MAX ||
                c->slot(c->user, entry, (nmf_slot_kind_t)kind, place, &slot) || !matches_slot(s->object, &slot))
                continue;
            s->derived = true;
            if (kind != NMF_SLOT_IN && !slot.literal) {
                s->defaulted = true;
                s->slot_type = slot.type;
                s->slot_default = slot.value;
            }
            const val *source = kind == NMF_SLOT_IN ? get(get(s->object->as.object.fields, "direct"), "source") : NULL;
            symbol *local = is(source, REF) ? lookup(p, source) : NULL;
            if (local && local->folded && type(local->object, "ParameterLocal") && matches_slot(local->object, &slot))
                local->derived = true;
        }
    }
}
/* Whether a with line can name a pin, as restoring finds it: by the slot
 * of its block, or by its saved name, which one of the block's slots or
 * one of the slots the node adds has. A file may save two under one name. */
static bool pin_named(projection *p, const val *pins, symbol *pin, nmf_text_t name, size_t i)
{
    /* A line names a pin by a name it was saved under. */
    if (!name.size)
        return false;
    if (pin->block_name || pin->by_place || match_pin(pins, project_fields, p, name, i, NULL) == PIN_UNIQUE)
        return true;
    size_t same = 0;
    each(j, pins) {
        symbol *o = lookup(p, at(pins, j));
        const val *n = o ? get(o->object->as.object.fields, "name") : NULL;
        same += o && is(n, STRING) && nmf_text_equal(n->as.text, name) && (o->added || !o->block_name);
    }
    return pin->added && same == 1;
}
static bool fold_pin(projection *p, const val *b, symbol *pin, size_t i, int depth)
{
    const val *pins = get(b, "pins");
    {
        const val *pf = pin->object->as.object.fields, *name = get(pf, "name");
        const val *source = get(get(pf, "direct"), "source");
        symbol *local = is(source, REF) ? lookup(p, source) : NULL;
        if (!local || !type(local->object, "ParameterLocal") || local->written || local->folded ||
            local->readers != 1 || !is(name, STRING) ||
            (i != SIZE_MAX && !pin_named(p, pins, pin, name->as.text, i)))
            return link_pin(p, b, pin, i, depth);
        const val *lf = local->object->as.object.fields, *param = get(lf, "parameter");
        const val *v = get(param, "value"), *target = get(param, "reference");
        /* An object reads as its name, which must be a plain identifier. */
        symbol *held = is(target, REF) ? lookup(p, target) : NULL;
        bool script = held && held->script && held->label.data;
        bool object = !v && (is(target, NONE) || script || named_in_document(p, target));
        nmf_guid_t t, pt;
        bool message = get(param, "manager") != NULL;
        const char *type_name = (constant_value(v) || composite_value(v) || object || message) &&
                                        parameter_type(lf, &t) && parameter_type(pf, &pt) && nmf_guid_equal(pt, t)
                                    ? declared_type_guid(p, t)
                                    : NULL;
        nmf_buffer_t named = {0};
        bool by_name = type_name && named_value(p, param, type_name, &named);
        size_t text = is(v, STRING) ? c_string(v) : 0;
        if (!type_name || clashes(p, b, name->as.text) || (message && !by_name) || text == SIZE_MAX) {
            free(named.data);
            return link_pin(p, b, pin, i, depth);
        }
        nmf_printf(p->out, "%*s", depth, "");
        slot_word(p, i == SIZE_MAX ? "target" : "pin", pin, name->as.text, true);
        nmf_printf(p->out, ": ");
        nmf_literal_write_name(p->out, word(type_name));
        nmf_printf(p->out, " = ");
        if (by_name)
            nmf_append(p->out, named.data, named.size);
        else if (!strcmp(type_name, "bool") && is(v, UNSIGNED) && v->as.unsigned_integer > 1 &&
                 v->as.unsigned_integer <= UINT32_MAX) {
            uint32_t w = (uint32_t)v->as.unsigned_integer;
            nmf_printf(p->out, "bytes\"%02x%02x%02x%02x\"", w & 0xff, w >> 8 & 0xff, w >> 16 & 0xff, w >> 24);
        } else if (is(v, STRING) && text < v->as.text.size) {
            val shown = *v;
            shown.as.text.size = text;
            write_value(p, p->out, type_name, &shown);
        } else if (pin->via && !strcmp(type_name, "float") && (is(v, UNSIGNED) || is(v, SIGNED))) {
            /* An operand has no declared type: a whole float shows its point. */
            write_value(p, p->out, type_name, v);
            nmf_printf(p->out, ".0");
        } else if (!object)
            write_value(p, p->out, type_name, v);
        else if (is(target, NONE))
            nmf_printf(p->out, "none");
        else if (script)
            nmf_printf(p->out, "%s", held->label.data);
        else
            nmf_append(p->out, target->as.text.data, target->as.text.size);
        nmf_printf(p->out, ";\n");
        free(named.data);
        local->folded = true;
    }
    return !p->out->failed;
}
static bool fold_constants(projection *p, const val *b, int depth)
{
    const val *pins = get(b, "pins");
    size_t n = length(pins);
    nmf_buffer_t *lines = calloc(n ? n : 1, sizeof(*lines));
    if (!lines)
        return false;
    bool ok = true, shown = false;
    nmf_buffer_t *out = p->out;
    /* The target, which a node reads before its pins. */
    symbol *target = is(get(b, "target"), REF) ? lookup(p, get(b, "target")) : NULL;
    if (target && type(target->object, "ParameterIn"))
        ok = fold_pin(p, b, target, SIZE_MAX, depth);
    for (size_t i = 0; ok && i < n; i++) {
        symbol *pin = lookup(p, at(pins, i));
        if (!pin || !type(pin->object, "ParameterIn"))
            continue;
        /* A pin an assignment shows keeps what follows ` = ` for that
         * statement instead of its line. */
        p->out = lines + i;
        ok = fold_pin(p, b, pin, i, depth);
        /* A pin the node adds has its line in its place: added slots come
         * in the order of their lines. */
        const val *pf = pin->object->as.object.fields, *pin_name = get(pf, "name");
        const char *type_name = pin->extra && !pin->lined && !pin->via ? declared_type(p, pf) : NULL;
        if (ok && type_name && is(pin_name, STRING) && !clashes(p, b, pin_name->as.text) &&
            pin_named(p, pins, pin, pin_name->as.text, i)) {
            nmf_printf(p->out, "%*s", depth, "");
            slot_word(p, "pin", pin, pin_name->as.text, true);
            nmf_printf(p->out, ": ");
            nmf_literal_write_name(p->out, word(type_name));
            nmf_printf(p->out, ";\n");
            pin->name_shown = true;
        }
        p->out = out;
        if (!pin->via || !ok || !lines[i].size)
            continue;
        nmf_buffer_t *aside = lines + i;
        size_t from = 0;
        bool in_str = false;
        while (from + 3 <= aside->size) {
            char ch = aside->data[from];
            if (in_str) {
                if (ch == '\\' && from + 1 < aside->size)
                    from++;
                else if (ch == '"')
                    in_str = false;
            } else if (ch == '"')
                in_str = true;
            else if (!memcmp(aside->data + from, " = ", 3))
                break;
            from++;
        }
        if (from + 3 > aside->size)
            continue;
        from += 3;
        ok = !aside->failed && aside->size >= from + 2;
        if (ok)
            pin->via_text = nmf_arena_text(p->arena, aside->data + from, aside->size - from - 2);
        pin->disabled_shown = false; /* Its line is gone; its record keeps it. */
        if (!pin->linked && (pin->retyped || pin->added))
            pin->name_shown = false;
        ok = ok && pin->via_text.data;
        aside->size = 0;
        shown = true;
    }
    /* A statement that shows its node gives a case's labels and a Test's
     * operator; a pin whose constant was not folded keeps its line. */
    for (size_t i = 0; ok && i < n; i++) {
        symbol *pin = lookup(p, at(pins, i));
        symbol *local = pin ? lookup(p, get(get(pin->object->as.object.fields, "direct"), "source")) : NULL;
        if (pin && pin->labelled && !pin->via && shown && local && local->folded) {
            pin->disabled_shown = false;
            continue;
        }
        nmf_append(out, lines[i].data, lines[i].size);
    }
    for (size_t i = 0; i < n; i++)
        free(lines[i].data);
    free(lines);
    return ok && !out->failed && route_outputs(p, b, depth);
}

/* A graph is a behavior too: its own pins and locals read as declarations
 * in its body, `pin NAME: TYPE = SOURCE;` and `local NAME: TYPE = VALUE;`,
 * and their records leave out what these say. A local whose constant a
 * node's pin shows stays with that pin. */
static const char *declared_type_guid(projection *p, nmf_guid_t t)
{
    const nmf_catalog_t *c = p->catalog;
    const char *name = c && c->type_name ? c->type_name(c->user, t) : NULL;
    nmf_guid_t back;
    if (!name || !c->type)
        return NULL;
    if (c->type(c->user, name, &back) && nmf_guid_equal(t, back))
        return name;
    /* One of several types of the name goes by the name and its guid. */
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%s %08X-%08X", name, t.d1, t.d2);
    nmf_text_t both = b.failed ? (nmf_text_t){0} : nmf_arena_text(p->arena, b.data, b.size);
    free(b.data);
    return both.data && c->type(c->user, both.data, &back) && nmf_guid_equal(t, back) ? both.data : NULL;
}
static const char *declared_type(projection *p, const val *fields)
{
    nmf_guid_t t;
    return parameter_type(fields, &t) ? declared_type_guid(p, t) : NULL;
}
/* The values a source writes as the record of their state: a 2D Curve's
 * keys and interpolation, the objects a Collection holds, and the flags a
 * Dependencies value gives each class. The chunk's class and type are the
 * kind's own. */
static bool dependency_type(nmf_text_t type);
typedef struct {
    unsigned cls, tag;
    const char *fields[3];
} state_kind;
/* The chunk class and identifier of a Collection's state (CK_PARAM_OBJARRAY). */
#define COLLECTION_STATE 80u
static const state_kind *state_kind_of(nmf_text_t type)
{
    static const state_kind curve = {14, 14, {"keys", "interpolation"}},
                            collection = {COLLECTION_STATE, COLLECTION_STATE, {"objects"}},
                            classes = {0, 0x12248768u, {"classes"}};
    return nmf_text_is(type, "2D Curve")     ? &curve
           : nmf_text_is(type, "Collection") ? &collection
           : dependency_type(type)           ? &classes
                                             : NULL;
}
/* A value's state as its kind's record shows it; NULL for any other. */
static const val *shown_state(const val *param, const char *type_name)
{
    static const char *const keys[] = {"type", "state", NULL};
    const state_kind *k = type_name ? state_kind_of((nmf_text_t){type_name, strlen(type_name)}) : NULL;
    const val *state = get(param, "state"), *cls = get(state, "class"), *tag = get(state, "type");
    if (!k || !keys_within(param, keys) || !is(state, RECORD) || state->as.record.count < 3 ||
        !is(cls, UNSIGNED) || cls->as.unsigned_integer != k->cls || !is(tag, UNSIGNED) ||
        tag->as.unsigned_integer != k->tag)
        return NULL;
    size_t n = 0;
    while (n < 3 && k->fields[n])
        n++;
    if (state->as.record.count != 2 + n)
        return NULL;
    for (size_t i = 0; i < n; i++)
        if (!nmf_text_is(state->as.record.fields[2 + i].key, k->fields[i]))
            return NULL;
    return state;
}
/* A record or list on one line when it ends by `end`, else one field or item
 * a line; `flags` in hexadecimal, as objects write them. */
static bool flat_record(nmf_buffer_t *out, const val *v, nmf_text_t key, size_t end)
{
    bool record = is(v, RECORD);
    if (!record && !is(v, ARRAY)) {
        /* An object of the document, which a script names as it is named
         * there. */
        if (is(v, REF) && !v->port)
            nmf_append(out, v->as.text.data, v->as.text.size);
        else if (is(v, UNSIGNED) && nmf_text_is(key, "flags") && v->as.unsigned_integer <= UINT32_MAX)
            nmf_printf(out, "0x%08X", (unsigned)v->as.unsigned_integer);
        else
            nmf_ast_write_expr(out, &(nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = (val *)v});
        return out->size <= end;
    }
    nmf_printf(out, record ? "{" : "[");
    size_t n = record ? v->as.record.count : length(v);
    for (size_t i = 0; i < n; i++) {
        nmf_printf(out, i ? ", " : "");
        if (record) {
            nmf_append(out, v->as.record.fields[i].key.data, v->as.record.fields[i].key.size);
            nmf_printf(out, ": ");
        }
        if (out->size > end || !flat_record(out, record ? v->as.record.fields[i].value : at(v, i),
                                            record ? v->as.record.fields[i].key : key, end))
            return false;
    }
    nmf_printf(out, record ? "}" : "]");
    return out->size <= end;
}
static void write_record(nmf_buffer_t *out, const val *v, nmf_text_t key, int indent)
{
    size_t start = out->size, line = start;
    while (line && out->data[line - 1] != '\n')
        line--;
    /* Room for the `;` or `,` that follows. */
    if (flat_record(out, v, key, line + 99) || out->failed || (!is(v, RECORD) && !is(v, ARRAY)))
        return;
    out->size = start;
    bool record = is(v, RECORD);
    nmf_printf(out, record ? "{" : "[");
    size_t n = record ? v->as.record.count : length(v);
    for (size_t i = 0; i < n; i++) {
        nmf_printf(out, "%s\n%*s", i ? "," : "", indent + 4, "");
        if (record) {
            nmf_append(out, v->as.record.fields[i].key.data, v->as.record.fields[i].key.size);
            nmf_printf(out, ": ");
        }
        write_record(out, record ? v->as.record.fields[i].value : at(v, i),
                     record ? v->as.record.fields[i].key : key, indent + 4);
    }
    nmf_printf(out, "\n%*s%s", indent, "", record ? "}" : "]");
}
/* The identifier CKStructSaver begins a structure's value with. */
#define STRUCT_STATE 0x12348765u
/* A structure's value as its type's constructor shows it, `Floor(0, false,
 * …)`: a member each, of the member's type, a plain value or no object. */
static bool struct_value(projection *p, const val *param, const char *type_name, nmf_buffer_t *out)
{
    static const char *const keys[] = {"type", "state", NULL}, *const fields[] = {"class", "type", "parameters", NULL};
    const nmf_catalog_t *c = p->catalog;
    const val *state = get(param, "state"), *cls = get(state, "class"), *tag = get(state, "type");
    const val *members = get(state, "parameters");
    nmf_guid_t t;
    nmf_type_info_t info = {0};
    if (!c || !c->member || !c->type_info || !c->type_name || !keys_within(param, keys) ||
        !keys_within(state, fields) || !is(cls, UNSIGNED) || cls->as.unsigned_integer || !is(tag, UNSIGNED) ||
        tag->as.unsigned_integer != STRUCT_STATE || !is(members, ARRAY) || !nmf_ast_guid(get(param, "type"), &t) ||
        !c->type_info(c->user, t, &info) || !(info.flags & NMF_TYPE_STRUCT) || info.members != length(members))
        return false;
    size_t mark = out->size;
    nmf_printf(out, " = ");
    nmf_literal_write_name(out, word(type_name));
    nmf_printf(out, "(");
    each(i, members) {
        const val *m = at(members, i), *v = get(m, "value"), *ref = get(m, "reference");
        nmf_type_member_t member;
        nmf_guid_t have;
        const char *name = NULL;
        bool plain = keys_within(m, (const char *[]){"type", "value", "reference", NULL}) && !!v != !!ref &&
                     (v ? constant_value(v) : is(ref, NONE));
        if (!plain || !c->member(c->user, t, i, &member) || !nmf_ast_guid(get(m, "type"), &have) ||
            !nmf_guid_equal(have, member.type) || !(name = c->type_name(c->user, member.type)) ||
            (v && !strcmp(name, "bool") && !is(v, BOOL))) {
            out->size = mark;
            return false;
        }
        nmf_printf(out, i ? ", " : "");
        if (ref)
            nmf_printf(out, "none");
        else if (is(v, UNSIGNED) && !strcmp(name, "float"))
            nmf_printf(out, "%llu.0", (unsigned long long)v->as.unsigned_integer);
        else
            write_value(p, out, name, v);
    }
    nmf_printf(out, ")");
    return true;
}
/* The value a graph's local declaration shows, written to `out`; false for
 * one it cannot show. A curve reads as the record of its keys. */
static bool local_value(projection *p, const val *param, const char *type_name, nmf_buffer_t *out)
{
    const val *record = shown_state(param, type_name);
    /* A Collection shows only objects the document declares by a plain name:
     * a script compiles no other. */
    const val *items = record ? get(record, "objects") : NULL;
    for (size_t i = 0; items && i < length(items); i++)
        if (!named_in_document(p, at(items, i)))
            record = NULL;
    if (record) {
        size_t line = out->size;
        while (line && out->data[line - 1] != '\n')
            line--;
        int indent = 0;
        while (line + indent < out->size && out->data[line + indent] == ' ')
            indent++;
        nmf_ast_field_t *shown = record->as.record.fields + 2;
        nmf_printf(out, " = ");
        write_record(out, &(val){.kind = NMF_VALUE_RECORD, .as.record = {shown, record->as.record.count - 2}},
                     (nmf_text_t){0}, indent);
        return !out->failed;
    }
    if (type_name && struct_value(p, param, type_name, out))
        return !out->failed;
    /* Padding is how the file saved the value, which the record keeps. */
    static const char *const keys[] = {"type", "value", "reference", "padding", NULL};
    const val *v = get(param, "value"), *target = get(param, "reference");
    nmf_buffer_t named = {0};
    if (named_value(p, param, type_name, &named)) {
        nmf_printf(out, " = ");
        nmf_append(out, named.data, named.size);
        free(named.data);
        return true;
    }
    free(named.data);
    if (!keys_within(param, keys))
        return false;
    /* A bool saved as a word other than 0 or 1 is written as its bytes. */
    if (type_name && !strcmp(type_name, "bool") && is(v, UNSIGNED) && v->as.unsigned_integer > 1 &&
        v->as.unsigned_integer <= UINT32_MAX) {
        uint32_t w = (uint32_t)v->as.unsigned_integer;
        nmf_printf(out, " = bytes\"%02x%02x%02x%02x\"", w & 0xff, w >> 8 & 0xff, w >> 16 & 0xff, w >> 24);
        return !out->failed;
    }
    /* A string saved with no end, `{text: ...}`, is written as its bytes. */
    const val *unended = is(v, RECORD) && v->as.record.count == 1 ? get(v, "text") : NULL;
    if (type_name && !strcmp(type_name, "string") && is(unended, STRING) && unended->as.text.size) {
        nmf_printf(out, " = bytes\"");
        for (size_t i = 0; i < unended->as.text.size; i++)
            nmf_printf(out, "%02x", (unsigned)(unsigned char)unended->as.text.data[i]);
        nmf_printf(out, "\"");
        return !out->failed;
    }
    /* A string with a zero byte inside is written as its bytes, its end
     * included. */
    if (type_name && !strcmp(type_name, "string") && is(v, STRING) &&
        memchr(v->as.text.data, 0, v->as.text.size)) {
        nmf_printf(out, " = bytes\"");
        for (size_t i = 0; i < v->as.text.size; i++)
            nmf_printf(out, "%02x", (unsigned)(unsigned char)v->as.text.data[i]);
        nmf_printf(out, "00\"");
        return !out->failed;
    }
    /* A parameter type as a value is written by the language's word for it. */
    nmf_guid_t holder, kind;
    if (is(v, GUID) && nmf_ast_guid(get(param, "type"), &holder) && nmf_original_names_types(holder)) {
        const nmf_word_t *w = nmf_ast_guid(v, &kind) && keys_within(param, (const char *[]){"type", "value", NULL})
                                  ? nmf_word_of_guid(kind)
                                  : NULL;
        if (w)
            nmf_printf(out, " = %s", w->word);
        return w && !out->failed;
    }
    /* A string saved in another encoding, or with bytes after its end, is
     * written as its bytes. */
    if (v && (constant_value(v) || composite_value(v) ||
              (is(v, BYTES) && type_name && !strcmp(type_name, "string")))) {
        nmf_printf(out, " = ");
        write_value(p, out, type_name, v);
        return true;
    }
    if (v)
        return false;
    if (!target)
        return true;
    if (is(target, NONE)) {
        nmf_printf(out, " = none");
        return true;
    }
    symbol *held = is(target, REF) ? lookup(p, target) : NULL;
    if (held && held->script && held->label.data) {
        nmf_printf(out, " = %s", held->label.data);
        return true;
    }
    if (!named_in_document(p, target))
        return false;
    nmf_printf(out, " = ");
    nmf_append(out, target->as.text.data, target->as.text.size);
    return true;
}
/* An object outside the scripts' behaviors: not the document, nor a
 * behavior, its pulses or links. Its references to a script's behavior or
 * pulse name them by their path. */
static bool outside_behaviors(const root *r)
{
    return r->kind == NMF_ROOT_OBJECT && !get(r->as.object.fields, "script_bindings") && !type(r, "Behavior") &&
           !type(r, "BehaviorIO") && !type(r, "BehaviorLink");
}
/* References in `v` to a script's own behavior, by the script's name, and
 * to a pulse of a bound behavior, by that behavior's path; true when one
 * is named so. */
static bool name_scripts(projection *p, val *v)
{
    bool named = false;
    if (is(v, REF)) {
        symbol *s = lookup(p, v);
        if (s && s->script && s->label.data) {
            v->as.text = s->label;
            named = true;
        } else if (s && s->beh_path.size) {
            v->as.text = s->beh_path;
            named = true;
        } else if (s && s->pulse) {
            v->as.text = s->pulse_path;
            v->port = s->pulse;
            named = true;
        }
    } else if (is(v, ARRAY)) {
        each(i, v) named |= name_scripts(p, (val *)at(v, i));
    } else if (is(v, RECORD))
        for (size_t i = 0; i < v->as.record.count; i++)
            named |= name_scripts(p, (val *)v->as.record.fields[i].value);
    return named;
}
/* The type a local holding its script's host reads as: the type of the
 * pins that read it, when they agree; NULL otherwise. */
static const char *self_type(projection *p, symbol *s)
{
    const val *t = NULL;
    for (size_t i = 0; i < p->count; i++) {
        symbol *pin = &p->symbols[i];
        const val *direct = type(pin->object, "ParameterIn") ? get(pin->object->as.object.fields, "direct") : NULL;
        const val *source = get(direct, "source");
        if (!is(source, REF) || !nmf_text_equal(source->as.text, s->object->name.text))
            continue;
        if (t && !nmf_ast_value_equal(t, get(direct, "type")))
            return NULL;
        t = get(direct, "type");
    }
    nmf_guid_t g;
    if (!nmf_ast_guid(t, &g))
        return NULL;
    return declared_type_guid(p, g);
}
/* The name a graph's slot is written by in the graph: its symbol, or the
 * label its symbol has under the graph's path. */
static nmf_text_t graph_slot_name(const symbol *s, nmf_text_t graph)
{
    nmf_text_t name = s->object->name.text;
    if (nmf_literal_plain_name(name))
        return name;
    if (!s->label.size || !nmf_literal_plain_name(s->label) || !graph.size ||
        name.size != graph.size + 1 + s->label.size || memcmp(name.data, graph.data, graph.size) ||
        name.data[graph.size] != '.' || memcmp(name.data + graph.size + 1, s->label.data, s->label.size))
        return (nmf_text_t){0};
    return s->label;
}
/* The child that has a pin or an output the graph lists as its own, the
 * same object: CK's exported parameter. */
static const symbol *exposing_child(projection *p, const val *b, const val *slot, bool output)
{
    const val *nodes = get(b, "nodes");
    each(i, nodes) {
        symbol *child = lookup(p, at(nodes, i));
        const val *list = child ? get(behavior(child), output ? "pouts" : "pins") : NULL;
        each(j, list) if (nmf_text_equal(at(list, j)->as.text, slot->as.text)) return child;
    }
    return NULL;
}
static bool declare_slots(projection *p, const val *b, nmf_text_t graph, size_t at_text, bool spaced,
                          int depth)
{
    static const char *const pin_keys[] = {"id", "name", "direct", NULL}, *const local_keys[] = {"id", "name", "parameter", NULL};
    static const char *const direct_keys[] = {"type", "source", NULL};
    static const char *const pout_keys[] = {"id", "name", "parameter", "destinations", NULL};
    static const char *const kinds[] = {"pin", "local", "pout"}, *const lists[] = {"pins", "locals", "pouts"};
    nmf_buffer_t lines = {0};
    for (int k = 0; k < 3; k++) {
        const val *list = get(b, lists[k]);
        each(i, list) {
            symbol *s = lookup(p, at(list, i));
            const val *f = s ? s->object->as.object.fields : NULL;
            /* A local holding its script's host has no type of its own. */
            bool self = k == 1 && f && is(get(f, "self"), BOOL) && get(f, "self")->as.boolean &&
                        !get(f, "parameter") && keys_within(f, (const char *[]){"id", "name", "self", NULL});
            const char *type_name = self ? self_type(p, s) : f ? declared_type(p, f) : NULL;
            nmf_text_t name = s ? graph_slot_name(s, graph) : (nmf_text_t){0};
            /* A child's own slot: `expose child.pin["Name"] as pin name;`,
             * or `expose child.pin[N] as pin name;` when the block has
             * duplicate slot names. */
            const symbol *child = k != 1 && name.size ? exposing_child(p, b, at(list, i), k == 2) : NULL;
            bool child_graph = child && !get(behavior((symbol *)child), "prototype");
            nmf_text_t saved = child_graph && s ? graph_slot_name(s, child->path) : (nmf_text_t){0};
            if (!saved.size)
                saved = s && s->display.size ? s->display
                        : f && is(get(f, "name"), STRING) ? get(f, "name")->as.text
                                                          : (nmf_text_t){0};
            if (child && child->label.size && (s->by_place || saved.size)) {
                nmf_printf(&lines, "%*sexpose %s.%s[", depth, "", child->label.data, k ? "pout" : "pin");
                if (s->by_place)
                    nmf_printf(&lines, "%zu", s->place);
                else
                    nmf_literal_write_string(&lines, saved);
                nmf_printf(&lines, "] as %s ", k ? "pout" : "pin");
                nmf_append(&lines, name.data, name.size);
                /* The child's line gives the slot; the record stays the
                 * child's derived pin. */
                nmf_printf(&lines, ";\n");
                continue;
            }
            if (!type_name || s->derived || s->folded || s->implied || s->value_of || !name.size)
                continue;
            size_t mark = lines.size;
            nmf_printf(&lines, "%*s%s ", depth, "", kinds[k]);
            nmf_append(&lines, name.data, name.size);
            nmf_printf(&lines, ": ");
            nmf_literal_write_name(&lines, word(type_name));
            bool shown;
            if (k == 2) {
                /* A graph's own output: its value, and the parameters of the
                 * graph around that it writes. */
                const val *dest = get(f, "destinations");
                shown = type(s->object, "ParameterOut") && keys_within(f, pout_keys) && !s->routed &&
                        local_value(p, get(f, "parameter"), type_name, &lines);
                each(j, dest) shown = shown && plain_parameter(p, at(dest, j));
                if (shown && length(dest)) {
                    nmf_printf(&lines, " -> %s", length(dest) > 1 ? "[" : "");
                    each(j, dest) {
                        nmf_printf(&lines, "%s", j ? ", " : "");
                        nmf_append(&lines, at(dest, j)->as.text.data, at(dest, j)->as.text.size);
                    }
                    if (length(dest) > 1)
                        nmf_printf(&lines, "]");
                }
            } else if (self) {
                nmf_printf(&lines, " = self");
                shown = type(s->object, "ParameterLocal");
            } else if (k)
                shown = type(s->object, "ParameterLocal") && keys_within(f, local_keys) &&
                        local_value(p, get(f, "parameter"), type_name, &lines);
            else {
                /* A pin that shares another pin's value reads that pin, as
                 * any pin a pin reads is shared. */
                const val *shared = get(f, "direct") ? NULL : get(f, "shared");
                const val *direct = shared ? shared : get(f, "direct"), *source = get(direct, "source");
                symbol *read = shared && is(source, REF) ? lookup(p, source) : NULL;
                shown = type(s->object, "ParameterIn") &&
                        keys_within(f, shared ? (const char *[]){"id", "name", "shared", NULL} : pin_keys) &&
                        keys_within(direct, direct_keys) && source &&
                        (shared ? read && type(read->object, "ParameterIn") && plain_parameter(p, source)
                                : is(source, NONE) || plain_parameter(p, source));
                if (shown) {
                    nmf_printf(&lines, " = ");
                    if (is(source, NONE))
                        nmf_printf(&lines, "none");
                    else
                        nmf_append(&lines, source->as.text.data, source->as.text.size);
                }
            }
            if (!shown) {
                lines.size = mark;
                continue;
            }
            nmf_printf(&lines, ";\n");
            s->declared = true;
        }
    }
    bool ok = !lines.failed;
    if (ok && lines.size) {
        size_t end = p->out->size, size = lines.size + spaced;
        nmf_printf(p->out, "%*s", (int)size, "");
        if (!p->out->failed) {
            memmove(p->out->data + at_text + size, p->out->data + at_text, end - at_text);
            if (spaced)
                p->out->data[at_text] = '\n';
            memcpy(p->out->data + at_text + spaced, lines.data, lines.size);
        }
    }
    free(lines.data);
    return ok && !p->out->failed;
}

/* The place of a block's local or setting `i` among those of its lane. */
static size_t lane_place(const nmf_catalog_t *c, nmf_entry_t entry, size_t i, bool setting)
{
    size_t k = 0;
    nmf_slot_info_t slot = {0};
    for (size_t j = 0; j < i; j++)
        k += !c->slot(c->user, entry, NMF_SLOT_LOCAL, j, &slot) && slot.setting == setting;
    return k;
}
/* A native node's settings and locals that hold other than their block's
 * defaults show them: `setting NAME: TYPE = VALUE;`, or `local[N]` for one
 * with no name. */
static bool show_locals(projection *p, const val *b, nmf_entry_t entry, int depth)
{
    const nmf_catalog_t *c = p->catalog;
    const val *locals = get(b, "locals");
    each(i, locals) {
        symbol *s = lookup(p, at(locals, i));
        nmf_slot_info_t slot = {0};
        size_t place = c->slot ? local_place(p, locals, entry, i) : SIZE_MAX;
        if (!s || !s->derived || !s->defaulted || s->op_key || !c->slot ||
            c->slot(c->user, entry, NMF_SLOT_LOCAL, place, &slot) || !slot.name)
            continue;
        const val *f = s->object->as.object.fields, *v = get(f, "parameter"), *x = get(v, "value");
        uint8_t want[64], have[64];
        size_t size = default_bytes(c, s->slot_type, s->slot_default, want);
        const char *type_name = declared_type(p, f);
        /* Bytes saved after a string's end stay in the record. A message,
         * an object or a state is shown too. */
        bool other = !x && ((get(v, "reference") && !is(get(v, "reference"), NONE)) || get(v, "index") ||
                            get(v, "state"));
        if ((!x && !other) || !type_name ||
            !keys_within(v, (const char *[]){"type", "value", "padding", "reference", "manager", "index", "state",
                                             NULL}) ||
            (x && size && record_bytes(s->slot_type, x, have) == size && !memcmp(want, have, size)))
            continue;
        size_t mark = p->out->size;
        nmf_printf(p->out, "%*s%s", depth, "", slot.setting ? "setting" : "local");
        if (slot.name[0]) {
            nmf_printf(p->out, " ");
            nmf_literal_write_name(p->out, word(slot.name));
        } else /* One with no name goes by its place in its lane. */
            nmf_printf(p->out, "[%zu]", lane_place(c, entry, place, slot.setting));
        nmf_printf(p->out, ": ");
        nmf_literal_write_name(p->out, word(type_name));
        if (!local_value(p, v, type_name, p->out)) {
            p->out->size = mark;
            continue;
        }
        nmf_printf(p->out, ";\n");
        s->line_value = true;
    }
    return !p->out->failed;
}

/* Create String's format for each pin after its Delimiter, a setting the
 * compiler makes as its callback does: named after the pin, "%d" for an
 * int pin, "%g" for a float, "%s" for any other. One saved otherwise, as
 * when the pin changed its type later, shows its value. */
static bool show_formats(projection *p, const val *b, const val *proto, int depth)
{
    nmf_guid_t g;
    if (!nmf_ast_guid(proto, &g) || !nmf_guid_equal(g, NMF_GUID_C(0x4bcd2f9d, 0x382652e2)))
        return true;
    const val *pins = get(b, "pins"), *locals = get(b, "locals");
    each(i, locals) {
        symbol *s = lookup(p, at(locals, i)), *pin = i + 1 < length(pins) ? lookup(p, at(pins, i + 1)) : NULL;
        if (!s || !pin || !type(s->object, "ParameterLocal"))
            continue;
        const val *f = s->object->as.object.fields, *v = get(f, "parameter"), *x = get(v, "value"),
                  *name = get(f, "name"), *pin_name = get(pin->object->as.object.fields, "name");
        nmf_guid_t t, pin_type;
        size_t text_len = is(x, STRING) ? c_string(x) : SIZE_MAX;
        if (!is(x, STRING) || !is(name, STRING) || !is(pin_name, STRING) || !parameter_type(f, &t) ||
            !nmf_guid_equal(t, NMF_GUID_STRING) ||
            !parameter_type(pin->object->as.object.fields, &pin_type) ||
            !nmf_text_equal(name->as.text, pin_name->as.text) || text_len == SIZE_MAX ||
            !keys_within(v, (const char *[]){"type", "value", "padding", NULL}))
            continue;
        bool unique = true;
        each(j, locals) {
            if (j == i)
                continue;
            symbol *other = lookup(p, at(locals, j));
            const val *oname = other ? get(other->object->as.object.fields, "name") : NULL;
            if (is(oname, STRING) && nmf_text_equal(oname->as.text, name->as.text)) {
                unique = false;
                break;
            }
        }
        if (!unique)
            continue;
        nmf_text_t shown = {x->as.text.data, text_len};
        const char *made = nmf_guid_equal(pin_type, NMF_GUID_INT)     ? "%d"
                           : nmf_guid_equal(pin_type, NMF_GUID_FLOAT) ? "%g"
                                                                      : "%s";
        if (nmf_text_is(shown, made))
            continue;
        nmf_printf(p->out, "%*ssetting ", depth, "");
        nmf_literal_write_name(p->out, name->as.text);
        nmf_printf(p->out, ": string = ");
        nmf_literal_write_string(p->out, shown);
        nmf_printf(p->out, ";\n");
        /* The line gives the value; restoring puts it back in the record. */
        val *rest = copy_except(p->arena, v, (const char *[]){"value", NULL}, 1);
        if (rest && text_len < x->as.text.size) {
            val *sz = number(p->arena, x->as.text.size);
            rest = sz ? replaced(p->arena, rest, "text_size", sz, NULL) : NULL;
        }
        val *fields = rest ? replaced(p->arena, f, "parameter", rest, NULL) : NULL;
        if (!fields)
            return false;
        s->object->as.object.fields = fields;
        s->edited = true;
    }
    return !p->out->failed;
}

/* The fields of a readable behavior's settings and binding a source says
 * in `@[behavior_state: {...}]`: numbers the compiler would not make on its
 * own. They leave `settings` and the binding's activity is returned apart.
 * NULL for none. */
static val *saved_state(projection *p, val *settings, const val *activity, bool graph)
{
    static const char *const keys[] = {"flags", "priority", "compatible_class", "version"};
    val *state = make(p->arena, NMF_VALUE_RECORD, 5);
    if (!state)
        return NULL;
    for (size_t k = 0; k < sizeof(keys) / sizeof(*keys); k++) {
        const val *v = get(settings, keys[k]);
        if (!is(v, UNSIGNED) && !is(v, SIGNED))
            continue;
        /* A graph the compiler makes has no flags, and the class of the
         * graph around it: flags of 0 say it saved none, any object's. */
        bool any_class = p->around_class && p->around_class != NMF_CLASS_BEHAVIORAL_OBJECT;
        if (!(graph && k == 0 && same_number(v, 0) && !any_class))
            put(state, keys[k], v);
        drop(settings, keys[k]);
    }
    if (is(activity, UNSIGNED))
        put(state, "activity", activity);
    return state->as.record.count ? state : NULL;
}

static bool project(projection *p, symbol *s, const char *owner, int depth)
{
    nmf_set_t ports_used = {.arena = p->arena, .same = nmf_set_same_text};
    val *binding = identity(p, s, "Behavior");
    if (!binding || depth > 4 * NMF_GRAPH_DEPTH_MAX)
        return false;
    s->record = binding;
    const val *f = s->object->as.object.fields, *b = behavior(s), *proto = get(b, "prototype");
    /* Ports, nested behaviors and actions share a lexical scope. A behavior
     * binds by its path, the labels of its graphs and its own, so the same
     * graph reads the same wherever it is copied. */
    const val *nodes = get(b, "nodes");
    bool first_native = false;
    if (!s->path.size)
        s->path = s->instance = s->label;
    /* A graph's pulses keep the names an earlier source gave them; a native
     * node's go by the names it saved. */
    for (int k = 0; p->readable && p->kept && !proto && k < 2; k++) {
        const val *ports = get(b, lane(k));
        each(i, ports) {
            symbol *io = lookup(p, at(ports, i));
            nmf_text_t name = io ? nmf_readable_kept(p->kept, get(io->object->as.object.fields, "id")) : (nmf_text_t){0};
            if (io && !name.size)
                name = nmf_readable_kept_pulse(p->kept, get(f, "id"), k, i);
            if (!name.size || nmf_set_find(&ports_used, nmf_hash_text(name), &name))
                continue;
            if (!nmf_readable_reserve(&ports_used, name))
                return false;
            io->kept = true;
            io->label = name;
        }
    }
    /* Kept names first, as they were, then generated ones around them. */
    for (int kept_pass = 1; kept_pass >= 0; kept_pass--)
    each(i, nodes) {
        symbol *child = lookup(p, at(nodes, i));
        if (!child || !child->label.data)
            return false;
        if (child->kept != kept_pass)
            continue;
        if (p->readable) {
            nmf_text_t want = child->want.data ? child->want : child->label;
            child->label = child->kept && !nmf_set_find(&ports_used, nmf_hash_text(want), &want) &&
                                   nmf_readable_reserve(&ports_used, want)
                               ? want
                               : nmf_readable_name(&ports_used, want, "", "");
            if (!child->label.data)
                return false;
            if (!i)
                first_native = get(behavior(child), "prototype") != NULL;
        }
        child->path = nmf_path_join(p->arena, s->path, child->label);
        child->instance = nmf_ref_join(p->arena, s->instance, child->label);
        if (!child->path.data || !child->instance.data)
            return false;
    }
    const char *name = s->label.data;
    if (p->readable && !owner && !proto)
        nmf_printf(p->out, "\n");
    val *settings = copy_except(p->arena, b, topology, 2);
    /* A readable native node leaves out what its prototype says: its
     * flags, version and class. `none` marks one it did not save. */
    nmf_prototype_info_t info;
    if (p->readable && proto && settings && describe_prototype(p->catalog, proto, &info)) {
        if (same_number(get(settings, "flags"), saved_flags(&info)))
            drop(settings, "flags");
        if (!get(settings, "version"))
            put(settings, "version", make(p->arena, NMF_VALUE_NONE, 0));
        else if (same_number(get(settings, "version"), info.version))
            drop(settings, "version");
        if (!get(settings, "compatible_class") && saved_class(&info))
            put(settings, "compatible_class", make(p->arena, NMF_VALUE_NONE, 0));
        else if (saved_class(&info) && same_number(get(settings, "compatible_class"), saved_class(&info)))
            drop(settings, "compatible_class");
    }
    /* What it was saved with goes before its header. */
    val *state = p->readable && settings ? saved_state(p, settings, get(f, "activity"), !proto && !owner) : NULL;
    if (state) {
        nmf_printf(p->out, "%*s@[behavior_state: {", owner ? 0 : depth, "");
        for (size_t i = 0; i < state->as.record.count; i++) {
            const nmf_ast_field_t *field = &state->as.record.fields[i];
            nmf_ast_expr_t e = {.kind = NMF_EXPR_VALUE, .as.value = field->value};
            nmf_printf(p->out, "%s%s: ", i ? ", " : "", field->key.data);
            if (nmf_text_is(field->key, "flags") && is(field->value, UNSIGNED))
                nmf_printf(p->out, "0x%08X", (unsigned)field->value->as.unsigned_integer);
            else
                nmf_ast_write_expr(p->out, &e);
        }
        nmf_printf(p->out, "}]\n");
    }
    /* The attribute stays on its own line. Measure just the node when
     * deciding whether its overrides fit on one line. */
    size_t start = p->out->size;
    if (owner)
        nmf_printf(p->out, "script %s on %s {\n", name, owner);
    else if (proto) {
        const char *selector = prototype_name(p, proto);
        const char *library = selector && p->imports ? setting_library(p, b, proto, selector) : NULL;
        nmf_printf(p->out, "%*snode %s: ", depth, "", name);
        if (library) {
            /* Imported once, by the library's own name. */
            bool seen = false;
            for (size_t k = 0; k < p->imports->count && !seen; k++)
                seen = !strcmp(p->imports->names[k], library);
            if (!seen && p->imports->count < nmf_setting_slot_count)
                p->imports->names[p->imports->count++] = library;
            nmf_printf(p->out, "%s.", library);
        }
        if (selector)
            write_native(p->out, selector);
        else
            nmf_printf(p->out, "prototype<guid\"%s\">", proto->as.text.data);
        if (s->op_name) {
            nmf_printf(p->out, "<");
            nmf_literal_write_name(p->out, word(s->op_name));
            nmf_printf(p->out, ">");
        }
        /* A readable node lists only what it changes from its binding. */
        nmf_printf(p->out, p->readable ? " with {\n" : " {\n");
    } else
        nmf_printf(p->out, "%*sgraph %s {\n", depth, "", name);
    push(p->bindings, binding);
    val *instance = ref(p->arena, s->instance);
    put(binding, "instance", instance);
    /* Where the editor draws the node goes to the document's layout root. */
    const val *layout = get(f, "layout");
    val *placed = length(layout) ? make(p->arena, NMF_VALUE_RECORD, 2) : NULL;
    if (placed) {
        put(placed, "instance", instance);
        put(placed, "parts", layout);
        push(p->layouts, placed);
    } else
        put(binding, "layout", layout);
    put(binding, "settings", settings);
    if (!get(state, "activity"))
        put(binding, "activity", get(f, "activity"));
    /* A readable native node leaves out its name where its prototype gives it. */
    if (p->readable && proto && settings && describe_prototype(p->catalog, proto, &info)) {
        const val *saved_name = get(f, "name");
        if (is(saved_name, STRING) && info.name && nmf_text_is(saved_name->as.text, info.name))
            drop(binding, "name");
    }
    for (int k = 0; k < 2; k++) {
        const val *ports = get(b, lane(k));
        if (!length(ports))
            continue;
        val *list = make(p->arena, NMF_VALUE_ARRAY, length(ports));
        put(binding, lane(k), list);
        each(i, ports)
        {
            symbol *io = lookup(p, at(ports, i));
            val *id = identity(p, io, "BehaviorIO");
            if (!id)
                return false;
            io->port_owner = b;
            /* A readable binding leaves out a pulse's usual flags, and a
             * graph's says in its source that it was saved active. */
            const val *bits = get(io->object->as.object.fields, "flags");
            bool active = p->readable && !proto && same_number(bits, (k ? 2 : 1) | 0x100);
            if (!p->readable || (!active && !same_number(bits, k ? 2 : 1)))
                put(id, "flags", bits);
            push(list, id);
            io->label = io->kept     ? io->label
                        : p->readable ? display_label(&ports_used, io->object, port(k))
                                      : label(p->arena, io->object, i + 1, port(k));
            if (!io->label.data)
                return false;
            /* A native node's pulses follow from their saved names, so a
             * readable node leaves them out; restoring names them again. */
            if (!(p->readable && proto))
                nmf_printf(p->out, "%*s%s%s %s;\n", depth + 4, "", active ? "@[saved_active: true] " : "",
                           k ? "out" : "in", io->label.data);
        }
    }
    size_t declarations = p->out->size;
    nmf_entry_t entry = 0;
    bool described = p->readable && proto && describe_entry(p->catalog, proto, &info, &entry);
    if (described) {
        label_slots(p, b, entry);
        output_values(p, b, entry);
    }
    if (p->readable && proto && !fold_constants(p, b, depth + 4))
        return false;
    if (described)
        mark_derived(p, b, entry);
    if (described && (!show_locals(p, b, entry, depth + 4) || !show_formats(p, b, proto, depth + 4)))
        return false;
    if (!project_wires(p, b, depth + 4))
        return false;
    if (first_native)
        nmf_printf(p->out, "\n");
    /* Plan the graph's statements before its children print, so a pin one
     * assignment shows is left out of its node. */
    link_plan planned = {0};
    if (p->readable && !proto) {
        if (!plan_links(p, b, &planned))
            return false;
        mark_via(p, b, &planned);
    }
    uint64_t around = p->around_class;
    const val *own_class = get(b, "compatible_class");
    p->around_class = is(own_class, UNSIGNED)  ? own_class->as.unsigned_integer
                      : is(own_class, SIGNED) ? (uint64_t)own_class->as.signed_integer
                                              : NMF_CLASS_BEHAVIORAL_OBJECT;
    each(i, nodes) {
        symbol *child = lookup(p, at(nodes, i));
        if (!child || !project(p, child, NULL, depth + 4))
            return false;
    }
    p->around_class = around;
    /* Its children show the constants they read; the graph declares the rest. */
    if (p->readable && !proto &&
        !declare_slots(p, b, s->path, declarations, length(get(b, "inputs")) || length(get(b, "outputs")),
                       depth + 4))
        return false;
    projection scope = *p;
    scope.names = ports_used;
    if (!handlers(&scope, b, binding, p->readable && !proto ? &planned : NULL, depth + 4))
        return false;
    /* Each value a node left to an assignment is in exactly one. */
    each(i, nodes) {
        const val *pins = get(behavior(lookup(p, at(nodes, i))), "pins");
        each(j, pins) {
            symbol *pin = lookup(p, at(pins, j));
            if (pin && pin->via_text.size && !pin->via_written)
                return false;
        }
    }
    if (described)
        label_lines(p, b, entry, depth + 4);
    nmf_printf(p->out, "%*s}\n", depth, "");
    if (p->readable && proto && !owner && !length(nodes) && !length(get(b, "operations")) &&
        !length(get(b, "links")) && single_line(p->out, start, false) && p->out->size >= 10 &&
        !memcmp(p->out->data + p->out->size - 10, " with { }\n", 10)) {
        /* A node with nothing to show reads as `node NAME: TYPE;`. */
        p->out->size -= 10;
        nmf_printf(p->out, ";\n");
    }
    return !p->arena->failed && !p->out->failed;
}

/* A lookup's saved string can be only an initial value. Use it as a
 * display hint only for a local with no incoming parameter writes. */
static const val *constant_lookup_name(projection *p, const val *b)
{
    const val *pin = project_fields(p, at(get(b, "pins"), 0));
    symbol *src = lookup(p, get(get(pin, "direct"), "source"));
    if (!src || !type(src->object, "ParameterLocal") || src->written)
        return NULL;
    const val *param = get(src->object->as.object.fields, "parameter");
    return guid_is(get(param, "type"), "6bd010e2-115617ea") ? get(param, "value") : NULL;
}

/* Prefer the referenced object to the generic "Target" parameter. A
 * mutable local is named for its slot, never its initial object. */
static const val *visibility_target(projection *p, const val *target)
{
    const val *pin = project_fields(p, target);
    /* An exposed input names the graph's role even when several inputs
     * read the same output. Stop at the boundary to avoid following cycles. */
    const val *shared = get(pin, "shared");
    if (shared) {
        symbol *input = lookup(p, get(shared, "source"));
        if (!input || !type(input->object, "ParameterIn"))
            return NULL;
        const val *name = get(input->object->as.object.fields, "name");
        return is(name, STRING) && !nmf_readable_generic_port(name->as.text) ? name : NULL;
    }
    symbol *src = lookup(p, get(get(pin, "direct"), "source"));
    if (!src)
        return NULL;
    const val *fields = src->object->as.object.fields;
    if (type(src->object, "ParameterOut") || (type(src->object, "ParameterLocal") && src->written)) {
        if (is(src->lookup_name, STRING) && src->lookup_name->as.text.size)
            return src->lookup_name;
        /* A changing target can still have a role such as "Button". */
        const val *name = get(fields, "name");
        return is(name, STRING) && !nmf_readable_generic_port(name->as.text) ? name : NULL;
    }
    if (!type(src->object, "ParameterLocal"))
        return NULL;
    const val *object = get(get(fields, "parameter"), "reference");
    return get(project_fields(p, object), "name");
}

/* A name that tells a node apart: not empty, not a generic port name and
 * not the slot's own name. */
static bool telling(nmf_text_t text, nmf_text_t own)
{
    bool letter = false;
    for (size_t i = 0; i < text.size; i++)
        letter = letter || ((text.data[i] | 0x20) >= 'a' && (text.data[i] | 0x20) <= 'z');
    return letter && text.size >= 2 && !nmf_readable_generic_port(text) && !nmf_text_equal(text, own);
}
static nmf_text_t saved(const val *fields)
{
    const val *name = get(fields, "name");
    return is(name, STRING) ? name->as.text : (nmf_text_t){0};
}
/* What a node is given that tells it apart: a text, key or message one of
 * its pins holds, else an object one holds or it acts on, else the
 * parameter its first pin reads or its first output writes. */
static nmf_text_t subject(projection *p, const val *b)
{
    const val *pins = get(b, "pins"), *pouts = get(b, "pouts");
    for (int pass = 0; pass < 2; pass++)
        each(i, pins) {
            const val *pin = project_fields(p, at(pins, i));
            symbol *src = lookup(p, get(get(pin, "direct"), "source"));
            if (!src || !type(src->object, "ParameterLocal") || src->written)
                continue;
            const val *param = get(src->object->as.object.fields, "parameter"), *v = get(param, "value");
            const val *index = get(param, "index");
            nmf_text_t text = {0};
            if (pass) {
                symbol *held = lookup(p, get(param, "reference"));
                if (held && !type(held->object, "Behavior") && !type(held->object, "BehaviorIO") &&
                    !type(held->object, "BehaviorLink"))
                    text = saved(held->object->as.object.fields);
            } else if (is(v, STRING))
                text = v->as.text;
            else if (guid_is(get(param, "manager"), MESSAGE_MANAGER) && is(index, UNSIGNED) &&
                     index->as.unsigned_integer < length(p->messages))
                text = saved(at(p->messages, index->as.unsigned_integer));
            else if (guid_is(get(param, "type"), "fa6e1bdd-62d2abd7") && is(v, UNSIGNED) && v->as.unsigned_integer &&
                     v->as.unsigned_integer <= UINT32_MAX) {
                const char *key = key_name(p->catalog, (uint32_t)v->as.unsigned_integer);
                text = key ? word(key) : text;
            }
            if (telling(text, saved(pin)))
                return text;
        }
    const val *target = is(get(b, "target"), REF) ? visibility_target(p, get(b, "target")) : NULL;
    if (is(target, STRING) && telling(target->as.text, word("Target")))
        return target->as.text;
    const val *first = length(pins) ? project_fields(p, at(pins, 0)) : NULL;
    symbol *src = first ? lookup(p, get(get(first, "direct"), "source")) : NULL;
    if (src && telling(saved(src->object->as.object.fields), saved(first)))
        return saved(src->object->as.object.fields);
    const val *out = length(pouts) ? project_fields(p, at(pouts, 0)) : NULL, *dest = get(out, "destinations");
    symbol *to = length(dest) == 1 ? lookup(p, at(dest, 0)) : NULL;
    if (to && telling(saved(to->object->as.object.fields), saved(out)))
        return saved(to->object->as.object.fields);
    return (nmf_text_t){0};
}
/* The verb a name starts with for blocks met often; NULL for the block's
 * own name. */
static const char *verb(const char *block)
{
    static const char *const verbs[][2] = {
        {"Send Message", "send"},         {"Send Message To Group", "send"}, {"Wait Message", "waitFor"},
        {"Key Event", "onKey"},           {"Activate Script", "activate"},  {"Deactivate Script", "deactivate"},
        {"Wave Player", "play"},          {"Binary Switch", "if"},          {"Identity", "set"},
        {"Get Cell", "get"},              {"Set Cell", "set"},              {"Group Iterator", "each"},
        {"Test", "test"},                 {"Parameter Selector", "select"}, {"Set 2D Material", "setMaterial"},
        {"2D Text", "text"},              {"Physicalize", "physicalize"},   {"Unphysicalize", "unphysicalize"},
    };
    for (size_t i = 0; i < sizeof verbs / sizeof *verbs; i++)
        if (!strcmp(block, verbs[i][0]))
            return verbs[i][1];
    return NULL;
}

/* The projection owns its parsed, temporary tree. Keep ordinary resource
 * declarations verbatim, in particular the original float spellings. */
static uint64_t file_id(const symbol *s)
{
    const val *id = get(s->object->as.object.fields, "id");
    return is(id, UNSIGNED) ? id->as.unsigned_integer : 0;
}
/* The local or output a pin alone is fed by, saved just before it. */
static symbol *own_constant(projection *p, symbol *pin)
{
    symbol *c = pin ? lookup(p, get(get(pin->object->as.object.fields, "direct"), "source")) : NULL;
    return c && (type(c->object, "ParameterLocal") || (type(c->object, "ParameterOut") && !c->output_of)) &&
                   c->pin_readers == 1 &&
                   c->index + 1 == pin->index
               ? c
               : NULL;
}
static bool pack_node(projection *p, symbol *s)
{
    const val *b = behavior(s);
    size_t most = 3 + length(get(b, "inputs")) + length(get(b, "outputs")) + 2 * length(get(b, "pins")) +
                  length(get(b, "pouts")) + length(get(b, "locals"));
    symbol **run = nmf_arena_alloc(p->arena, most * sizeof(symbol *));
    size_t n = 0;
    if (!run)
        return false;
    for (int k = 0; k < 2; k++)
        each(i, get(b, lane(k))) run[n++] = lookup(p, at(get(b, lane(k)), i));
    static const char *const lists[] = {"pins", "pouts", "locals", "target"};
    for (int k = 0; k < 4; k++) {
        const val *list = get(b, lists[k]);
        size_t count = k == 3 ? !!list : length(list);
        for (size_t i = 0; i < count; i++) {
            symbol *slot = lookup(p, k == 3 ? list : at(list, i));
            symbol *c = k == 0 || k == 3 ? own_constant(p, slot) : NULL;
            if (c)
                run[n++] = c;
            run[n++] = slot;
        }
    }
    for (size_t i = 0; i < n; i++)
        if (!run[i] || run[i]->member || !file_id(run[i]))
            return true;
    /* From the node back, each record saved just before the next joins it;
     * one saved elsewhere stays where object_order puts it, and so does
     * the local of a pin that stays. A file ID one less than the next one's
     * follows from it. */
    size_t at = s->index, joined = 0;
    uint64_t id = file_id(s);
    bool *in = nmf_arena_alloc(p->arena, n * sizeof(bool));
    if (!in)
        return false;
    for (size_t i = n; i-- > 0;) {
        symbol *r = run[i];
        bool own = i + 1 < n && own_constant(p, run[i + 1]) == r;
        in[i] = r->index + 1 == at && (!own || in[i + 1]);
        /* A pulse that joins saves no file ID, so its ID must follow. */
        if (in[i] && type(r->object, "BehaviorIO") && file_id(r) + 1 != id)
            in[i] = false;
        if (!in[i])
            continue;
        r->chained = file_id(r) + 1 == id;
        at = r->index;
        id = file_id(r);
        joined++;
    }
    if (!joined)
        return true;
    for (size_t i = 0; i < n; i++)
        if (in[i]) {
            run[i]->member = true;
            if (run[i]->index == at)
                run[0 + i]->run_head = ref(p->arena, s->object->name.text);
        }
    s->member = s->packed = true;
    return true;
}
/* Whether a pin's constant reads without naming a parameter, so a source
 * that leaves the pin out still says the local is its own. */
static bool constant_reads_alone(projection *p, symbol *c)
{
    const val *param = get(c->object->as.object.fields, "parameter");
    if (get(param, "value"))
        return true;
    symbol *held = lookup(p, get(param, "reference"));
    return held && !type(held->object, "ParameterIn") && !type(held->object, "ParameterOut") &&
           !type(held->object, "ParameterLocal");
}
static bool only_id(const val *fields)
{
    return fields->as.record.count == 1 && get(fields, "id");
}
/* A packed node's slot that says nothing its node and prototype do not,
 * and the local of its own whose constant its line shows. */
static void imply_slots(projection *p, symbol *s)
{
    const val *b = behavior(s);
    static const char *const lists[] = {"pins", "pouts", "locals"};
    for (int k = 0; k < 3; k++)
        each(i, get(b, lists[k])) {
            symbol *slot = lookup(p, at(get(b, lists[k]), i));
            if (!slot || !slot->derived)
                continue;
            const val *f = slot->object->as.object.fields;
            if (!slot->member || !slot->chained)
                continue;
            if (only_id(f)) {
                slot->implied = true;
                continue;
            }
            symbol *c = k == 0 && f->as.record.count == 2 && get(f, "direct") &&
                                get(f, "direct")->as.record.count == 1
                            ? lookup(p, get(get(f, "direct"), "source"))
                            : NULL;
            if (c && c->member && c->chained && c->derived && c->constant_line &&
                only_id(c->object->as.object.fields)) {
                slot->implied = c->implied = true;
                c->value_of = slot;
            }
        }
}

bool nmf_indexed_lift_scripts(nmf_ast_t *ast, bool readable, const nmf_catalog_t *catalog,
                              const nmf_readable_kept_t *kept, const nmf_loop_ports_t *loops, nmf_buffer_t *out,
                              size_t *roots)
{
    *roots = 0;
    bool operations = false;
    struct imports imports = {nmf_arena_alloc(&ast->arena, nmf_setting_slot_count * sizeof(char *)), 0};
    if (!imports.names)
        return false;
    projection p = {.catalog = catalog, .arena = &ast->arena, .out = out, .readable = readable, .kept = kept,
                    .loops = loops,
                    .names = {.arena = &ast->arena, .same = nmf_set_same_text}, .operations = &operations,
                    .imports = &imports};
    root *doc = NULL;
    size_t n = 0;
    for (size_t i = 0; i < ast->root_count; i++)
        if (type(ast->roots[i], "Behavior"))
            n++;
    if (!n)
        return true;
    p.symbols = nmf_arena_alloc(p.arena, ast->root_count * sizeof(symbol));
    p.bindings = make(p.arena, NMF_VALUE_ARRAY, n);
    p.layouts = make(p.arena, NMF_VALUE_ARRAY, n);
    if (!p.symbols || !p.bindings || !p.layouts)
        return false;
    /* Names an earlier source gave behaviors come first, as it wrote them.
     * Reserve them before any is generated, so none is taken. A graph's
     * children are named again within it, where kept names also go first. */
    for (size_t i = 0; readable && kept && i < ast->root_count; i++) {
        nmf_text_t name = type(ast->roots[i], "Behavior") ? kept_behavior(&p, ast->roots[i]) : (nmf_text_t){0};
        if (name.size && !nmf_readable_reserve(&p.names, name))
            return false;
    }
    for (size_t i = 0; i < ast->root_count; i++) {
        root *r = ast->roots[i];
        if (r->kind == NMF_ROOT_DOCUMENT) {
            doc = r;
            p.messages = message_list(r->as.object.fields);
            p.attributes = manager_list(r->as.object.fields, ATTRIBUTE_MANAGER, "attributes");
            continue;
        }
        if (r->kind == NMF_ROOT_CLASS) continue;
        symbol *s = p.symbols + p.count;
        s->index = p.count++;
        s->object = r;
        if (type(r, "Behavior"))
        {
            nmf_text_t name = readable ? kept_behavior(&p, r) : (nmf_text_t){0};
            if (name.size) {
                s->kept = true;
                s->want = s->label = name;
            } else if (readable) {
                const val *nm = get(r->as.object.fields, "name");
                nmf_text_t text = is(nm, STRING) && nm->as.text.size ? nm->as.text : word("native");
                if (!name_behavior(&p, s, text, ""))
                    return false;
            } else
                s->label = label(p.arena, r, p.count, "");
        }
    }
    if (!doc || p.arena->failed)
        return false;
    qsort(p.symbols, p.count, sizeof(symbol), compare_symbols);
    for (size_t i = 0; i < p.count; i++)
        count_readers(&p, p.symbols[i].object->as.object.fields);
    for (size_t i = 0; i < p.count; i++) {
        const val *dest = get(p.symbols[i].object->as.object.fields, "destinations");
        each(j, dest)
        {
            symbol *s = lookup(&p, at(dest, j));
            if (s)
                s->written = true;
        }
    }
    /* Resolve generic Op names only after all parameter references and
     * authored behavior names are available. Keep the saved name in the binding. */
    for (size_t i = 0; readable && i < p.count; i++) {
        symbol *s = p.symbols + i;
        const val *name = get(s->object->as.object.fields, "name");
        if (!type(s->object, "Behavior") || !is(name, STRING) || !nmf_text_is(name->as.text, "Op"))
            continue;
        const val *b = behavior(s);
        signature sig;
        if (block_operation(catalog, get(b, "prototype"), b, project_fields, &p, &sig)) {
            const char *op = !sig.infix ? sig.op : *sig.infix == '+' ? "add" : "subtract";
            const val *output = project_fields(&p, at(get(b, "pouts"), 0));
            const val *dest = get(output, "destinations");
            const val *target = length(dest) == 1 ? get(project_fields(&p, at(dest, 0)), "name") : NULL;
            if (!strcmp(op, "Get Object By Name")) {
                symbol *out = lookup(&p, at(get(b, "pouts"), 0));
                const val *key = constant_lookup_name(&p, b);
                if (out && !out->written)
                    out->lookup_name = key;
                if (!is(target, STRING) || !target->as.text.size)
                    target = key;
            }
            if (!(!strncmp(op, "Get ", 4) && is(target, STRING) && target->as.text.size
                      ? name_behavior(&p, s, target->as.text, "get")
                      : name_behavior(&p, s, word(op), "")))
                return false;
        }
    }
    /* An Op keeps its operation's guid in two int locals. A node that names
     * the operation, by the name the host finds that guid by, leaves them
     * out. */
    for (size_t i = 0; readable && i < p.count; i++) {
        symbol *s = p.symbols + i;
        const val *b = type(s->object, "Behavior") ? behavior(s) : NULL, *locals = get(b, "locals");
        const val *proto = get(b, "prototype");
        symbol *keys[2] = {length(locals) >= 3 ? lookup(&p, at(locals, 1)) : NULL,
                           length(locals) >= 3 ? lookup(&p, at(locals, 2)) : NULL};
        nmf_prototype_info_t info;
        nmf_entry_t entry = 0;
        int32_t word_of[2];
        if (!guid_is(proto, "2d5d6d01-6a353eb0") || !keys[0] || !keys[1] || keys[0] == keys[1] ||
            !catalog->slot || !catalog->operation || !describe_entry(catalog, proto, &info, &entry))
            continue;
        bool keyed = true;
        for (size_t k = 0; k < 2 && keyed; k++) {
            nmf_slot_info_t slot = {0};
            keyed = type(keys[k]->object, "ParameterLocal") &&
                    local_integer(keys[k]->object->as.object.fields, &word_of[k]) &&
                    !catalog->slot(catalog->user, entry, NMF_SLOT_LOCAL, k + 1, &slot) &&
                    matches_slot(keys[k]->object, &slot);
        }
        nmf_guid_t guid = {(uint32_t)word_of[0], (uint32_t)word_of[1]}, found;
        size_t functions;
        const char *name = keyed ? catalog->operation(catalog->user, guid, &functions) : NULL;
        if (!name || !*name || !operation_named(catalog, name, &found) || !nmf_guid_equal(found, guid))
            continue;
        s->op_name = name;
        keys[0]->op_key = keys[1]->op_key = true;
    }
    for (size_t i = 0; readable && i < p.count; ++i) {
        symbol *s = p.symbols + i;
        if (!type(s->object, "Behavior"))
            continue;
        const val *name = get(s->object->as.object.fields, "name");
        const val *b = behavior(s), *proto = get(b, "prototype");
        if (!is(name, STRING))
            continue;
        bool show = nmf_text_is(name->as.text, "Show") && guid_is(proto, "a85a213a-ef78d52a");
        bool hide = nmf_text_is(name->as.text, "Hide") && guid_is(proto, "31d97d82-78d54d98");
        if (show || hide) {
            const val *target = visibility_target(&p, get(b, "target"));
            if (is(target, STRING) && target->as.text.size &&
                !name_behavior(&p, s, target->as.text, show ? "show" : "hide"))
                return false;
            continue;
        }
        /* Any other node the file calls by its block's name is named after
         * what it is given, after a verb for blocks met often. */
        nmf_prototype_info_t info;
        if (s->kept || guid_is(proto, "2d5d6d01-6a353eb0") || !describe_entry(catalog, proto, &info, NULL) ||
            !info.name || !nmf_text_is(name->as.text, info.name))
            continue;
        nmf_text_t told = subject(&p, b);
        const char *prefix = verb(info.name);
        if (told.size && !name_behavior(&p, s, told, prefix ? prefix : info.name))
            return false;
    }
    for (size_t i = 0; readable && i < p.count; i++) {
        symbol *c = type(p.symbols[i].object, "ParameterIn")
                        ? lookup(&p, get(get(p.symbols[i].object->as.object.fields, "direct"), "source"))
                        : NULL;
        if (c && type(c->object, "ParameterOut"))
            c->named_read = true;
    }
    for (size_t i = 0; i < ast->root_count; i++) {
        const val *scripts = ast->roots[i]->kind == NMF_ROOT_OBJECT
                                 ? get(ast->roots[i]->as.object.fields, "scripts") : NULL;
        each(j, scripts) {
            symbol *script = lookup(&p, at(scripts, j));
            if (script)
                script->script = true;
        }
    }
    for (size_t i = 0; i < ast->root_count; i++) {
        root *r = ast->roots[i];
        if (r->kind != NMF_ROOT_OBJECT) continue;
        const val *scripts = get(r->as.object.fields, "scripts");
        each(j, scripts)
        {
            if (!project(&p, lookup(&p, at(scripts, j)), r->name.text.data, 0))
                return false;
            (*roots)++;
            nmf_printf(out, "\n");
        }
    }
    /* An object of the scene that names a script's own behavior names the
     * script; the records of the scripts' graphs stay as they are. */
    each(i, p.bindings)
    {
        const val *instance = get(at(p.bindings, i), "instance");
        symbol *owner = lookup(&p, get(at(p.bindings, i), "symbol"));
        bool graph_owner = owner && !get(behavior(owner), "prototype");
        if (owner && !owner->script && is(instance, REF) && !lookup(&p, instance))
            owner->beh_path = instance->as.text;
        for (int lane = 0; is(instance, REF) && lane < 2; lane++) {
            const val *list = get(at(p.bindings, i), lane ? "outputs" : "inputs");
            each(j, list)
            {
                symbol *s = lookup(&p, get(at(list, j), "symbol"));
                const val *name = get(at(list, j), "name");
                nmf_text_t port_name = {0};
                if (graph_owner && s && s->label.size)
                    port_name = s->label;
                else if (is(name, STRING))
                    port_name = name->as.text;
                if (!s || !port_name.size || memchr(port_name.data, 0, port_name.size))
                    continue;
                size_t matches = 0;
                each(k, list) {
                    symbol *other = lookup(&p, get(at(list, k), "symbol"));
                    const val *on = get(at(list, k), "name");
                    nmf_text_t other_name = graph_owner && other && other->label.size ? other->label
                                            : is(on, STRING)                          ? on->as.text
                                                                                      : (nmf_text_t){0};
                    matches += nmf_text_equal(other_name, port_name);
                }
                if (matches != 1)
                    continue;
                nmf_ast_ref_port_t *pulse = nmf_arena_alloc(p.arena, sizeof(*pulse));
                if (!pulse)
                    continue;
                *pulse = (nmf_ast_ref_port_t){port_name, lane == 1};
                s->pulse = pulse;
                s->pulse_path = instance->as.text;
            }
        }
    }
    for (size_t i = 0; readable && i < p.count; i++) {
        symbol *c = type(p.symbols[i].object, "ParameterIn")
                        ? lookup(&p, get(get(p.symbols[i].object->as.object.fields, "direct"), "source"))
                        : NULL;
        if (c)
            c->pin_readers++;
    }
    for (size_t i = 0; i < p.count; i++)
        if (type(p.symbols[i].object, "Behavior"))
            each(j, get(behavior(p.symbols + i), "pouts")) {
                symbol *output = lookup(&p, at(get(behavior(p.symbols + i), "pouts"), j));
                if (output)
                    output->output_of = true;
            }
    /* Pack native nodes, judged by what was saved, before links are shown. */
    for (size_t i = 0; readable && i < p.count; i++) {
        symbol *s = p.symbols + i;
        if (s->record && type(s->object, "Behavior") && get(behavior(s), "prototype") && !pack_node(&p, s))
            return false;
    }
    for (size_t i = 0; i < p.count; i++) {
        symbol *c = p.symbols + i;
        if (c->member && c->folded && c->readers == 1 && type(c->object, "ParameterLocal"))
            c->constant_line = constant_reads_alone(&p, c);
    }
    for (size_t i = 0; i < p.count; i++) {
        symbol *s = p.symbols + i;
        if (!s->used &&
            (type(s->object, "Behavior") || type(s->object, "BehaviorLink") || type(s->object, "BehaviorIO")))
            return false;
        if (s->linked || s->routed) {
            val *f = (val *)s->object->as.object.fields;
            val *fields;
            const char *link = get(f, "direct") ? "direct" : "shared";
            const val *gone = s->linked ? get(get(f, link), "source") : get(f, "destinations");
            const val *own = is(gone, REF) ? gone : length(gone) == 1 && is(at(gone, 0), REF) ? at(gone, 0) : NULL;
            if (own)
                s->link_hint = own;
            /* An output with a generic name, such as an operation's
             * result, is named after the first pin shown reading it. */
            symbol *from = s->linked && is(gone, REF) ? lookup(&p, gone) : NULL;
            const val *saved = from ? get(from->object->as.object.fields, "name") : NULL;
            if (from && !from->link_hint && type(from->object, "ParameterOut") && is(saved, STRING) &&
                nmf_readable_generic_port(saved->as.text))
                from->link_hint = ref(p.arena, s->object->name.text);
            if (s->linked) {
                val *direct = replaced(p.arena, get(f, link), "source", NULL, NULL);
                fields = direct ? replaced(p.arena, f, link, direct, NULL) : NULL;
            } else
                fields = replaced(p.arena, f, "destinations", NULL, NULL);
            if (!fields)
                return false;
            s->object->as.object.fields = fields;
            s->edited = true;
        }
        if (s->declared) {
            /* Restoring takes the type, and the value or source, from the
             * declaration, and an output's destinations; the record keeps
             * only the padding the value was saved with. */
            const val *padding = get(get(s->object->as.object.fields, "parameter"), "padding");
            val *kept = NULL;
            if (padding && !type(s->object, "ParameterIn")) {
                kept = make(p.arena, NMF_VALUE_RECORD, 1);
                if (!kept)
                    return false;
                put(kept, "padding", padding);
            }
            val *f = replaced(p.arena, s->object->as.object.fields,
                              type(s->object, "ParameterIn") ? "direct" : "parameter", kept, NULL);
            if (f && type(s->object, "ParameterIn"))
                f = replaced(p.arena, f, "shared", NULL, NULL);
            if (f && get(f, "self"))
                f = replaced(p.arena, f, "self", NULL, NULL);
            if (f && type(s->object, "ParameterOut"))
                f = replaced(p.arena, f, "destinations", NULL, NULL);
            if (!f)
                return false;
            s->object->as.object.fields = f;
            s->edited = true;
        }
        if (s->disabled_shown) {
            val *f = replaced(p.arena, s->object->as.object.fields, "disabled", NULL, NULL);
            if (!f)
                return false;
            s->object->as.object.fields = f;
            s->edited = true;
        }
        if (s->folded || (s->line_value && !s->derived && type(s->object, "ParameterOut"))) {
            val *f = (val *)s->object->as.object.fields;
            const val *old = get(f, "parameter");
            /* The pin's line gives the value: a constant, an object, or a
             * message's manager and index. */
            val *param = copy_except(p.arena, old,
                                     (const char *[]){"value", "reference", "manager", "index", "state", NULL}, 1);
            /* A string saved in a larger buffer of NULs keeps its size. */
            const val *text = get(old, "value");
            if (param && is(text, STRING) && c_string(text) < text->as.text.size) {
                val *size = number(p.arena, text->as.text.size);
                if (!size)
                    return false;
                put(param, "text_size", size);
            }
            val *fields = param ? replaced(p.arena, f, "parameter", param, NULL) : NULL;
            if (!fields)
                return false;
            s->object->as.object.fields = fields;
            s->edited = true;
        }
        if (s->derived) {
            /* Restoring takes the name and type from the prototype's slot. */
            val *f = (val *)s->object->as.object.fields;
            const char *key = value_field(s->object);
            s->display = get(f, "name")->as.text;
            val *v = replaced(p.arena, get(f, key), "type", NULL, NULL);
            /* A shared pin keeps the record that says it shares. */
            if (v && !v->as.record.count && !strcmp(key, "shared")) {
                s->derived = false;
                continue;
            }
            /* An output or a local holding its prototype's default leaves
             * the value out; one that holds no value then says so. */
            bool empty = false;
            uint8_t want[64], have[64];
            size_t size = v && s->defaulted && !s->op_key
                              ? default_bytes(p.catalog, s->slot_type, s->slot_default, want)
                              : 0;
            const val *x = get(v, "value");
            if (s->line_value && v && type(s->object, "ParameterOut")) {
                const val *text = get(v, "value");
                v = copy_except(p.arena, v, (const char *[]){"value", "reference", "manager", "index", "state", NULL}, 1);
                if (v && is(text, STRING) && c_string(text) < text->as.text.size) {
                    val *size = number(p.arena, text->as.text.size);
                    if (!size)
                        return false;
                    put(v, "text_size", size);
                }
            }
            else if (s->line_value && v)
                /* Its line gives the value; bytes saved after it stay. */
                v = copy_except(p.arena, v, (const char *[]){"value", "reference", "manager", "index", "state", NULL},
                                0);
            else if (s->op_key && v && v->as.record.count == 1 && x)
                v = make(p.arena, NMF_VALUE_RECORD, 0);
            else if (size && v->as.record.count == 1 && x && record_bytes(s->slot_type, x, have) == size &&
                     !memcmp(want, have, size))
                v = make(p.arena, NMF_VALUE_RECORD, 0);
            else
                empty = size && !v->as.record.count;
            val *fields = v ? replaced(p.arena, f, key, v->as.record.count || empty ? v : NULL, NULL) : NULL;
            fields = fields ? replaced(p.arena, fields, "name", NULL, NULL) : NULL;
            if (!fields)
                return false;
            s->object->as.object.fields = fields;
            s->edited = true;
        }
    }
    for (size_t i = 0; i < p.count; i++) {
        symbol *s = p.symbols + i;
        if (!s->packed)
            continue;
        imply_slots(&p, s);
        /* The node's records take their places and file IDs from it. */
        drop(s->record, "index");
        for (int k = 0; k < 2; k++)
            each(j, get(s->record, lane(k))) {
                symbol *io = lookup(&p, get(at(get(s->record, lane(k)), j), "symbol"));
                if (!io || !io->member)
                    continue;
                drop((val *)at(get(s->record, lane(k)), j), "index");
                drop((val *)at(get(s->record, lane(k)), j), "id");
            }
    }
    /* A reference to what a script builds names it by the script, once the
     * slots have taken the values they show; an object that now names one is
     * written anew. */
    for (size_t i = 0; i < ast->root_count; i++)
        if (outside_behaviors(ast->roots[i]) && name_scripts(&p, (val *)ast->roots[i]->as.object.fields)) {
            symbol match = {.object = ast->roots[i]};
            symbol *s = bsearch(&match, p.symbols, p.count, sizeof(symbol), compare_symbols);
            if (s)
                s->edited = true;
        }
    /* The objects' saved order, so a source may group their declarations. */
    val *order = make(p.arena, NMF_VALUE_ARRAY, ast->root_count);
    if (!order)
        return false;
    for (size_t i = 0; i < ast->root_count; i++) {
        root *r = ast->roots[i];
        symbol match = {.object = r};
        const symbol *current =
            r == doc ? NULL : bsearch(&match, p.symbols, p.count, sizeof(symbol), compare_symbols);
        if (current && current->run_head)
            push(order, (val *)current->run_head);
        if (r == doc || type(r, "Behavior") || type(r, "BehaviorLink") || type(r, "BehaviorIO"))
            continue;
        if (r->kind == NMF_ROOT_OBJECT && !(current && current->member))
            push(order, ref(p.arena, r->name.text));
        val *scripts = (val *)get(r->as.object.fields, "scripts");
        /* The readable pass names a slot with a generic name after the
         * parameter its node now shows it linked to. */
        if (readable && current && current->implied)
            nmf_printf(out, NMF_READABLE_IMPLIED_HINT "\n");
        if (readable && current && current->value_of)
            nmf_printf(out, NMF_READABLE_VALUE_HINT "%.*s\n", (int)current->value_of->object->name.text.size,
                       current->value_of->object->name.text.data);
        if (readable && current && current->derived) {
            nmf_printf(out, NMF_READABLE_DISPLAY_HINT);
            nmf_literal_write_string(out, current->display);
            nmf_printf(out, "\n");
        }
        if (readable && current && current->link_hint) {
            nmf_printf(out, NMF_READABLE_NAME_HINT);
            nmf_literal_write_name(out, current->link_hint->as.text);
            nmf_printf(out, "\n");
        }
        if (length(scripts) || (current && current->edited)) {
            if (scripts)
                scripts->as.array.count = 0;
            nmf_ast_write_root(out, r);
        } else
            nmf_append(out, ast->source.text + r->span.begin, r->span.end - r->span.begin);
        nmf_printf(out, "\n\n");
    }
    val *body = copy_except(p.arena, doc->as.object.fields, (const char *[]){NULL}, 3);
    if (!body)
        return false;
    put(body, "script_bindings", p.bindings);
    put(body, "object_order", order);
    if (length(p.layouts))
        put(body, "layout", p.layouts);
    doc->as.object.fields = body;
    nmf_ast_write_root(out, doc);
    nmf_printf(out, "\n");
    if ((operations || imports.count) && !out->failed) {
        nmf_buffer_t text = {0};
        if (operations)
            nmf_printf(&text, "import operations as " OPERATIONS_ALIAS ";\n");
        for (size_t k = 0; k < imports.count; k++)
            nmf_printf(&text, "import %s as %s;\n", imports.names[k], imports.names[k]);
        nmf_printf(&text, "\n");
        nmf_append(&text, out->data, out->size);
        if (text.failed) {
            free(text.data);
            return false;
        }
        free(out->data);
        *out = text;
    }
    return !out->failed;
}

/* Reconstruct typed declarations before running the indexed document checker and
 * writer. Never interpret an identifier's spelling as a file index. */
typedef struct {
    const val *data;
    nmf_text_t name;
    bool used;
} binding;
typedef struct {
    nmf_static_t *st;
    const nmf_ast_t *source;
    const nmf_ast_t *entry; /* The source as written, with its imports. */
    nmf_arena_t *arena;
    root **objects, **scripts;
    bool *constants;
    size_t script_count;
    root *document;
    const val **retired;
    size_t retired_count;
    size_t count;
    binding *bindings;
    size_t size;
    nmf_text_t scope; /* The path of the graph being restored. */
    /* A packed native node's records, placed where object_order names it. */
    nmf_set_t packed;
    size_t root_capacity;
    nmf_entry_t node; /* The prototype of the native node being restored. */
    nmf_ast_items_t node_body; /* Its with lines, for the slots it leaves out. */
} lowering;
typedef struct {
    nmf_text_t symbol;
    root *object;
    const val *binding; /* For the node itself. */
} packed_record;
static int compare_bindings(const void *a, const void *b)
{
    nmf_text_t x = ((const binding *)a)->name, y = ((const binding *)b)->name;
    int order = memcmp(x.data, y.data, x.size < y.size ? x.size : y.size);
    return order ? order : (x.size > y.size) - (x.size < y.size);
}
static binding *find(lowering *l, nmf_text_t name)
{
    binding key = {.name = name};
    return bsearch(&key, l->bindings, l->size, sizeof(binding), compare_bindings);
}
/* A child of the graph being restored, bound by its path. */
static binding *find_child(lowering *l, nmf_text_t name)
{
    nmf_text_t path = nmf_ref_join(l->arena, l->scope, name);
    return path.data ? find(l, path) : NULL;
}
static nmf_ast_items_t saved_pulses(lowering *l, nmf_text_t name, const val *proto, nmf_ast_items_t body);
static bool reject(lowering *l, nmf_span_t span, const char *why)
{
    if (!l->st->failed)
        nmf_static_fail(l->st, span, "Invalid v%u script: %s",
                        (unsigned)get(l->document->as.object.fields, "format")->as.unsigned_integer, why);
    return false;
}
static const val *install(lowering *l, const val *id, const char *cls, val *fields)
{
    const val *symbol = get(id, "symbol"), *index = get(id, "index");
    /* A packed binding saves no positions: its node's records go together. */
    bool packed = !index;
    if ((!packed && !get(id, "id")) || !get(id, "name") || !is(symbol, REF) ||
        (!packed && (!is(index, UNSIGNED) || index->as.unsigned_integer >= l->count ||
                     l->objects[index->as.unsigned_integer])) ||
        !fields || l->arena->failed)
        return NULL;
    root *r = nmf_static_alloc(l->st, sizeof(*r));
    if (!r)
        return NULL;
    r->kind = NMF_ROOT_OBJECT;
    r->span = id->span;
    r->name.text = symbol->as.text;
    r->as.object.type.name.text = word(cls);
    r->as.object.fields = fields;
    if (packed) {
        packed_record *e = nmf_static_alloc(l->st, sizeof(*e));
        if (!e)
            return NULL;
        *e = (packed_record){symbol->as.text, r, strcmp(cls, "Behavior") ? NULL : id};
        if (nmf_set_add(&l->packed, nmf_hash_text(e->symbol), e) != e)
            return NULL;
    } else
        l->objects[index->as.unsigned_integer] = r;
    return symbol;
}
static val *fields(lowering *l, const val *id)
{
    val *v = make(l->arena, NMF_VALUE_RECORD, 5);
    put(v, "id", get(id, "id"));
    put(v, "name", get(id, "name"));
    return v;
}
static const nmf_ast_name_t *item_name(const item *x)
{
    return x->kind == NMF_ITEM_CONNECT ? &x->as.connect.name : nmf_ast_item_name(x);
}
/* Quoted pulse names are string literals in the syntax tree. Resolve them
 * against the declared lane, not the saved display name. In particular,
 * "0" is a name even when 0 is a valid ordinal. */
/* The next of a behavior's pulses, as its binding saved it. */
static bool restore_pulse(lowering *l, const val *id, val *ports, int k, bool active)
{
    const val *list = get(id, lane(k));
    if (length(ports) >= length(list))
        return false;
    const val *p = at(list, length(ports));
    val *v = fields(l, p);
    /* A readable binding leaves out a pulse's usual flags; its source says
     * whether it was active. */
    if (active && get(p, "flags"))
        return false;
    const val *bits = get(p, "flags") ? get(p, "flags") : number(l->arena, (k ? 2 : 1) | (active ? 0x100 : 0));
    put(v, "flags", bits);
    /* A packed node's pulse saves its place only when it is not with it. */
    bool placed = get(p, "index") != NULL;
    if (!is(p, RECORD) || p->as.record.count != (placed ? 4u : 2u) + !!get(p, "flags") ||
        !get(p, "id") != !placed || (!placed && get(id, "index")) || !is(bits, UNSIGNED) ||
        (bits->as.unsigned_integer & 3) != (k ? 2u : 1u) || !install(l, p, "BehaviorIO", v))
        return false;
    push(ports, (val *)get(p, "symbol"));
    return true;
}
/* Whether an exact native node body declares its pulses in a lane. */
static bool declares_pulses(nmf_ast_items_t items, bool output)
{
    for (size_t i = 0; i < items.count; i++)
        if (items.data[i]->kind == NMF_ITEM_PORT && items.data[i]->as.port.pulse &&
            items.data[i]->as.port.lane == (output ? NMF_PORT_OUT : NMF_PORT_IN))
            return true;
    return false;
}
/* A native node that declares no pulses names each by the name it saved,
 * which must name only that pulse in its lane. */
static const val *implied_pulse(const val *id, bool output, nmf_text_t name)
{
    const val *match = NULL;
    const val *ports = get(id, lane(output));
    each(i, ports)
    {
        const val *saved = get(at(ports, i), "name");
        if (!is(saved, STRING) || !nmf_text_equal(saved->as.text, name))
            continue;
        if (match)
            return NULL;
        match = get(at(ports, i), "symbol");
    }
    return match;
}
static const val *named_pulse(const val *id, nmf_ast_items_t items, bool output,
                              const nmf_ast_expr_t *e, bool native)
{
    nmf_text_t name;
    if (e && e->kind == NMF_EXPR_PATH && !e->as.path.base && !e->as.path.count)
        name = e->as.path.name.text;
    else if (!nmf_static_string(e, &name))
        return NULL;
    /* A bound native node's pulses go by the names its binding saved; its
     * with only restates them. */
    if (native)
        return implied_pulse(id, output, name);
    const val *ports = get(id, lane(output));
    const val *match = NULL;
    size_t ordinal = 0;
    for (size_t i = 0; i < items.count; i++) {
        const item *port = items.data[i];
        if (port->kind != NMF_ITEM_PORT || port->as.port.lane != (output ? NMF_PORT_OUT : NMF_PORT_IN))
            continue;
        if (nmf_text_equal(port->as.port.name.text, name)) {
            if (match || ordinal >= length(ports))
                return NULL;
            match = get(at(ports, ordinal), "symbol");
        }
        ordinal++;
    }
    return match;
}

static const val *resolve(lowering *l, const val *id, nmf_ast_items_t items, const nmf_ast_expr_t *e,
                          bool dest)
{
    if (!e || e->kind != NMF_EXPR_PATH || !e->as.path.count)
        return id ? named_pulse(id, items, dest, e, false) : NULL;
    if (e->as.path.base || e->as.path.count != 1)
        return NULL;
    const nmf_ast_postfix_t *p = e->as.path.postfix;
    if (p->kind != NMF_POSTFIX_PORT || !nmf_text_is(p->as.port.lane.text, dest ? "in" : "out"))
        return NULL;
    /* A destination on a child is an input, on the containing graph an output. */
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        if ((x->kind != NMF_ITEM_NODE && x->kind != NMF_ITEM_GRAPH) ||
            !nmf_text_equal(item_name(x)->text, e->as.path.name.text))
            continue;
        binding *child = find_child(l, e->as.path.name.text);
        if (!child)
            return NULL;
        const nmf_ast_expr_t *idx = p->as.port.index;
        /* As anywhere, a bare word in brackets is a constant, and a lifted
         * source declares none: a pulse is named in quotes. */
        if (idx && idx->kind == NMF_EXPR_PATH && !idx->as.path.base && !idx->as.path.count) {
            reject(l, idx->span, "a bare word in brackets is a constant; name a pulse in quotes");
            return NULL;
        }
        if (idx && idx->kind == NMF_EXPR_VALUE && is(idx->as.value, UNSIGNED)) {
            uint64_t j = idx->as.value->as.unsigned_integer;
            const val *ports = get(child->data, lane(!dest));
            return j < length(ports) ? get(at(ports, j), "symbol") : NULL;
        }
        nmf_ast_items_t body = x->kind == NMF_ITEM_NODE ? x->as.node.body : x->as.graph.items;
        return named_pulse(child->data, body, !dest, idx, x->kind == NMF_ITEM_NODE);
    }
    return NULL;
}
static bool bind_edge(lowering *l, const val *id, val *routes, const val *src, const val *dst,
                      const val *delays, nmf_span_t site)
{
    const val *ids = get(id, "routes");
    if (length(routes) >= length(ids))
        return reject(l, site, "no route binding for emission");
    const val *edge = at(ids, length(routes));
    int current = 0, initial = 0;
    /* A loop's mark is the source's; the file keeps no such thing. */
    if (delays &&
        (!is(delays, RECORD) || delays->as.record.count != 2u + !!get(delays, "loops") ||
         !delay(get(delays, "current_delay"), &current) || !delay(get(delays, "initial_delay"), &initial)))
        return reject(l, delays->span, "expected current_delay and initial_delay");
    val *c = make(l->arena, NMF_VALUE_RECORD, 4);
    put(c, "current_delay", number(l->arena, (uint16_t)current));
    put(c, "initial_delay", number(l->arena, (uint16_t)initial));
    put(c, "from", src);
    put(c, "to", dst);
    val *v = fields(l, edge);
    put(v, "connection", c);
    const val *order = get(edge, "order");
    size_t index = length(routes);
    if (order) {
        if (!is(order, UNSIGNED) || order->as.unsigned_integer >= length(ids))
            return reject(l, edge->span, "route order out of range");
        index = (size_t)order->as.unsigned_integer;
    }
    if (!is(edge, RECORD) || edge->as.record.count != 4u + !!order + !!get(edge, "width") ||
        at(routes, index) || !install(l, edge, "BehaviorLink", v))
        return reject(l, edge->span, "invalid or duplicate route binding");
    at(routes, index) = (val *)get(edge, "symbol");
    routes->as.array.count++;
    return true;
}

static bool connect(lowering *l, const val *id, nmf_ast_items_t items, val *routes,
                    const nmf_ast_expr_t *from, const nmf_ast_expr_t *to, const val *delays)
{
    const val *src = resolve(l, id, items, from, false), *dst = resolve(l, id, items, to, true);
    if (!src || !dst)
        return reject(l, !src ? from->span : to->span, "unknown pulse, wrong direction or port out of range");
    return bind_edge(l, id, routes, src, dst, delays, to->span);
}
/* A parameter a script names: as declared in the innermost graph around
 * it, under the graph's path, then as named in the document. */
static size_t scoped_index(lowering *l, nmf_text_t name)
{
    for (nmf_text_t s = l->scope; s.size; s = nmf_ref_parent(s)) {
        /* A graph's local parameter is declared as one dotted object
         * symbol. Flatten only at this explicit naming boundary. */
        nmf_text_t path = nmf_path_join(l->arena, s, name);
        for (size_t j = 0; path.data && j < s.size; ++j)
            if (!path.data[j])
                ((char *)path.data)[j] = '.';
        size_t k = path.data ? nmf_doc_index(l->source, path) : SIZE_MAX;
        if (k != SIZE_MAX || !path.data)
            return k;
    }
    return nmf_doc_index(l->source, name);
}
/* A parameter's name as written: `name`, or a qualified path to another
 * graph's, `graph.name` or `script.graph.name`; empty for anything else. */
static nmf_text_t written_path(lowering *l, const nmf_ast_expr_t *e)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base)
        return (nmf_text_t){0};
    nmf_text_t text = e->as.path.name.text;
    for (size_t i = 0; i < e->as.path.count; i++) {
        if (e->as.path.postfix[i].kind != NMF_POSTFIX_MEMBER)
            return (nmf_text_t){0};
        text = nmf_path_join(l->arena, text, e->as.path.postfix[i].as.member.text);
        if (!text.data)
            return (nmf_text_t){0};
    }
    return text;
}
/* The parameter a written path names, as scoped_index finds it. */
static size_t path_index(lowering *l, const nmf_ast_expr_t *e)
{
    nmf_text_t text = written_path(l, e);
    return text.size ? scoped_index(l, text) : SIZE_MAX;
}
static nmf_text_t scoped_name(lowering *l, nmf_text_t name)
{
    size_t k = scoped_index(l, name);
    return k == SIZE_MAX ? name : l->source->roots[k]->name.text;
}
static const val *source_fields(void *ctx, const val *v)
{
    lowering *l = ctx;
    if (!is(v, REF))
        return NULL;
    size_t i = nmf_doc_index(l->source, v->as.text);
    if (i == SIZE_MAX || l->source->roots[i]->kind != NMF_ROOT_OBJECT)
        return NULL;
    return l->source->roots[i]->as.object.fields;
}
static const val *node_prototype(lowering *l, const item *x)
{
    if (x->as.node.prototype_guid)
        return x->as.node.prototype_guid;
    nmf_ast_type_name_t t = x->as.node.type;
    const nmf_catalog_t *c = l->st->native_catalog;
    /* A block named through the native catalog, or a library the source
     * imports, which declares the same prototype. */
    bool qualified = t.count == 2 && nmf_text_is(t.segments[0].text, "virtools");
    for (size_t i = 0; t.count == 2 && !qualified && l->entry && i < l->entry->root_count; i++) {
        const root *r = l->entry->roots[i];
        qualified = r->kind == NMF_ROOT_IMPORT && r->as.import.library &&
                    nmf_text_equal(r->name.text, t.segments[0].text);
    }
    if ((t.count != 1 && !qualified) || !c || !c->find || !c->describe)
        return NULL;
    nmf_entry_t entry = c->find(c->user, t.segments[t.count - 1].text.data);
    nmf_prototype_info_t info = {0};
    if (!entry || c->describe(c->user, entry, &info))
        return NULL;
    char guid[18];
    snprintf(guid, sizeof(guid), "%08x-%08x", info.guid.d1, info.guid.d2);
    val *result = make(l->arena, NMF_VALUE_GUID, 0);
    if (result)
        result->as.text = nmf_arena_text(l->arena, guid, 17);
    return result;
}
/* saved_item classifies handlers before restoration, without a binding
 * lookup. Resolve the selector against the actual node only in restoration. */
static nmf_text_t bound_pin(lowering *l, const nmf_ast_expr_t *e, unsigned index, size_t *position)
{
    nmf_text_t none = {0};
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 1)
        return none;
    const nmf_ast_postfix_t *s = e->as.path.postfix;
    if (s->kind != NMF_POSTFIX_PORT || !nmf_text_is(s->as.port.lane.text, "pin"))
        return none;
    const nmf_ast_expr_t *i = s->as.port.index;
    nmf_text_t node = e->as.path.name.text, name;
    if (i && i->kind == NMF_EXPR_VALUE && is(i->as.value, UNSIGNED)) {
        if (position && i->as.value->as.unsigned_integer <= SIZE_MAX) {
            *position = (size_t)i->as.value->as.unsigned_integer;
            return node;
        }
        return i->as.value->as.unsigned_integer == index ? node : none;
    }
    if (!nmf_static_string(i, &name))
        return none;
    if (!l)
        return node;
    binding *entry = find_child(l, node);
    if (!entry)
        return none;
    const val *pins = get(get(entry->data, "settings"), "pins");
    pin_match match = match_pin(pins, source_fields, l, name, index, position);
    if (match == PIN_UNIQUE)
        return node;
    reject(l, i->span, match == PIN_AMBIGUOUS ? "ambiguous native pin name, use its numeric index"
                       : match == PIN_WRONG_POSITION ? "native pin does not match the expected operand"
                                                     : "unknown or empty native pin name");
    return none;
}

static nmf_text_t condition_pin(lowering *l, const nmf_ast_expr_t *e, unsigned index)
{
    return bound_pin(l, e, index, NULL);
}

/* A bound handler's source is either one I/O symbol or an ordered
 * list of symbols sharing a native input. Branches always resume at
 * the corresponding output, never by reevaluating the parent event. */
typedef struct {
    lowering *l;
    const val *id;
    nmf_ast_items_t items;
    val *routes;
} dispatch;
static bool activate(dispatch *d, const val *src, const val *dst, nmf_span_t span)
{
    if (!is(dst, REF))
        return reject(d->l, span, "invalid action destination");
    if (is(src, REF))
        return bind_edge(d->l, d->id, d->routes, src, dst, NULL, span);
    if (!length(src))
        return reject(d->l, span, "invalid action source");
    each(i, src) if (!bind_edge(d->l, d->id, d->routes, at(src, i), dst, NULL, span)) return false;
    return true;
}
static const item *child_node(nmf_ast_items_t items, nmf_text_t name)
{
    for (size_t i = 0; i < items.count; i++)
        if (items.data[i]->kind == NMF_ITEM_NODE && nmf_text_equal(items.data[i]->as.node.name.text, name))
            return items.data[i];
    return NULL;
}
typedef struct {
    nmf_text_t node, callee;
    const char *infix;
    size_t arity, pin;
} calculation;
/* `O.Name(...)`: a parameter operation called through `import operations
 * as O`. Without a source, any alias is taken. */
static bool native_call(const nmf_ast_t *source, const nmf_ast_expr_t *e)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 2 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_MEMBER || e->as.path.postfix[1].kind != NMF_POSTFIX_CALL)
        return false;
    for (size_t i = 0; source && i < source->root_count; i++) {
        const root *r = source->roots[i];
        if (r->kind == NMF_ROOT_IMPORT && r->as.import.library && nmf_text_is(r->as.import.path, "operations") &&
            nmf_text_equal(r->name.text, e->as.path.name.text))
            return true;
    }
    return !source;
}
static nmf_text_t native_callee(const nmf_ast_expr_t *e)
{
    return e->as.path.postfix[0].as.member.text;
}
static calculation computation(lowering *l, const nmf_ast_expr_t *e)
{
    calculation c = {0};
    const nmf_ast_expr_t *left = e, *right = NULL;
    if (e->kind == NMF_EXPR_BINARY) {
        c.infix = e->as.binary.op;
        left = e->as.binary.left;
        right = e->as.binary.right;
    } else if (native_call(l ? l->entry : NULL, e)) {
        nmf_ast_arguments_t args = e->as.path.postfix[e->as.path.count - 1].as.call;
        if (!args.count || args.count > 2 || args.items[0].key || (args.count == 2 && args.items[1].key))
            return c;
        c.callee = native_callee(e);
        left = args.items[0].value;
        if (args.count == 2)
            right = args.items[1].value;
    }
    c.node = c.callee.size || c.infix ? condition_pin(l, left, 0) : bound_pin(l, left, 0, &c.pin);
    if (right && !nmf_text_equal(c.node, condition_pin(l, right, 1)))
        return (calculation){0};
    c.arity = right ? 2 : 1;
    return c;
}
/* The child node and pin `via node` or `via node.in[k]` names: an
 * Identity's one pin, or a selector's pin for that input. */
static bool via_pin(lowering *l, nmf_ast_items_t items, const nmf_ast_expr_t *via, const item **node, size_t *pin)
{
    *node = NULL;
    if (!via || via->kind != NMF_EXPR_PATH || via->as.path.base)
        return false;
    *node = child_node(items, via->as.path.name.text);
    binding *child = *node ? find_child(l, via->as.path.name.text) : NULL;
    const val *ins = child ? get(child->data, "inputs") : NULL;
    if (!child)
        return false;
    if (!via->as.path.count) {
        *pin = 0;
        return length(ins) == 1;
    }
    const val *in = resolve(l, NULL, items, via, true);
    each(k, ins) if (in && same_ref(get(at(ins, k), "symbol"), in)) {
        *pin = k;
        return true;
    }
    return false;
}
static bool restore_assignment(dispatch *d, const val *src, const nmf_ast_stmt_t *stmt)
{
    lowering *l = d->l;
    calculation c = computation(l, stmt->as.assign.value);
    if (!c.node.size || stmt->as.assign.compound)
        return reject(l, stmt->span, "expected a native assignment");
    /* `let` names the node's output; without it the statement writes. */
    size_t written = nmf_doc_index(l->source, scoped_name(l, stmt->as.assign.name.text));
    if (written != SIZE_MAX && type(l->source->roots[written], "ParameterOut") != stmt->as.assign.declares)
        return reject(l, stmt->as.assign.name.span,
                      stmt->as.assign.declares ? "let names the node's output, not a parameter declared elsewhere"
                                               : "the name is the node's output, which let gives it");
    const item *node = child_node(d->items, c.node);
    binding *entry = find_child(l, c.node);
    const val *data = entry ? entry->data : NULL, *settings = get(data, "settings");
    const val *ins = get(data, "inputs"), *outs = get(settings, "pouts"), *pins = get(settings, "pins");
    if (!node || !length(ins) || length(outs) != 1 || !is(at(outs, 0), REF))
        return reject(l, stmt->span, "expected a single activation input and result");
    const val *proto = node_prototype(l, node), *to = get(at(ins, 0), "symbol");
    nmf_text_t dest = scoped_name(l, stmt->as.assign.name.text);
    if (!c.infix && !c.callee.size && selector(proto, settings, length(ins), source_fields, l)) {
        if (c.pin >= length(ins) || !nmf_text_equal(at(outs, 0)->as.text, dest))
            return reject(l, stmt->span, "selector input or result does not match the bound node");
        return activate(d, src, get(at(ins, c.pin), "symbol"), stmt->span);
    }
    if (length(ins) != 1 || c.pin)
        return reject(l, stmt->span, "expected a single activation input and pin zero");
    if (c.infix || c.callee.size) {
        signature sig;
        if (!block_operation(l->st->native_catalog, proto, settings, source_fields, l, &sig) ||
            !nmf_text_equal(at(outs, 0)->as.text, dest) || c.arity != (sig.unary ? 1u : 2u) ||
            (c.infix ? (!sig.infix || strcmp(c.infix, sig.infix)) : !nmf_text_is(c.callee, sig.op)))
            return reject(l, stmt->span, "operation does not match native inputs, operator or result");
        return activate(d, src, to, stmt->span);
    }
    if (!guid_is(proto, "15151652-aeefffd5") || length(pins) != 1)
        return reject(l, stmt->span, "expected a single Identity pin and output");
    size_t target = nmf_doc_index(l->source, dest), out = nmf_doc_index(l->source, at(outs, 0)->as.text);
    if (target == SIZE_MAX || out == SIZE_MAX || !type(l->source->roots[target], "ParameterLocal") ||
        !type(l->source->roots[out], "ParameterOut"))
        return reject(l, stmt->span, "expected a local assignment destination");
    root *output = l->source->roots[out];
    const val *f = output->as.object.fields, *t = get(get(f, "parameter"), "type");
    const val *local = l->source->roots[target]->as.object.fields;
    if (get(f, "destinations") || !scalar_type(t) ||
        !nmf_ast_value_equal(t, get(get(local, "parameter"), "type")) ||
        !nmf_ast_value_equal(t, get(get(source_fields(l, at(pins, 0)), "direct"), "type")))
        return reject(l, stmt->span, "conflicting destination or scalar type");
    val *updated = copy_except(l->arena, f, (const char *[]){NULL}, 1);
    val *list = make(l->arena, NMF_VALUE_ARRAY, 1);
    push(list, ref(l->arena, dest));
    if (!updated || l->arena->failed)
        return false;
    put(updated, "destinations", list);
    output->as.object.fields = updated;
    return activate(d, src, to, stmt->span);
}
static bool restore_body(dispatch *d, const val *src, nmf_ast_block_t body);

static bool literal_matches(const nmf_ast_expr_t *e, int32_t label)
{
    if (e->kind == NMF_EXPR_UNARY && e->as.unary.op == '-') {
        const nmf_ast_expr_t *v = e->as.unary.operand;
        return label <= 0 && v->kind == NMF_EXPR_VALUE && is(v->as.value, UNSIGNED) &&
               v->as.value->as.unsigned_integer == (uint64_t)-(int64_t)label;
    }
    int32_t n;
    return e->kind == NMF_EXPR_VALUE && integer_value(e->as.value, &n) && n == label;
}

static bool restore_branch(dispatch *d, const val *src, const nmf_ast_stmt_t *stmt)
{
    lowering *l = d->l;
    bool select = stmt->kind == NMF_STMT_CASE;
    const nmf_ast_expr_t *e = select ? stmt->as.select.value : stmt->as.branch.condition;
    bool test = !select && e->kind == NMF_EXPR_BINARY;
    nmf_text_t name = test ? condition_pin(l, e->as.binary.left, 1) : condition_pin(l, e, 0);
    if (!name.size || (test && !nmf_text_equal(name, condition_pin(l, e->as.binary.right, 2))))
        return reject(l, e->span, "expected a switch input or test comparison");
    const item *node = child_node(d->items, name);
    binding *entry = find_child(l, name);
    const val *data = entry ? entry->data : NULL;
    const val *ins = get(data, "inputs"), *outs = get(data, "outputs"),
              *pins = get(get(data, "settings"), "pins");
    if (!node || length(ins) != 1)
        return reject(l, e->span, "unknown decision node or input");
    const val *proto = node_prototype(l, node);
    if (!activate(d, src, get(at(ins, 0), "symbol"), e->span))
        return false;
    if (select) {
        size_t n = length(outs);
        if (!stmt->as.select.has_default || n != stmt->as.select.arm_count + 1 || n < 2)
            return reject(l, e->span, "expected one case per switch label and a default");
        int32_t *labels = nmf_static_alloc(l->st, n * sizeof(*labels));
        if (!labels || !switch_labels(proto, pins, n, source_fields, l, labels))
            return reject(l, e->span, "expected distinct integer switch labels");
        if (!l->constants)
            l->constants = nmf_static_alloc(l->st, l->source->root_count * sizeof(bool));
        if (!l->constants)
            return false;
        for (size_t i = 1; i < n; i++) {
            const nmf_ast_case_arm_t *arm = stmt->as.select.arms + i - 1;
            const val *source = get(get(source_fields(l, at(pins, i)), "direct"), "source");
            size_t k = is(source, REF) ? nmf_doc_index(l->source, source->as.text) : SIZE_MAX;
            if (k == SIZE_MAX || !type(l->source->roots[k], "ParameterLocal") || arm->label_count != 1 ||
                !literal_matches(arm->labels[0], labels[i]))
                return reject(l, e->span, "case label does not match switch parameter");
            l->constants[k] = true;
            if (!restore_body(d, get(at(outs, i), "symbol"), arm->body))
                return false;
        }
        return restore_body(d, get(at(outs, 0), "symbol"), stmt->as.select.fallback);
    }
    const char *op = predicate(proto, pins, source_fields, l);
    if (!op || strcmp(op, test ? e->as.binary.op : "") || length(outs) != 2)
        return reject(l, e->span, "condition does not match the bound switch or comparison");
    return restore_body(d, get(at(outs, 0), "symbol"), stmt->as.branch.then) &&
           restore_body(d, get(at(outs, 1), "symbol"), stmt->as.branch.otherwise);
}
/* A statement's `then` clauses: what runs when the node it starts gives
 * each output, as the bodies of that output. */
static bool restore_thens(dispatch *d, nmf_text_t node, const nmf_ast_stmt_t *s)
{
    binding *child = s->then_count && node.size ? find_child(d->l, node) : NULL;
    const val *outs = child ? get(child->data, "outputs") : NULL;
    if (s->then_count && !child)
        return reject(d->l, s->thens[0].span, "then follows no child node");
    for (size_t i = 0; i < s->then_count; i++) {
        const nmf_ast_then_t *t = s->thens + i;
        const val *src = NULL;
        if (!t->port)
            src = length(outs) == 1 ? get(at(outs, 0), "symbol") : NULL;
        else {
            nmf_ast_postfix_t port = {.kind = NMF_POSTFIX_PORT,
                                      .as.port = {.lane = {.text = word("out"), .span = t->span}, .index = t->port}};
            nmf_ast_expr_t path = {.kind = NMF_EXPR_PATH, .span = t->span,
                                   .as.path = {.name = {.text = node, .span = t->span}, .postfix = &port, .count = 1}};
            src = resolve(d->l, d->id, d->items, &path, false);
        }
        if (!src)
            return reject(d->l, t->span, "then names no output of the node its statement starts");
        if (!restore_body(d, src, t->body))
            return false;
    }
    return true;
}
static bool restore_body(dispatch *d, const val *src, nmf_ast_block_t body)
{
    for (size_t j = 0; j < body.count; j++) {
        const nmf_ast_stmt_t *s = body.items[j];
        switch (s->kind) {
        case NMF_STMT_EMIT: {
            const nmf_ast_expr_t *e = s->as.emit;
            nmf_text_t node = e->kind == NMF_EXPR_PATH && !e->as.path.base && e->as.path.count
                                  ? e->as.path.name.text : (nmf_text_t){0};
            if (!activate(d, src, resolve(d->l, d->id, d->items, e, true), s->span) || !restore_thens(d, node, s))
                return false;
            break;
        }
        case NMF_STMT_ASSIGN:
            if (!restore_assignment(d, src, s) ||
                !restore_thens(d, computation(d->l, s->as.assign.value).node, s))
                return false;
            break;
        case NMF_STMT_IF:
        case NMF_STMT_CASE:
            if (!restore_branch(d, src, s))
                return false;
            break;
        default:
            return reject(d->l, s->span, "unsupported action in native branch");
        }
    }
    return true;
}
static bool restore_handler(dispatch *d, const item *x)
{
    const nmf_ast_expr_t *e = x->as.handler.event;
    nmf_ast_block_t body = x->as.handler.body;
    if (!body.count)
        return reject(d->l, x->span, "empty native handler");
    const val *src = resolve(d->l, d->id, d->items, e, false);
    if (!src && e->kind == NMF_EXPR_PATH && !e->as.path.base && nmf_text_is(e->as.path.name.text, "any") &&
        e->as.path.count == 1 && e->as.path.postfix[0].kind == NMF_POSTFIX_CALL) {
        nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
        if (args.count < 2 || body.count != 1)
            return reject(d->l, e->span, "expected a single shared activation");
        val *sources = make(d->l->arena, NMF_VALUE_ARRAY, args.count);
        if (!sources)
            return false;
        for (size_t i = 0; i < args.count; i++) {
            const val *port = resolve(d->l, d->id, d->items, args.items[i].value, false);
            if (!port || args.items[i].key)
                return reject(d->l, e->span, "invalid any input");
            each(j, sources) if (same_ref(port, at(sources, j))) return reject(d->l, e->span,
                                                                               "duplicate any input");
            push(sources, (val *)port);
        }
        src = sources;
    }
    if (!src)
        return reject(d->l, e->span, "invalid native event");
    return restore_body(d, src, body);
}

/* A child output is an event for the authored logic. A child input is
 * an emission target. Use compiler-local ports bound to those exact I/Os,
 * never add relay nodes or extra externally visible ports. */
typedef struct {
    lowering *l;
    nmf_ast_items_t scope;
    nmf_ast_items_t aliases;
    size_t capacity;
} bridges;
static bool bridge(const nmf_ast_expr_t *e, void *user)
{
    bridges *b = user;
    if (e->kind != NMF_EXPR_PATH || e->as.path.count != 1 || e->as.path.base)
        return false;
    const nmf_ast_postfix_t *post = e->as.path.postfix;
    if (post->kind != NMF_POSTFIX_PORT)
        return false;
    bool dest = nmf_text_is(post->as.port.lane.text, "in");
    if (!dest && !nmf_text_is(post->as.port.lane.text, "out"))
        return false;
    binding *child = find_child(b->l, e->as.path.name.text);
    if (!child)
        return false;
    const val *symbol = resolve(b->l, NULL, b->scope, e, dest);
    if (!symbol)
        return !reject(b->l, e->span, "invalid child endpoint");
    const val *ports = get(child->data, lane(!dest));
    const val *identity = NULL;
    each(i, ports) if (same_ref(get(at(ports, i), "symbol"), symbol)) identity = at(ports, i);
    if (!identity)
        return !reject(b->l, e->span, "missing child port");
    /* The same entry in the child's binding table must produce one role.
     * Otherwise an authored any()/all() could count one event twice. */
    item *alias = NULL;
    for (size_t i = 0; i < b->aliases.count; i++) {
        if (b->aliases.data[i]->as.port.native_identity != identity)
            continue;
        alias = b->aliases.data[i];
        for (const nmf_native_endpoint_t *a = alias->as.port.native_endpoints; a; a = a->next)
            if (nmf_ast_expr_equal(a->expression, e))
                return false;
        break;
    }
    nmf_native_endpoint_t *endpoint = nmf_static_alloc(b->l->st, sizeof(*endpoint));
    if (!endpoint)
        return true;
    endpoint->expression = e;
    if (alias) {
        endpoint->next = alias->as.port.native_endpoints;
        alias->as.port.native_endpoints = endpoint;
        return false;
    }
    if (b->aliases.count == b->capacity) {
        b->capacity = b->capacity ? 2 * b->capacity : 4;
        item **slots = nmf_static_alloc(b->l->st, b->capacity * sizeof(item *));
        if (!slots)
            return true;
        if (b->aliases.count)
            memcpy(slots, b->aliases.data, b->aliases.count * sizeof(item *));
        b->aliases.data = slots;
    }
    item *x = nmf_static_alloc(b->l->st, sizeof(*x));
    if (!x)
        return true;
    x->kind = NMF_ITEM_PORT;
    x->span = e->span;
    x->as.port.lane = dest ? NMF_PORT_OUT : NMF_PORT_IN;
    x->as.port.pulse = true;
    x->as.port.native_endpoints = endpoint;
    x->as.port.native_identity = identity;
    char buf[64];
    snprintf(buf, sizeof(buf), "$endpoint_%zu", b->aliases.count);
    x->as.port.name =
        (nmf_ast_name_t){.text = nmf_arena_text(b->l->arena, buf, strlen(buf)), .span = e->span};
    b->aliases.data[b->aliases.count++] = x;
    return b->l->arena->failed;
}
static size_t width(const val *v)
{
    const val *w = get(v, "width");
    return !w                                                      ? 1
           : is(w, UNSIGNED) && w->as.unsigned_integer <= SIZE_MAX ? (size_t)w->as.unsigned_integer
                                                                   : 0;
}
static bool retire(lowering *l, const val *list, val *links)
{
    size_t start = length(links);
    if (start == length(list))
        return true;
    size_t n = width(at(list, start));
    if (!n || n > length(list) - start)
        return false;
    for (size_t j = start; j < start + n; j++) {
        const val *edge = at(list, j), *idx = get(edge, "index"), *order = get(edge, "order");
        if (!is(idx, UNSIGNED) || idx->as.unsigned_integer >= l->count ||
            l->objects[idx->as.unsigned_integer] ||
            (order && (!is(order, UNSIGNED) || order->as.unsigned_integer >= length(list))))
            return false;
        size_t pos = order ? (size_t)order->as.unsigned_integer : j;
        if (at(links, pos))
            return false;
        at(links, pos) = (val *)list;
        const val *symbol = get(edge, "symbol");
        if (!is(symbol, REF))
            return false;
        if (!l->retired)
            l->retired = nmf_static_alloc(l->st, l->count * sizeof(*l->retired));
        if (!l->retired)
            return false;
        l->retired[l->retired_count++] = symbol;
        l->objects[idx->as.unsigned_integer] = l->document;
        links->as.array.count++;
    }
    return true;
}

/* Wire geometry can be held on the outer script rather than the edited
 * subgraph. Remove only routes whose link was retired by an authored body. */
static bool prune_layout(lowering *l, root *r)
{
    const val *f = r->as.object.fields, *layout = get(f, "layout");
    if (!length(layout))
        return true;
    val *result = make(l->arena, NMF_VALUE_ARRAY, length(layout));
    if (!result)
        return false;
    each(i, layout)
    {
        val *part = at(layout, i);
        const val *routes = get(part, "routes");
        if (length(routes)) {
            val *kept = make(l->arena, NMF_VALUE_ARRAY, length(routes));
            if (!kept)
                return false;
            each(j, routes)
            {
                const val *link = get(at(routes, j), "link");
                size_t k = 0;
                while (k < l->retired_count && !same_ref(l->retired[k], link))
                    k++;
                if (k == l->retired_count)
                    push(kept, at(routes, j));
            }
            if (length(kept) != length(routes)) {
                part = copy_except(l->arena, part, (const char *[]){"routes", NULL}, 1);
                if (!part)
                    return false;
                put(part, "routes", kept);
            }
        }
        push(result, part);
    }
    /* f was allocated by restore, so no parsed tree is mutated. */
    for (size_t i = 0; i < f->as.record.count; i++)
        if (f->as.record.fields[i].value == layout)
            f->as.record.fields[i].value = result;
    return true;
}

static const val *operand(lowering *l, const nmf_ast_expr_t *expr)
{
    size_t k = path_index(l, expr);
    if (k == SIZE_MAX || !type(l->source->roots[k], "ParameterIn"))
        return NULL;
    return ref(l->arena, l->source->roots[k]->name.text);
}
/* An operand of a wire: the pin it names, or the pin the operation kept,
 * which reads the parameter it names; naming another parameter sets the
 * pin's source to it. */
static const val *wire_operand(lowering *l, const val *kept, const nmf_ast_expr_t *expr)
{
    const nmf_ast_expr_t *cast = NULL;
    if (expr && expr->kind == NMF_EXPR_PATH && !expr->as.path.base && expr->as.path.count == 1 &&
        expr->as.path.postfix[0].kind == NMF_POSTFIX_CALL && expr->as.path.postfix[0].as.call.count == 1 &&
        !expr->as.path.postfix[0].as.call.items[0].key) {
        cast = expr;
        expr = expr->as.path.postfix[0].as.call.items[0].value;
    }
    if (!kept)
        return cast ? NULL : operand(l, expr);
    size_t i = is(kept, REF) ? nmf_doc_index(l->source, kept->as.text) : SIZE_MAX;
    if (i == SIZE_MAX)
        return NULL;
    root *pin = l->source->roots[i];
    const char *link = get(pin->as.object.fields, "direct") ? "direct" : "shared";
    const val *direct = get(pin->as.object.fields, link), *source = get(direct, "source");
    /* A cast names the pin's own type. */
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_guid_t want;
    const char *pin_type = cast && parameter_type(pin->as.object.fields, &want) && c && c->type_name
                               ? c->type_name(c->user, want) : NULL;
    if (cast && (!pin_type || !nmf_text_is(cast->as.path.name.text, pin_type)))
        return NULL;
    size_t k = path_index(l, expr);
    root *read = k != SIZE_MAX ? l->source->roots[k] : NULL;
    if (!is(source, REF) || !read ||
        !(type(read, "ParameterLocal") || type(read, "ParameterOut") || type(read, "ParameterIn")))
        return NULL;
    if (nmf_text_equal(source->as.text, read->name.text))
        return kept;
    if (*link == 's' && !type(read, "ParameterIn"))
        return NULL;
    val *with = replaced(l->arena, direct, "source", ref(l->arena, read->name.text), "type");
    val *fields = with ? replaced(l->arena, pin->as.object.fields, link, with, NULL) : NULL;
    if (!fields)
        return NULL;
    pin->as.object.fields = fields;
    return kept;
}

static bool restore_wire(lowering *l, const val *ops, size_t *cursor, const item *x)
{
    root *r = NULL;
    const val *op = NULL;
    while (*cursor < length(ops)) {
        const val *symbol = at(ops, (*cursor)++);
        if (!is(symbol, REF))
            return false;
        size_t i = nmf_doc_index(l->source, symbol->as.text);
        if (i == SIZE_MAX || !type(l->source->roots[i], "ParameterOperation"))
            return false;
        r = l->source->roots[i];
        op = get(r->as.object.fields, "operation");
        if (op && !get(op, "result"))
            break;
        op = NULL;
    }
    if (!is(op, RECORD) || x->as.wire.type.qualifier.text.size)
        return false;
    const nmf_ast_expr_t *e = x->as.wire.value, *first = NULL, *second = NULL;
    const char *infix = NULL;
    nmf_text_t callee = {0};
    if (e->kind == NMF_EXPR_BINARY) {
        infix = e->as.binary.op;
        first = e->as.binary.left;
        second = e->as.binary.right;
    } else if (native_call(l->entry, e)) {
        callee = native_callee(e);
        nmf_ast_arguments_t args = e->as.path.postfix[e->as.path.count - 1].as.call;
        if (!args.count || args.count > 2 || args.items[0].key || (args.count == 2 && args.items[1].key))
            return false;
        first = args.items[0].value;
        second = args.count == 2 ? args.items[1].value : NULL;
    } else
        return false;
    const val *left = wire_operand(l, get(op, "left"), first);
    const val *right = second ? wire_operand(l, get(op, "right"), second) : get(op, "right");
    const val *result = ref(l->arena, scoped_name(l, x->as.wire.name.text));
    signature sig;
    if (!signature_of(l->st->native_catalog, get(op, "guid"), source_fields(l, left), source_fields(l, right),
                      source_fields(l, result), &sig) ||
        !nmf_text_is(x->as.wire.type.name.text, sig.type) || sig.unary != !second ||
        (infix ? (!sig.infix || strcmp(sig.infix, infix)) : !nmf_text_is(callee, sig.op)))
        return false;
    /* Pins the operation kept for named operands go back in their places. */
    val *complete = copy_except(l->arena, op, (const char *[]){"left", second ? "right" : NULL, NULL}, 3);
    put(complete, "left", left);
    if (!sig.unary)
        put(complete, "right", right);
    put(complete, "result", result);
    val *f = copy_except(l->arena, r->as.object.fields, (const char *[]){"operation", NULL}, 1);
    if (!complete || !f)
        return false;
    put(f, "operation", complete);
    r->as.object.fields = f;
    return true;
}

static val *parameter_ref(lowering *l, const nmf_ast_expr_t *e);
/* A graph's own pin or local its body declares: the record the name gives,
 * when the graph's binding lists it among its pins or locals. */
static root *declared_slot(lowering *l, const item *x)
{
    if (x->kind != NMF_ITEM_PORT || x->as.port.pulse || !l->scope.size ||
        (x->as.port.lane != NMF_PORT_IN && x->as.port.lane != NMF_PORT_LOCAL && x->as.port.lane != NMF_PORT_OUT))
        return NULL;
    int lane = x->as.port.lane == NMF_PORT_IN ? 0 : x->as.port.lane == NMF_PORT_LOCAL ? 1 : 2;
    static const char *const lists[] = {"pins", "locals", "pouts"};
    static const char *const types[] = {"ParameterIn", "ParameterLocal", "ParameterOut"};
    binding *entry = find(l, l->scope);
    const val *list = entry ? get(get(entry->data, "settings"), lists[lane]) : NULL;
    size_t k = scoped_index(l, x->as.port.name.text);
    root *r = k == SIZE_MAX ? NULL : l->source->roots[k];
    if (!r || r->kind != NMF_ROOT_OBJECT || !type(r, types[lane]))
        return NULL;
    each(i, list) if (is(at(list, i), REF) && nmf_text_equal(at(list, i)->as.text, r->name.text)) return r;
    return NULL;
}
static val *guid_value(nmf_arena_t *a, nmf_guid_t guid)
{
    nmf_buffer_t text = {0};
    nmf_printf(&text, "%08x-%08x", guid.d1, guid.d2);
    val *t = text.failed ? NULL : make(a, NMF_VALUE_GUID, 0);
    if (t)
        t->as.text = nmf_arena_text(a, text.data, text.size);
    free(text.data);
    return t && t->as.text.data ? t : NULL;
}
/* The one string a call such as key("Up") gives, when it calls `callee`. */
static bool call_text(const nmf_ast_expr_t *e, const char *callee, nmf_text_t *text)
{
    nmf_text_t name;
    if (!called_name(e, &name) || !nmf_text_is(name, callee))
        return false;
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    const nmf_ast_expr_t *a = args.count == 1 && !args.items[0].key ? args.items[0].value : NULL;
    if (!a || a->kind != NMF_EXPR_VALUE || !is(a->as.value, STRING))
        return false;
    *text = a->as.value->as.text;
    return true;
}
static const char *field_key(nmf_arena_t *a, nmf_text_t key);
/* The name the source declares the object saved as `id` under; empty for
 * none. */
static nmf_text_t saved_name(lowering *l, uint32_t id)
{
    for (size_t i = 0; id && i < l->source->root_count; i++) {
        const root *r = l->source->roots[i];
        const val *saved = r->kind == NMF_ROOT_OBJECT ? get(r->as.object.fields, "id") : NULL;
        if (is(saved, UNSIGNED) && saved->as.unsigned_integer == id)
            return r->name.text;
    }
    return (nmf_text_t){0};
}
/* An item of a Collection's `objects` as the document names it: a bare name,
 * or object(file_id: N) for the object the source saves as N. Any other item
 * is kept, for the codec to refuse. */
static val *held_object(lowering *l, const val *item)
{
    nmf_text_t name = {0};
    if (is(item, TYPE) && !item->as.type.qualifier.text.size)
        name = item->as.type.name.text;
    else if (is(item, EXPRESSION))
        name = saved_name(l, nmf_selector_stored_id(nmf_selector_argument(item->as.expression, "object")));
    return name.size ? ref(l->arena, name) : (val *)item;
}
/* The state a curve's record literal stands for: the chunk's class and
 * type, then the fields as written. */
static val *state_record(lowering *l, const state_kind *k, const val *written)
{
    nmf_arena_t *a = l->arena;
    val *state = make(a, NMF_VALUE_RECORD, 2 + written->as.record.count);
    val *cls = state ? number(a, k->cls) : NULL, *tag = cls ? number(a, k->tag) : NULL;
    if (!tag)
        return NULL;
    put(state, "class", cls);
    put(state, "type", tag);
    for (size_t i = 0; i < written->as.record.count; i++) {
        const char *key = field_key(a, written->as.record.fields[i].key);
        const val *value = written->as.record.fields[i].value;
        if (!key)
            return NULL;
        /* The objects a Collection holds, named as the document names them. */
        if (k->cls == COLLECTION_STATE && !strcmp(key, "objects") && length(value)) {
            val *refs = make(a, NMF_VALUE_ARRAY, length(value));
            for (size_t j = 0; refs && j < length(value); j++)
                push(refs, held_object(l, at(value, j)));
            if (!refs || refs->as.array.count != length(value))
                return NULL;
            value = refs;
        }
        put(state, key, value);
    }
    return state;
}
/* The parameter type a type name stands for. */
static bool named_guid(lowering *l, nmf_text_t type, nmf_guid_t *out)
{
    const nmf_catalog_t *c = l->st->native_catalog;
    char *name = nmf_static_alloc(l->st, type.size + 1);
    if (!c || !c->type || !name)
        return false;
    memcpy(name, type.data, type.size);
    name[type.size] = 0;
    return c->type(c->user, name, out);
}
/* The items of a bound script or nested graph at path `path`, or NULL if not
 * a script/graph (e.g., a native node). */
static const nmf_ast_items_t *bound_graph_items(const nmf_ast_t *source, nmf_text_t path)
{
    const char *p = path.data, *end = path.data + path.size;
    const char *dot = memchr(p, 0, (size_t)(end - p));
    nmf_text_t seg = {p, dot ? (size_t)(dot - p) : (size_t)(end - p)};
    size_t k = nmf_doc_index(source, seg);
    if (k == SIZE_MAX || source->roots[k]->kind != NMF_ROOT_SCRIPT)
        return NULL;
    const nmf_ast_items_t *items = &source->roots[k]->as.script.items;
    while (dot) {
        p = dot + 1;
        dot = memchr(p, 0, (size_t)(end - p));
        seg = (nmf_text_t){p, dot ? (size_t)(dot - p) : (size_t)(end - p)};
        const nmf_ast_items_t *next = NULL;
        for (size_t i = 0; i < items->count; i++) {
            const item *x = items->data[i];
            if (x->kind == NMF_ITEM_GRAPH && nmf_text_equal(x->as.graph.name.text, seg)) {
                next = &x->as.graph.items;
                break;
            }
        }
        if (!next)
            return NULL;
        items = next;
    }
    return items;
}
/* References in `v` to a script or bound behavior, by the symbol its binding
 * gives it, and to a pulse of a bound behavior. */
static void bind_scripts(lowering *l, val *v)
{
    if (is(v, REF) && v->port) {
        /* A pulse of a bound behavior: for a graph, match its lifted pulse
         * declaration ordinal first, then fall back to its binding's saved name. */
        binding *b = find(l, v->as.text);
        const val *list = b ? get(b->data, v->port->output ? "outputs" : "inputs") : NULL, *symbol = NULL;
        const nmf_ast_items_t *graph = b ? bound_graph_items(l->source, v->as.text) : NULL;
        if (graph) {
            nmf_port_kind_t want_lane = v->port->output ? NMF_PORT_OUT : NMF_PORT_IN;
            size_t ord = 0;
            for (size_t i = 0; i < graph->count; i++) {
                const item *x = graph->data[i];
                if (x->kind != NMF_ITEM_PORT || !x->as.port.pulse || x->as.port.lane != want_lane)
                    continue;
                if (nmf_text_equal(x->as.port.name.text, v->port->name) && ord < length(list)) {
                    symbol = symbol ? NULL : get(at(list, ord), "symbol");
                    if (!symbol)
                        break;
                }
                ord++;
            }
        }
        if (!symbol) {
            each(i, list) {
                const val *nm = get(at(list, i), "name");
                if (is(nm, STRING) && nmf_text_equal(nm->as.text, v->port->name)) {
                    symbol = symbol ? NULL : get(at(list, i), "symbol");
                    if (!symbol)
                        break;
                }
            }
        }
        if (is(symbol, REF)) {
            v->as.text = symbol->as.text;
            v->port = NULL;
        }
    } else if (is(v, REF)) {
        size_t k = nmf_doc_index(l->source, v->as.text);
        binding *b = (k == SIZE_MAX || l->source->roots[k]->kind == NMF_ROOT_SCRIPT) ? find(l, v->as.text) : NULL;
        const val *symbol = b ? get(b->data, "symbol") : NULL;
        if (is(symbol, REF))
            v->as.text = symbol->as.text;
    } else if (is(v, ARRAY)) {
        each(i, v) bind_scripts(l, (val *)at(v, i));
    } else if (is(v, RECORD))
        for (size_t i = 0; i < v->as.record.count; i++)
            bind_scripts(l, (val *)v->as.record.fields[i].value);
}
/* A script a value names: the symbol its binding gives the script's own
 * behavior; NULL for any other name. */
static const val *script_symbol(lowering *l, const nmf_ast_expr_t *e)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count)
        return NULL;
    size_t k = nmf_doc_index(l->source, e->as.path.name.text);
    binding *b = k != SIZE_MAX && l->source->roots[k]->kind == NMF_ROOT_SCRIPT ? find(l, e->as.path.name.text) : NULL;
    const val *symbol = b ? get(b->data, "symbol") : NULL;
    return is(symbol, REF) ? symbol : NULL;
}
/* A constant as the file keeps one of `type`: a time in milliseconds, an
 * angle in radians, the number an enum's or flags' names stand for. Any
 * other is as it was; NULL for a name no member has, or a time or an angle
 * without its unit. */
static const val *saved_number(lowering *l, const val *v, nmf_guid_t type)
{
    if ((is(v, TIME) && nmf_guid_equal(type, NMF_GUID_TIME)) ||
        (is(v, ANGLE) && nmf_guid_equal(type, NMF_GUID_ANGLE))) {
        val *n = make(l->arena, NMF_VALUE_REAL, 0);
        if (n)
            n->as.real = is(v, TIME) ? v->as.real : nmf_angle_radians(v->as.real);
        return n;
    }
    const nmf_ast_expr_t written = {.kind = NMF_EXPR_VALUE, .span = v->span, .as.value = (val *)v};
    const char *missing = nmf_missing_unit(type, &written);
    if (missing) {
        reject(l, v->span, missing);
        return NULL;
    }
    host_type_t t = {l->st->native_catalog, type};
    bool flags;
    int32_t member;
    if (!is(v, STRING) || !named_members(&t, &flags))
        return v;
    if (!nmf_member_text_read(v->as.text.data, v->as.text.size, flags, host_member, &t, &member)) {
        reject(l, v->span, "the name is no member of the value's type");
        return NULL;
    }
    if (member >= 0)
        return number(l->arena, (uint64_t)member);
    val *n = make(l->arena, NMF_VALUE_SIGNED, 0);
    if (n)
        n->as.signed_integer = member;
    return n;
}
/* `Type(m1, …)` for a structure type: the state CKStructSaver saves, each
 * member typed as its type's member. */
static val *struct_state(lowering *l, const nmf_ast_expr_t *e, nmf_text_t type)
{
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_guid_t t;
    nmf_type_info_t info = {0};
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.base || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_CALL || !nmf_text_equal(e->as.path.name.text, type) ||
        !c || !c->member || !c->type_info || !named_guid(l, type, &t) || !c->type_info(c->user, t, &info) ||
        !(info.flags & NMF_TYPE_STRUCT))
        return NULL;
    const nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    if (args.count != info.members)
        return NULL;
    val *list = make(l->arena, NMF_VALUE_ARRAY, args.count), *state = make(l->arena, NMF_VALUE_RECORD, 3);
    val *cls = number(l->arena, 0), *tag = number(l->arena, STRUCT_STATE);
    if (!list || !state || !cls || !tag)
        return NULL;
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_expr_t *a = args.items[i].value;
        nmf_type_member_t member;
        val *m = make(l->arena, NMF_VALUE_RECORD, 2), *g = NULL;
        const val *n = argument_number(l->arena, a);
        const val *v = n ? n : a && a->kind == NMF_EXPR_VALUE ? a->as.value : NULL;
        if (!m || args.items[i].key || !v || !c->member(c->user, t, i, &member) ||
            !(v = saved_number(l, v, member.type)) || !(is(v, NONE) || constant_value(v)) ||
            !(g = guid_value(l->arena, member.type)))
            return NULL;
        put(m, "type", g);
        put(m, is(v, NONE) ? "reference" : "value", v);
        push(list, m);
    }
    put(state, "class", cls);
    put(state, "type", tag);
    put(state, "parameters", list);
    return state;
}
/* The bytes of a bytes literal's hex digits. */
static bool hex_bytes(nmf_text_t hex, uint8_t *out)
{
    for (size_t i = 0; i < hex.size; i++) {
        char ch = hex.data[i];
        int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0)
            return false;
        out[i / 2] = (uint8_t)(i % 2 ? out[i / 2] | d : d << 4);
    }
    return hex.size % 2 == 0;
}
/* The fields a written value gives its parameter: {value: V} for a
 * constant, a key or a constructed value, {reference: R} for none or an
 * object, and {manager, index} for a message; NULL for anything else. */
static val *written_fields(lowering *l, const nmf_ast_expr_t *e, nmf_text_t type)
{
    val *fields = make(l->arena, NMF_VALUE_RECORD, 2);
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_text_t text;
    const val *v = NULL;
    if (!fields)
        return NULL;
    nmf_guid_t saved_type;
    nmf_type_info_t info = {0};
    if (e->kind == NMF_EXPR_VALUE && named_guid(l, type, &saved_type)) {
        const val *kept = saved_number(l, e->as.value, saved_type);
        nmf_ast_expr_t *plain = kept && kept != e->as.value ? nmf_arena_alloc(l->arena, sizeof(*plain)) : NULL;
        if (plain) {
            *plain = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = e->span, .as.value = (val *)kept};
            e = plain;
        } else if (kept != e->as.value)
            return NULL;
    }
    if (named_guid(l, type, &saved_type) && nmf_guid_equal(saved_type, NMF_GUID_EULER_ANGLES) &&
        e->kind == NMF_EXPR_PATH && !e->as.path.base && e->as.path.count == 1 &&
        e->as.path.postfix[0].kind == NMF_POSTFIX_CALL) {
        const nmf_ast_arguments_t turns = e->as.path.postfix[0].as.call;
        double degrees;
        for (size_t i = 0; i < turns.count; i++)
            if (!nmf_static_angle(turns.items[i].value, &degrees)) {
                reject(l, e->span, "Euler Angles takes angles, such as 90deg");
                return NULL;
            }
    }
    if (e->kind == NMF_EXPR_VALUE && is(e->as.value, NONE))
        put(fields, "reference", e->as.value);
    else if (e->kind == NMF_EXPR_VALUE && is(e->as.value, UNSIGNED) && e->as.value->as.unsigned_integer <= INT32_MAX &&
             c && c->type && c->type_info && named_guid(l, type, &saved_type) &&
             c->type_info(c->user, saved_type, &info) && (info.saved_by.d1 || info.saved_by.d2) &&
             !nmf_guid_equal(info.saved_by, (nmf_guid_t){0x466a0facu, 0}) &&
             !nmf_guid_equal(info.saved_by, (nmf_guid_t){0x3d242466u, 0})) {
        /* An entry of the manager that saves the type, by its index. */
        val *g = guid_value(l->arena, info.saved_by);
        if (!g)
            return NULL;
        put(fields, "manager", g);
        put(fields, "index", e->as.value);
    } else if (e->kind == NMF_EXPR_VALUE && is(e->as.value, BYTES) && nmf_text_is(type, "bool") &&
               e->as.value->as.text.size == 8) {
        /* A bool's saved word, as its record keeps it. */
        uint8_t w[4];
        uint32_t x = 0;
        if (!hex_bytes(e->as.value->as.text, w))
            return NULL;
        for (int i = 0; i < 4; i++)
            x |= (uint32_t)w[i] << (8 * i);
        val *n = number(l->arena, x);
        if (!n)
            return NULL;
        put(fields, "value", n);
    } else if (e->kind == NMF_EXPR_VALUE &&
               (constant_value(e->as.value) || (is(e->as.value, BYTES) && nmf_text_is(type, "string"))))
        put(fields, "value", e->as.value);
    else if ((v = struct_state(l, e, type)))
        put(fields, "state", v);
    else if (nmf_text_is(type, "Keyboard Key") && call_text(e, "key", &text)) {
        char *spelled = nmf_static_alloc(l->st, text.size + 1);
        uint32_t code = spelled && c && c->key ? (memcpy(spelled, text.data, text.size), spelled[text.size] = 0,
                                                  c->key(c->user, spelled))
                                               : 0;
        val *n = code ? number(l->arena, code) : NULL;
        if (!n)
            return NULL;
        put(fields, "value", n);
    } else if ((nmf_text_is(type, "Message") && call_text(e, "message", &text)) ||
               (nmf_text_is(type, "Attribute") && call_text(e, "attribute", &text))) {
        bool message = nmf_text_is(type, "Message");
        const val *list = !l->document ? NULL
                          : message    ? message_list(l->document->as.object.fields)
                                       : manager_list(l->document->as.object.fields, ATTRIBUTE_MANAGER, "attributes");
        size_t index = message_named(list, text);
        nmf_guid_t manager = message ? (nmf_guid_t){0x466a0facu, 0} : (nmf_guid_t){0x3d242466u, 0};
        val *g = index != SIZE_MAX ? guid_value(l->arena, manager) : NULL, *n = g ? number(l->arena, index) : NULL;
        if (!n)
            return NULL;
        put(fields, "manager", g);
        put(fields, "index", n);
    } else if (dependency_type(type) && call_text(e, "dependencies", &text)) {
        size_t i = 0, n = sizeof(dependency_states) / sizeof(*dependency_states);
        while (i < n && !nmf_text_is(text, dependency_states[i].name))
            i++;
        val *state = i < n ? make(l->arena, NMF_VALUE_RECORD, 2) : NULL;
        val *cls = state ? number(l->arena, 0) : NULL, *tag = cls ? number(l->arena, dependency_states[i].tag) : NULL;
        if (!tag)
            return NULL;
        put(state, "class", cls);
        put(state, "type", tag);
        put(fields, "state", state);
    } else if (state_kind_of(type) && e->kind == NMF_EXPR_VALUE && is(e->as.value, RECORD)) {
        val *state = state_record(l, state_kind_of(type), e->as.value);
        if (!state)
            return NULL;
        put(fields, "state", state);
    } else if (e->kind == NMF_EXPR_PATH && !e->as.path.base && !e->as.path.count && named_guid(l, type, &saved_type) &&
               nmf_original_names_types(saved_type) && nmf_word_of_name(e->as.path.name.text.data)) {
        /* A parameter type, by the language's word for it. */
        val *g = guid_value(l->arena, nmf_word_of_name(e->as.path.name.text.data)->guid);
        if (!g)
            return NULL;
        put(fields, "value", g);
    } else if ((v = constructed(l->arena, e, type)))
        put(fields, "value", v);
    else if (script_symbol(l, e))
        put(fields, "reference", script_symbol(l, e));
    else if (e->kind == NMF_EXPR_PATH && !e->as.path.base && !e->as.path.count &&
             scoped_index(l, e->as.path.name.text) != SIZE_MAX)
        put(fields, "reference", ref(l->arena, scoped_name(l, e->as.path.name.text)));
    else
        return NULL;
    return fields;
}
/* A field's key as a C string. */
static const char *field_key(nmf_arena_t *a, nmf_text_t key)
{
    char *s = nmf_arena_alloc(a, key.size + 1);
    if (s) {
        memcpy(s, key.data, key.size);
        s[key.size] = 0;
    }
    return s;
}
/* `record` with each of `fields` in place, the first after `after`. */
static val *with_fields(nmf_arena_t *a, const val *record, const val *fields, const char *after)
{
    val *out = (val *)record;
    for (size_t i = 0; out && i < fields->as.record.count; i++) {
        const char *key = field_key(a, fields->as.record.fields[i].key);
        if (!key)
            return NULL;
        out = replaced(a, out, key, fields->as.record.fields[i].value, after);
        after = key;
    }
    return out;
}
static bool declared_guid(lowering *l, const item *x, nmf_guid_t *out)
{
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_text_t name = x->as.port.type.name.text;
    char *text = nmf_static_alloc(l->st, name.size + 1);
    if (!text || x->as.port.type.qualifier.text.size || !c || !c->type)
        return false;
    memcpy(text, name.data, name.size);
    text[name.size] = 0;
    return c->type(c->user, text, out);
}
/* Put back what a graph's declaration of its own pin or local says: the
 * pin's type and source, or the local's type and value. */
static bool fill_declared(lowering *l, const item *x)
{
    root *r = declared_slot(l, x);
    if (!r)
        return true;
    bool pin = x->as.port.lane == NMF_PORT_IN, out = x->as.port.lane == NMF_PORT_OUT;
    const val *f = r->as.object.fields, *kept = pin ? NULL : get(f, "parameter");
    /* The record keeps only the padding a value was saved with. */
    const val *padding = get(kept, "padding");
    bool said = pin ? get(f, "direct") != NULL : kept && (kept->as.record.count != 1 || !padding);
    if (said || get(f, "shared") ||
        (out && get(f, "destinations")))
        return reject(l, x->span, "the record says what the declaration does");
    const nmf_ast_expr_t *given = x->as.port.value;
    if (!pin && !out && given && given->kind == NMF_EXPR_PATH && !given->as.path.base &&
        !given->as.path.count && nmf_text_is(given->as.path.name.text, "self")) {
        /* The script's host: a flag, with no type or value of its own. */
        if (kept || get(f, "self"))
            return reject(l, x->span, "the record says what the declaration does");
        val *yes = make(l->arena, NMF_VALUE_BOOL, 0);
        if (!yes)
            return false;
        yes->as.boolean = true;
        val *fields = replaced(l->arena, f, "self", yes, NULL);
        if (!fields)
            return false;
        r->as.object.fields = fields;
        return true;
    }
    nmf_guid_t t;
    val *slot = make(l->arena, NMF_VALUE_RECORD, 4);
    if (!declared_guid(l, x, &t))
        return reject(l, x->span, "unknown type");
    val *typed = guid_value(l->arena, t);
    if (!slot || !typed)
        return false;
    put(slot, "type", typed);
    const nmf_ast_expr_t *e = x->as.port.value;
    const char *link = pin ? "direct" : "parameter";
    if (pin) {
        const val *source = e && e->kind == NMF_EXPR_VALUE && is(e->as.value, NONE) ? e->as.value
                            : e                                                  ? parameter_ref(l, e)
                                                                                 : NULL;
        if (!source)
            return reject(l, x->span, "expected a parameter or none as the pin's source");
        put(slot, "source", source);
        /* A pin a pin reads shares its value. */
        if (is(source, REF) && type(l->source->roots[nmf_doc_index(l->source, source->as.text)], "ParameterIn"))
            link = "shared";
    } else if (e) {
        const val *written = written_fields(l, e, x->as.port.type.name.text);
        if (!written)
            return reject(l, e->span, "expected a constant or an object's name");
        for (size_t i = 0; i < written->as.record.count; i++) {
            const char *key = field_key(l->arena, written->as.record.fields[i].key);
            if (!key)
                return false;
            put(slot, key, written->as.record.fields[i].value);
        }
    }
    if (padding)
        put(slot, "padding", padding);
    val *fields = replaced(l->arena, f, link, slot, NULL);
    const nmf_ast_expr_t *to = out ? x->as.port.destination : NULL;
    if (fields && to) {
        size_t n = to->kind == NMF_EXPR_LIST ? to->as.list.count : 1;
        val *list = make(l->arena, NMF_VALUE_ARRAY, n);
        /* The parameters it writes are the graph around's. */
        nmf_text_t inner = l->scope;
        l->scope = nmf_ref_parent(inner);
        for (size_t i = 0; list && i < n; i++) {
            val *d = parameter_ref(l, to->kind == NMF_EXPR_LIST ? to->as.list.items[i] : to);
            if (!d) {
                l->scope = inner;
                return reject(l, to->span, "expected the parameters the output writes");
            }
            push(list, d);
        }
        l->scope = inner;
        fields = list ? replaced(l->arena, fields, "destinations", list, NULL) : NULL;
    }
    if (!fields)
        return false;
    r->as.object.fields = fields;
    return true;
}
/* An expose whose name is a slot the graph's binding lists: the binding
 * keeps it among the graph's own. */
static bool exposed_slot(lowering *l, const item *x)
{
    binding *entry = find(l, l->scope);
    const val *list = entry ? get(get(entry->data, "settings"), x->as.expose.output ? "pouts" : "pins") : NULL;
    size_t k = scoped_index(l, x->as.expose.name.text);
    const root *r = k == SIZE_MAX ? NULL : l->source->roots[k];
    each(i, list) if (r && is(at(list, i), REF) && nmf_text_equal(at(list, i)->as.text, r->name.text)) return true;
    return false;
}
static bool saved_item(lowering *l, const item *x)
{
    switch (x->kind) {
    case NMF_ITEM_PORT:
        return x->as.port.pulse || declared_slot(l, x);
    case NMF_ITEM_EXPOSE:
        return exposed_slot(l, x);
    case NMF_ITEM_WIRE: {
        size_t i = scoped_index(l, x->as.wire.name.text);
        return i != SIZE_MAX && type(l->source->roots[i], "ParameterOut");
    }
    case NMF_ITEM_NODE:
    case NMF_ITEM_GRAPH:
        return find_child(l, item_name(x)->text) != NULL;
    case NMF_ITEM_CONNECT:
        return x->as.connect.delays != NULL;
    case NMF_ITEM_HANDLER: {
        if (!x->as.handler.anonymous)
            return false;
        nmf_ast_block_t block = x->as.handler.body;
        for (size_t j = 0; j < block.count; j++) {
            const nmf_ast_stmt_t *s = block.items[j];
            if (s->kind == NMF_STMT_EMIT)
                continue;
            if (s->kind == NMF_STMT_ASSIGN && computation(NULL, s->as.assign.value).node.size)
                continue;
            if (s->kind == NMF_STMT_CASE && condition_pin(NULL, s->as.select.value, 0).size)
                continue;
            if (s->kind != NMF_STMT_IF)
                return false;
            const nmf_ast_expr_t *e = s->as.branch.condition;
            if (e->kind == NMF_EXPR_BINARY)
                e = e->as.binary.left;
            if (e->kind != NMF_EXPR_PATH || e->as.path.count != 1 ||
                e->as.path.postfix[0].kind != NMF_POSTFIX_PORT ||
                !nmf_text_is(e->as.path.postfix[0].as.port.lane.text, "pin"))
                return false;
        }
        return true;
    }
    default:
        return false;
    }
}
/* Keep saved identities in the native projection. Compile the authored
 * part as an ordinary script bound to the graph's existing pulse lanes. */
static bool partition(lowering *l, const val *id, nmf_text_t name, nmf_span_t span, nmf_ast_items_t *items,
                      bool *changed)
{
    bool extra = false;
    for (size_t i = 0; i < items->count; i++)
        if (!saved_item(l, items->data[i]))
            extra = true;
    if (!extra)
        return true;
    root *r = nmf_static_alloc(l->st, sizeof(*r));
    item **kept = nmf_static_alloc(l->st, items->count * sizeof(*kept));
    item **added = nmf_static_alloc(l->st, items->count * sizeof(*added));
    if (!r || !kept || !added)
        return false;
    r->kind = NMF_ROOT_SCRIPT;
    r->span = span;
    r->name.text = name;
    /* This fragment is attached by native_binding. As for a parsed script
     * on none, its source-level owner must still be a valid zero file ID. */
    r->as.script.owner = number(l->arena, 0);
    if (!r->as.script.owner)
        return false;
    r->as.script.native_binding = id;
    size_t n = 0, m = 0;
    for (size_t i = 0; i < items->count; i++) {
        item *x = items->data[i];
        bool saved = saved_item(l, x);
        if (saved || x->kind == NMF_ITEM_HANDLER)
            kept[n++] = x;
        if (!saved || x->kind == NMF_ITEM_PORT)
            added[m++] = x;
        if (!saved && x->kind == NMF_ITEM_HANDLER)
            *changed = true;
    }
    bridges ports = {.l = l, .scope = *items};
    nmf_ast_search_t search = {.expression = bridge, .user = &ports, .shallow = true};
    if (nmf_ast_search_items(&search, (nmf_ast_items_t){added, m}))
        return false;
    if (ports.aliases.count) {
        item **all = nmf_static_alloc(l->st, (m + ports.aliases.count) * sizeof(item *));
        if (!all)
            return false;
        memcpy(all, added, m * sizeof(item *));
        memcpy(all + m, ports.aliases.data, ports.aliases.count * sizeof(item *));
        m += ports.aliases.count;
        added = all;
    }
    *items = (nmf_ast_items_t){kept, n};
    r->as.script.items = (nmf_ast_items_t){added, m};
    l->scripts[l->script_count++] = r;
    return true;
}

/* Whether the node being restored leaves out its block's slot `own_index`
 * (named `name`), counting earlier duplicate-named prototype slots against
 * the number of matching `without` lines. */
static bool slot_left_out(const lowering *l, nmf_slot_kind_t kind, size_t own_index, const char *name)
{
    if (!name)
        return false;
    nmf_port_kind_t lane = kind == NMF_SLOT_IN ? NMF_PORT_IN : kind == NMF_SLOT_OUT ? NMF_PORT_OUT : NMF_PORT_LOCAL;
    size_t omitted = 0;
    for (size_t i = 0; i < l->node_body.count; i++) {
        const item *x = l->node_body.data[i];
        bool same = x->as.port.lane == lane || (lane == NMF_PORT_LOCAL && x->as.port.lane == NMF_PORT_SETTING);
        if (x->kind == NMF_ITEM_PORT && x->as.port.absent && !x->as.port.pulse && same &&
            nmf_text_is(x->as.port.name.text, name))
            omitted++;
    }
    if (!omitted)
        return false;
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_slot_info_t slot = {0};
    size_t earlier = 0;
    for (size_t k = 0; k < own_index && l->node && c && c->slot && !c->slot(c->user, l->node, kind, k, &slot); k++)
        if (slot.name && !strcmp(slot.name, name))
            earlier++;
    return earlier < omitted;
}
/* The place among the node's saved slots of its block's slot `own`, past
 * the ones it leaves out; SIZE_MAX for one it leaves out. */
static size_t saved_place(const lowering *l, nmf_slot_kind_t kind, size_t own)
{
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_slot_info_t slot = {0};
    size_t place = own;
    for (size_t k = 0; k <= own && l->node && c && c->slot && !c->slot(c->user, l->node, kind, k, &slot); k++)
        if (slot_left_out(l, kind, k, slot.name)) {
            if (k == own)
                return SIZE_MAX;
            place--;
        }
    return place;
}
/* The block's slot at the node's saved place `i`: the inverse. */
static size_t own_place(const lowering *l, nmf_slot_kind_t kind, size_t i)
{
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_slot_info_t slot = {0};
    size_t k = 0, seen = 0;
    for (; l->node && c && c->slot && !c->slot(c->user, l->node, kind, k, &slot) && slot.name; k++)
        if (!slot_left_out(l, kind, k, slot.name) && seen++ == i)
            return k;
    return k + (i - seen);
}
/* The place among a native node's pins or outputs a with line names: the
 * slot of its block that the line names, for a line giving the saved label
 * or naming the slot under its own name; else the slot the node adds, or
 * failing that any slot, saved under the name. */
static size_t line_index(const item *x);
static bool slot_place(lowering *l, const val *list, const item *x, nmf_slot_kind_t kind, size_t *at)
{
    /* `pin[N]`: the block's Nth, where the node saved it. */
    size_t placed = kind == NMF_SLOT_LOCAL ? SIZE_MAX : line_index(x);
    if (placed != SIZE_MAX) {
        *at = l->node ? saved_place(l, kind, placed) : SIZE_MAX;
        return *at < length(list);
    }
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_text_t name = x->as.port.name.text, block = x->as.port.label.text;
    size_t own = 0, found = SIZE_MAX, matched_saved = SIZE_MAX, left = 0;
    nmf_slot_info_t slot = {0};
    while (l->node && c && c->slot && !c->slot(c->user, l->node, kind, own, &slot) && slot.name) {
        if (nmf_text_is(block.data ? block : name, slot.name)) {
            found = own;
            size_t sp = saved_place(l, kind, own);
            const val *sv = sp < length(list) ? get(source_fields(l, at(list, sp)), "name") : NULL;
            if (is(sv, STRING) && nmf_text_equal(sv->as.text, name))
                matched_saved = sp;
        }
        left += slot_left_out(l, kind, own, slot.name);
        own++;
    }
    bool found_proto = found != SIZE_MAX;
    if (matched_saved != SIZE_MAX) {
        *at = matched_saved;
        return true;
    }
    own -= left;
    if (block.data && found_proto)
        return false;
    size_t ordinal = 0;
    bool by_ordinal = block.data != NULL;
    if (by_ordinal) {
        nmf_port_kind_t lane = kind == NMF_SLOT_IN ? NMF_PORT_IN : kind == NMF_SLOT_OUT ? NMF_PORT_OUT : NMF_PORT_LOCAL;
        size_t seen = 0;
        for (size_t i = 0; i < l->node_body.count; i++) {
            const item *y = l->node_body.data[i];
            if (y == x) {
                ordinal = seen;
                break;
            }
            if (y->kind == NMF_ITEM_PORT && !y->as.port.pulse && !y->as.port.absent && y->as.port.lane == lane &&
                nmf_text_equal(y->as.port.name.text, name)) {
                nmf_text_t yb = y->as.port.label.text;
                bool y_proto = false;
                for (size_t k = 0; l->node && c && c->slot && !c->slot(c->user, l->node, kind, k, &slot) && slot.name;
                     k++)
                    if (nmf_text_is(yb.data ? yb : y->as.port.name.text, slot.name)) {
                        y_proto = true;
                        break;
                    }
                if (!y_proto)
                    seen++;
            }
        }
    }
    found = SIZE_MAX;
    size_t match = 0;
    for (size_t i = own; i < length(list); i++) {
        const val *n = get(source_fields(l, at(list, i)), "name");
        if (is(n, STRING) && nmf_text_equal(n->as.text, name)) {
            if (by_ordinal) {
                if (match++ == ordinal) {
                    *at = i;
                    return true;
                }
            } else {
                if (found != SIZE_MAX)
                    return false;
                found = i;
            }
        }
    }
    if (found != SIZE_MAX) {
        *at = found;
        return true;
    }
    return match_pin(list, source_fields, l, name, 0, at) == PIN_UNIQUE;
}
/* `pin NAME: TYPE = VALUE;` in a native node: the constant of the local
 * that feeds the pin, which its declaration leaves out. */
static bool restore_value(lowering *l, const val *pin, const item *x);
static bool restore_constant(lowering *l, const val *pins, const item *x)
{
    size_t at_pin = 0;
    if (!slot_place(l, pins, x, NMF_SLOT_IN, &at_pin))
        return reject(l, x->span, "no pin, or more than one, has this name");
    return restore_value(l, source_fields(l, at(pins, at_pin)), x);
}
/* A string value given to a record saved in a larger buffer: its text, then
 * NULs to the saved size. NULL, rejected, when it does not fit. */
static val *padded(lowering *l, val *value, const val *text_size, const nmf_ast_expr_t *e)
{
    if (!value || !text_size)
        return value;
    val *v = (val *)get(value, "value");
    if (!is(v, STRING) || !is(text_size, UNSIGNED) || memchr(v->as.text.data, 0, v->as.text.size) ||
        text_size->as.unsigned_integer < v->as.text.size || text_size->as.unsigned_integer > UINT32_MAX) {
        reject(l, e->span, "the string does not fit the buffer its record was saved in");
        return NULL;
    }
    size_t n = (size_t)text_size->as.unsigned_integer;
    char *bytes = nmf_arena_alloc(l->arena, n + 1);
    if (!bytes)
        return NULL;
    memset(bytes, 0, n + 1);
    memcpy(bytes, v->as.text.data, v->as.text.size);
    v->as.text = (nmf_text_t){bytes, n};
    return copy_except(l->arena, value, (const char *[]){"text_size", NULL}, 0);
}
/* The constant of the local that feeds the pin `pin`, its fields. */
static bool restore_value(lowering *l, const val *pin, const item *x)
{
    const val *source = get(get(pin, "direct"), "source");
    size_t k = is(source, REF) ? nmf_doc_index(l->source, source->as.text) : SIZE_MAX;
    root *r = k == SIZE_MAX ? NULL : l->source->roots[k];
    if (!r || !type(r, "ParameterLocal"))
        return reject(l, x->span, "the pin is not fed by a local to hold its value");
    const val *param = get(r->as.object.fields, "parameter");
    if (!is(param, RECORD) || get(param, "value") || get(param, "reference") || get(param, "index") ||
        get(param, "state"))
        return reject(l, x->span, "the pin's local already has a value");
    const val *text_size = get(param, "text_size");
    const nmf_ast_expr_t *e = x->as.port.value;
    const val *written = written_fields(l, e, x->as.port.type.name.text);
    if (!written)
        return reject(l, e->span, "expected a constant or an object's name");
    nmf_guid_t want, have;
    char *type_name = nmf_static_alloc(l->st, x->as.port.type.name.text.size + 1);
    if (!type_name)
        return false;
    memcpy(type_name, x->as.port.type.name.text.data, x->as.port.type.name.text.size);
    type_name[x->as.port.type.name.text.size] = 0;
    const nmf_catalog_t *c = l->st->native_catalog;
    if (x->as.port.type.qualifier.text.size || !c || !c->type || !c->type(c->user, type_name, &have) ||
        !parameter_type(r->as.object.fields, &want) || memcmp(&want, &have, sizeof(want)))
        return reject(l, x->span, "the pin's type is not its local's");
    val *value = padded(l, with_fields(l->arena, param, written, "type"), text_size, e);
    val *fields = value ? replaced(l->arena, r->as.object.fields, "parameter", value, NULL) : NULL;
    if (!fields)
        return false;
    r->as.object.fields = fields;
    return true;
}
/* `setting NAME: TYPE = VALUE;`, or `local`, in a native node: the value
 * of that setting or local of its block, which its record leaves out. */
static bool restore_held(lowering *l, root *r, const char *kind, const item *x);
static bool restore_local(lowering *l, const val *locals, const item *x)
{
    size_t at_local = 0;
    if (x->as.port.override_index) {
        /* `local[N]`: the block's Nth local or setting with no name. */
        const nmf_catalog_t *c = l->st->native_catalog;
        bool setting = x->as.port.lane == NMF_PORT_SETTING;
        size_t want = line_index(x);
        nmf_slot_info_t slot = {0};
        at_local = SIZE_MAX;
        for (size_t j = 0; want != SIZE_MAX && l->node && c && c->slot &&
                           !c->slot(c->user, l->node, NMF_SLOT_LOCAL, j, &slot);
             j++)
            if (slot.setting == setting && lane_place(c, l->node, j, setting) == want) {
                if (slot.name && !slot.name[0]) {
                    size_t sp = saved_place(l, NMF_SLOT_LOCAL, j);
                    if (sp < length(locals))
                        at_local = sp;
                }
                break;
            }
        if (at_local == SIZE_MAX)
            return reject(l, x->span, "the block has no setting or local with no name at this place");
    } else if (!slot_place(l, locals, x, NMF_SLOT_LOCAL, &at_local))
        return reject(l, x->span, "no setting or local, or more than one, has this name");
    const val *name = at(locals, at_local);
    size_t k = is(name, REF) ? nmf_doc_index(l->source, name->as.text) : SIZE_MAX;
    return restore_held(l, k == SIZE_MAX ? NULL : l->source->roots[k], "ParameterLocal", x);
}
/* The value a line gives a local, setting or output, which its record left out. */
static bool restore_held(lowering *l, root *r, const char *kind, const item *x)
{
    const val *param = r && type(r, kind) ? get(r->as.object.fields, "parameter") : NULL;
    if (!is(param, RECORD) || get(param, "value") || get(param, "reference") || get(param, "index") ||
        get(param, "state"))
        return reject(l, x->span, "the setting's record already has a value");
    const nmf_ast_expr_t *e = x->as.port.value;
    const val *written = written_fields(l, e, x->as.port.type.name.text);
    if (!written)
        return reject(l, e->span, "expected a constant or an object's name");
    nmf_guid_t want, have;
    char *type_name = nmf_static_alloc(l->st, x->as.port.type.name.text.size + 1);
    if (!type_name)
        return false;
    memcpy(type_name, x->as.port.type.name.text.data, x->as.port.type.name.text.size);
    type_name[x->as.port.type.name.text.size] = 0;
    const nmf_catalog_t *c = l->st->native_catalog;
    if (x->as.port.type.qualifier.text.size || !c || !c->type || !c->type(c->user, type_name, &have) ||
        !parameter_type(r->as.object.fields, &want) || memcmp(&want, &have, sizeof(want)))
        return reject(l, x->span, "the setting's type is not its record's");
    val *value = padded(l, with_fields(l->arena, param, written, "type"), get(param, "text_size"), e);
    val *fields = value ? replaced(l->arena, r->as.object.fields, "parameter", value, NULL) : NULL;
    if (!fields)
        return false;
    r->as.object.fields = fields;
    return true;
}

static bool prototype_slot(const nmf_catalog_t *c, nmf_entry_t node, nmf_slot_kind_t kind, size_t index)
{
    nmf_slot_info_t slot = {0};
    return node && c && c->slot && !c->slot(c->user, node, kind, index, &slot) && slot.name;
}
/* The declaration of a pin or output a slot names, and its fields. */
static root *slot_record(lowering *l, const val *list, const item *x)
{
    size_t at_slot = 0;
    nmf_slot_kind_t kind = x->as.port.lane == NMF_PORT_OUT ? NMF_SLOT_OUT : NMF_SLOT_IN;
    if (!slot_place(l, list, x, kind, &at_slot)) {
        reject(l, x->span, "no pin, or more than one, has this name");
        return NULL;
    }
    if (x->as.port.added && prototype_slot(l->st->native_catalog, l->node, kind, own_place(l, kind, at_slot))) {
        reject(l, x->span, "add cannot name a prototype slot");
        return NULL;
    }
    const val *v = at(list, at_slot);
    size_t k = is(v, REF) ? nmf_doc_index(l->source, v->as.text) : SIZE_MAX;
    return k == SIZE_MAX ? NULL : l->source->roots[k];
}
static bool slot_type(lowering *l, const item *x, const val *fields)
{
    nmf_guid_t want, have;
    char *type_name = nmf_static_alloc(l->st, x->as.port.type.name.text.size + 1);
    if (!type_name)
        return false;
    memcpy(type_name, x->as.port.type.name.text.data, x->as.port.type.name.text.size);
    type_name[x->as.port.type.name.text.size] = 0;
    const nmf_catalog_t *c = l->st->native_catalog;
    return !x->as.port.type.qualifier.text.size && c && c->type && c->type(c->user, type_name, &have) &&
           parameter_type(fields, &want) && !memcmp(&want, &have, sizeof(want));
}
/* A parameter a data link names, as a reference. */
static val *parameter_ref(lowering *l, const nmf_ast_expr_t *e)
{
    size_t k = path_index(l, e);
    root *r = k == SIZE_MAX ? NULL : l->source->roots[k];
    if (!r || !(type(r, "ParameterLocal") || type(r, "ParameterOut") || type(r, "ParameterIn")))
        return NULL;
    return ref(l->arena, r->name.text);
}
/* `pin NAME: TYPE = SOURCE;` puts back the source its declaration leaves out. */
/* `@[disabled: true]` on a pin's line: its record says so. */
static bool restore_disabled(lowering *l, root *pin, const item *x)
{
    if (!x->as.port.disabled)
        return true;
    if (!type(pin, "ParameterIn") || get(pin->as.object.fields, "disabled"))
        return reject(l, x->span, "the pin's record says whether it is disabled");
    val *yes = make(l->arena, NMF_VALUE_BOOL, 0);
    if (!yes)
        return false;
    yes->as.boolean = true;
    val *fields = replaced(l->arena, pin->as.object.fields, "disabled", yes, NULL);
    if (!fields)
        return false;
    pin->as.object.fields = fields;
    return true;
}
static bool restore_link(lowering *l, root *r, const item *x)
{
    const char *link = get(r->as.object.fields, "direct") ? "direct" : "shared";
    const val *direct = get(r->as.object.fields, link);
    if (!slot_type(l, x, r->as.object.fields))
        return reject(l, x->span, "the pin's type is not its own");
    const nmf_ast_expr_t *e = x->as.port.value;
    const val *source = e->kind == NMF_EXPR_VALUE && is(e->as.value, NONE) ? e->as.value : parameter_ref(l, e);
    if (!source)
        return reject(l, e->span, "expected a parameter or none as the pin's source");
    if (!strcmp(link, "shared") &&
        (!is(source, REF) || !type(l->source->roots[nmf_doc_index(l->source, source->as.text)], "ParameterIn")))
        return reject(l, e->span, "a pin that shares a value shares a pin's");
    val *with = replaced(l->arena, direct, "source", source, "type");
    val *fields = with ? replaced(l->arena, r->as.object.fields, link, with, NULL) : NULL;
    if (!fields)
        return false;
    r->as.object.fields = fields;
    return true;
}
/* `pout NAME: TYPE -> DESTINATION;` or a list puts back the parameters an
 * output writes. */
static bool restore_route(lowering *l, const val *pouts, const item *x)
{
    root *r = slot_record(l, pouts, x);
    if (!r)
        return false;
    if (!type(r, "ParameterOut") || get(r->as.object.fields, "destinations"))
        return reject(l, x->span, "the output's destinations are already declared");
    if (!slot_type(l, x, r->as.object.fields))
        return reject(l, x->span, "the output's type is not its own");
    const nmf_ast_expr_t *e = x->as.port.destination;
    size_t n = e->kind == NMF_EXPR_LIST ? e->as.list.count : 1;
    val *list = make(l->arena, NMF_VALUE_ARRAY, n);
    if (!list)
        return false;
    for (size_t i = 0; i < n; i++) {
        val *d = parameter_ref(l, e->kind == NMF_EXPR_LIST ? e->as.list.items[i] : e);
        if (!d)
            return reject(l, e->span, "expected the parameters the output writes");
        push(list, d);
    }
    val *fields = replaced(l->arena, r->as.object.fields, "destinations", list, NULL);
    if (!fields)
        return false;
    r->as.object.fields = fields;
    return true;
}

static const val *restore_in(lowering *l, binding *entry, nmf_text_t name, nmf_ast_items_t items,
                             const val *proto, bool script, nmf_span_t span);
static const val *restore_in(lowering *l, binding *entry, nmf_text_t name, nmf_ast_items_t items,
                             const val *proto, bool script, nmf_span_t span);
/* A binding with what its source says the behavior was saved with put back
 * in its settings, and its activity; NULL with a rejection when the binding
 * says it too. */
static val *with_state(lowering *l, const val *id, const val *state)
{
    static const char *const keys[] = {"flags", "priority", "compatible_class", "version"};
    const val *settings = get(id, "settings");
    if (!is(settings, RECORD))
        return NULL;
    val *merged = make(l->arena, NMF_VALUE_RECORD, settings->as.record.count + 4);
    if (!merged)
        return NULL;
    for (size_t k = 0; k < sizeof(keys) / sizeof(*keys); k++) {
        const val *v = get(state, keys[k]);
        if (v && get(settings, keys[k])) {
            reject(l, v->span, "the behavior's binding gives this saved state too");
            return NULL;
        }
        put(merged, keys[k], v);
    }
    for (size_t i = 0; i < settings->as.record.count; i++)
        merged->as.record.fields[merged->as.record.count++] = settings->as.record.fields[i];
    val *r = replaced(l->arena, id, "settings", merged, NULL);
    const val *activity = get(state, "activity");
    if (r && activity) {
        if (get(id, "activity")) {
            reject(l, activity->span, "the behavior's binding gives its activity too");
            return NULL;
        }
        r = replaced(l->arena, r, "activity", (val *)activity, "settings");
    }
    return r;
}
static const val *restore(lowering *l, nmf_text_t name, nmf_ast_items_t items, const val *proto, bool script,
                          const val *state, nmf_span_t span)
{
    binding *entry = find_child(l, name);
    if (!entry || entry->used) {
        reject(l, span, "missing or reused instance binding");
        return NULL;
    }
    entry->used = true;
    if (state && !(entry->data = with_state(l, entry->data, state)))
        return NULL;
    nmf_text_t outer = l->scope;
    l->scope = entry->name;
    const val *restored = restore_in(l, entry, name, items, proto, script, span);
    l->scope = outer;
    return restored;
}
static bool named_operation(lowering *l, const item *x, nmf_guid_t *out);
static const val *restore_in(lowering *l, binding *entry, nmf_text_t name, nmf_ast_items_t items,
                             const val *proto, bool script, nmf_span_t span)
{
    const val *id = entry->data, *settings = get(id, "settings"), *routes = get(id, "routes");
    /* What a readable binding left out, its node's prototype gives. */
    nmf_prototype_info_t info;
    l->node = 0;
    l->node_body = items;
    if (proto && describe_prototype(l->st->native_catalog, proto, &info)) {
        const nmf_catalog_t *c = l->st->native_catalog;
        l->node = info.name && c->find ? c->find(c->user, info.name) : 0;
        val *full = completed_settings(l->arena, settings, &info);
        val *named = full ? replaced(l->arena, id, "settings", full, NULL) : NULL;
        if (named && !get(named, "name") && info.name)
            named = replaced(l->arena, named, "name", (val *)string_value(l->arena, info.name), "id");
        if (!named)
            return NULL;
        entry->data = id = named;
        settings = full;
    }
    if (!get(id, "name")) {
        reject(l, id->span, "a binding without a name, for a behavior without a prototype");
        return NULL;
    }
    /* A graph whose source gives no flags has none. */
    if (!proto && !script && is(settings, RECORD) && !get(settings, "flags")) {
        val *flagged = replaced(l->arena, settings, "flags", number(l->arena, 0), NULL);
        val *named = flagged ? replaced(l->arena, id, "settings", flagged, NULL) : NULL;
        if (!named)
            return NULL;
        entry->data = id = named;
        settings = flagged;
    }
    val *b = copy_except(l->arena, settings, topology, 5);
    const val *flags = get(settings, "flags");
    if (!b || b->as.record.count != settings->as.record.count || !is(flags, UNSIGNED) ||
        !!(flags->as.unsigned_integer & 2) != script || !!(flags->as.unsigned_integer & 0x8000) != !!proto) {
        reject(l, id->span, "invalid settings or prototype flags");
        return NULL;
    }
    size_t op_cursor = 0;
    bool changed = false;
    if (!proto && !partition(l, id, name, span, &items, &changed))
        return NULL;
    put(b, "prototype", proto);
    val *nodes = make(l->arena, NMF_VALUE_ARRAY, items.count),
        *links = make(l->arena, NMF_VALUE_ARRAY, length(routes));
    val *ports[2];
    for (int k = 0; k < 2; k++)
        ports[k] = make(l->arena, NMF_VALUE_ARRAY, length(get(id, lane(k))));
    if (l->arena->failed)
        return NULL;
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        const nmf_ast_name_t *n = item_name(x);
        /* `without target;` names none. */
        bool no_target = x->kind == NMF_ITEM_PORT && x->as.port.absent && x->as.port.lane == NMF_PORT_TARGET;
        /* `local[N]` names a native node's local with no name by its place,
         * `pin[N]` a pin or output its block has others of the name of. */
        bool placed = proto && x->kind == NMF_ITEM_PORT && line_index(x) != SIZE_MAX && !x->as.port.pulse &&
                      x->as.port.lane != NMF_PORT_TARGET;
        bool labeled = proto && x->kind == NMF_ITEM_PORT && x->as.port.label.text.size;
        if (!n || (!n->text.size && !no_target && !placed && !labeled) ||
            (x->annotations && x->annotations->count != (x->annotations->behavior_state != NULL)) ||
            (proto && x->kind != NMF_ITEM_PORT))
            goto unsupported;
        for (size_t j = 0; j < i && !no_target; j++)
            /* A node's pin and output can share a name: they are different lanes. */
            if (placed ? items.data[j]->kind == NMF_ITEM_PORT && items.data[j]->as.port.lane == x->as.port.lane &&
                             line_index(items.data[j]) == line_index(x)
                       : (nmf_text_equal(n->text, item_name(items.data[j])->text) &&
                          !(x->kind == NMF_ITEM_PORT && items.data[j]->kind == NMF_ITEM_PORT &&
                            (x->as.port.lane != items.data[j]->as.port.lane || x->as.port.label.text.data ||
                             items.data[j]->as.port.label.text.data)))) {
                reject(l, x->span, "duplicate local declaration");
                return NULL;
            }
        switch (x->kind) {
        case NMF_ITEM_PORT: {
            if (x->as.port.absent) {
                /* The saved lists lack it; the places of the rest follow. */
                if (!proto)
                    goto unsupported;
                if (x->as.port.lane == NMF_PORT_TARGET && is(get(settings, "target"), REF)) {
                    reject(l, x->span, "the node has a target");
                    return NULL;
                }
                break;
            }
            if (proto && x->as.port.lane == NMF_PORT_TARGET && x->as.port.value) {
                /* `target NAME: TYPE = VALUE;`, which reads like a pin. */
                const val *t = get(settings, "target");
                size_t k = is(t, REF) ? nmf_doc_index(l->source, t->as.text) : SIZE_MAX;
                root *target = k == SIZE_MAX ? NULL : l->source->roots[k];
                if (!target || !type(target, "ParameterIn")) {
                    reject(l, x->span, "the node has no target");
                    return NULL;
                }
                const val *direct = get(target->as.object.fields, "direct");
                if (!direct)
                    direct = get(target->as.object.fields, "shared");
                if ((direct && !get(direct, "source") ? !restore_link(l, target, x)
                                                      : !restore_value(l, target->as.object.fields, x)) ||
                    !restore_disabled(l, target, x))
                    return NULL;
                break;
            }
            if (proto && x->as.port.typeless) {
                /* `pin NAME: none;`: its record has no type and no source. */
                root *pin = slot_record(l, get(settings, "pins"), x);
                if (!pin)
                    return NULL;
                const val *direct = get(pin->as.object.fields, "direct");
                nmf_guid_t t;
                if (!type(pin, "ParameterIn") || !is(get(direct, "source"), NONE) ||
                    !parameter_type(pin->as.object.fields, &t) || t.d1 != 0x1cb10760u || t.d2 != 0x419f50c5u) {
                    reject(l, x->span, "the pin's record has a type or a source");
                    return NULL;
                }
                if (!restore_disabled(l, pin, x))
                    return NULL;
                break;
            }
            if (proto && !x->as.port.pulse && x->as.port.lane == NMF_PORT_IN && !x->as.port.value &&
                !x->as.port.destination && !x->as.port.alias.text.data) {
                /* `@[disabled: true] pin NAME: TYPE;` or a renamed/added pin
                 * line: its record has the rest; only disabled is the line's. */
                root *pin = slot_record(l, get(settings, "pins"), x);
                if (!pin || !restore_disabled(l, pin, x))
                    return NULL;
                if (x->as.port.added && !slot_type(l, x, pin->as.object.fields)) {
                    reject(l, x->span, "the added pin's type is not its saved type");
                    return NULL;
                }
                break;
            }
            if (proto && !x->as.port.pulse && x->as.port.lane == NMF_PORT_OUT && !x->as.port.value &&
                !x->as.port.destination && !x->as.port.alias.text.data &&
                (x->as.port.label.text.data || x->as.port.added)) {
                root *output = slot_record(l, get(settings, "pouts"), x);
                if (!output)
                    return NULL;
                if (x->as.port.added && !slot_type(l, x, output->as.object.fields)) {
                    reject(l, x->span, "the added output's type is not its saved type");
                    return NULL;
                }
                break;
            }
            if (proto && !x->as.port.pulse && x->as.port.lane == NMF_PORT_IN && x->as.port.value) {
                root *pin = slot_record(l, get(settings, "pins"), x);
                if (!pin)
                    return NULL;
                const val *direct = get(pin->as.object.fields, "direct");
                if (!direct)
                    direct = get(pin->as.object.fields, "shared");
                if ((type(pin, "ParameterIn") && direct && !get(direct, "source")
                         ? !restore_link(l, pin, x)
                         : !restore_constant(l, get(settings, "pins"), x)) ||
                    !restore_disabled(l, pin, x))
                    return NULL;
                break;
            }
            if (proto && !x->as.port.pulse && x->as.port.lane == NMF_PORT_OUT && x->as.port.value) {
                /* `pout NAME: TYPE = VALUE`: what the output was saved holding. */
                root *out = slot_record(l, get(settings, "pouts"), x);
                if (!out || !restore_held(l, out, "ParameterOut", x))
                    return NULL;
                if (!x->as.port.alias.text.data && !x->as.port.destination)
                    break;
            }
            if (proto && !x->as.port.pulse && x->as.port.lane == NMF_PORT_OUT && x->as.port.alias.text.data) {
                /* `as NAME` names the output's own record. */
                root *out = slot_record(l, get(settings, "pouts"), x);
                if (!out)
                    return NULL;
                size_t named = scoped_index(l, x->as.port.alias.text);
                if (!type(out, "ParameterOut") || named == SIZE_MAX || l->source->roots[named] != out) {
                    reject(l, x->as.port.alias.span, "as names the output's own parameter");
                    return NULL;
                }
                if (!slot_type(l, x, out->as.object.fields)) {
                    reject(l, x->span, "the output's type is not its own");
                    return NULL;
                }
                if (x->as.port.destination && !restore_route(l, get(settings, "pouts"), x))
                    return NULL;
                break;
            }
            if (proto && !x->as.port.pulse && x->as.port.lane == NMF_PORT_OUT && x->as.port.destination) {
                if (!restore_route(l, get(settings, "pouts"), x))
                    return NULL;
                break;
            }
            if (proto && !x->as.port.pulse && x->as.port.value &&
                (x->as.port.lane == NMF_PORT_SETTING || x->as.port.lane == NMF_PORT_LOCAL)) {
                if (!restore_local(l, get(settings, "locals"), x))
                    return NULL;
                break;
            }
            if (!proto && declared_slot(l, x))
                break; /* Filled before anything read it. */
            if (!x->as.port.pulse || (x->as.port.lane != NMF_PORT_IN && x->as.port.lane != NMF_PORT_OUT))
                goto unsupported;
            int k = x->as.port.lane == NMF_PORT_OUT;
            if (!restore_pulse(l, id, ports[k], k, x->as.port.saved_active))
                goto mismatch;
            break;
        }
        case NMF_ITEM_WIRE:
            if (!restore_wire(l, get(settings, "operations"), &op_cursor, x)) {
                reject(l, x->span, "wire does not match operation or operand types");
                return NULL;
            }
            break;
        case NMF_ITEM_GRAPH:
        case NMF_ITEM_NODE: {
            bool node = x->kind == NMF_ITEM_NODE;
            const val *selector = node ? node_prototype(l, x) : NULL;
            if (node && (!selector ||
                         x->as.node.has_arguments ||
                         (x->as.node.operation.text.data && !named_operation(l, x, NULL)) ||
                         x->as.node.priority.present))
                goto unsupported;
            /* A with adds pulses to a node of a script; a node of a bound
             * script has the ones its document binding saved, which its
             * with may only restate. */
            nmf_ast_items_t body = node ? x->as.node.body : x->as.graph.items;
            if (node && !x->as.node.exact && !(body = saved_pulses(l, n->text, selector, body)).data && body.count)
                return NULL;
            const val *child = restore(l, n->text, body, selector, false,
                                       x->annotations ? x->annotations->behavior_state : NULL, x->span);
            if (!child)
                return NULL;
            push(nodes, (val *)child);
            break;
        }
        case NMF_ITEM_HANDLER: {
            if (changed && !saved_item(l, x)) {
                if (!retire(l, routes, links))
                    goto mismatch;
                break;
            }
            dispatch d = {l, id, items, links};
            if (!restore_handler(&d, x))
                return NULL;
            break;
        }
        case NMF_ITEM_CONNECT:
            if (!x->as.connect.delays || x->as.connect.file_id)
                goto unsupported;
            if (!connect(l, id, items, links, x->as.connect.from, x->as.connect.to, x->as.connect.delays))
                return NULL;
            break;
        case NMF_ITEM_EXPOSE:
            /* The binding lists the child's slot among the graph's. */
            if (!exposed_slot(l, x))
                goto unsupported;
            break;
        default:
            goto unsupported;
        }
        continue;
    unsupported:
        reject(l, x->span, "expected pulse ports, graphs, native nodes, named links or flow/on handlers");
        return NULL;
    }
    if (length(nodes))
        put(b, "nodes", nodes);
    if (length(links) != length(routes))
        goto mismatch;
    if (changed) {
        size_t n = 0;
        each(i, routes) if (at(links, i) != routes) at(links, n++) = at(links, i);
        links->as.array.count = n;
    }
    if (length(links)) {
        put(b, "links", links);
    }
    for (int k = 0; k < 2; k++) {
        /* A native node may leave its pulses out; they are all its own. */
        if (proto && !declares_pulses(items, k))
            while (length(ports[k]) < length(get(id, lane(k))))
                if (!restore_pulse(l, id, ports[k], k, false))
                    goto mismatch;
        if (length(ports[k]) != length(get(id, lane(k))))
            goto mismatch;
        if (length(ports[k]))
            put(b, lane(k), ports[k]);
    }
    val *f = fields(l, id);
    put(f, "layout", get(id, "layout"));
    put(f, "behavior", b);
    put(f, "activity", get(id, "activity"));
    const val *symbol = install(l, id, "Behavior", f);
    if (symbol)
        return symbol;
mismatch:
    reject(l, id->span, "invalid identity, port count or route count");
    return NULL;
}

/* The operation an Op node names, `Op<Name>`, by the guid the host finds
 * for that name. */
static bool named_operation(lowering *l, const item *x, nmf_guid_t *out)
{
    nmf_text_t written = x->as.node.operation.text;
    if (!written.data || !guid_is(node_prototype(l, x), "2d5d6d01-6a353eb0"))
        return false;
    nmf_text_t name = nmf_arena_text(l->arena, written.data, written.size);
    nmf_guid_t found;
    if (!name.data || memchr(name.data, 0, name.size) || !operation_named(l->st->native_catalog, name.data, &found))
        return false;
    if (out)
        *out = found;
    return true;
}
/* Give a parameter object the name and type of a slot, where a readable
 * source left them out. */
static bool fill_slot(lowering *l, const val *symbol, const nmf_slot_info_t *slot, nmf_slot_kind_t kind)
{
    size_t k = is(symbol, REF) ? nmf_doc_index(l->source, symbol->as.text) : SIZE_MAX;
    root *r = k == SIZE_MAX ? NULL : l->source->roots[k];
    if (!r || r->kind != NMF_ROOT_OBJECT || !slot->name)
        return true;
    val *f = (val *)r->as.object.fields;
    const char *key = value_field(r);
    if (!get(f, "name") && !(f = replaced(l->arena, f, "name", string_value(l->arena, slot->name), "id")))
        return false;
    const val *v = get(f, key);
    /* An output or a local the source gives no value holds its default. */
    uint8_t bytes[64];
    size_t size = !v && kind != NMF_SLOT_IN && !slot->literal
                      ? default_bytes(l->st->native_catalog, slot->type, slot->value, bytes)
                      : 0;
    if (size) {
        val *given = make(l->arena, NMF_VALUE_RECORD, 1);
        val *x = record_value(l->arena, slot->type, bytes, size);
        if (!given || !x)
            return false;
        put(given, "value", x);
        v = given;
    }
    if (!get(v, "type")) {
        val *typed = make(l->arena, NMF_VALUE_RECORD, 1 + (v ? v->as.record.count : 0));
        nmf_buffer_t guid = {0};
        nmf_printf(&guid, "%08x-%08x", slot->type.d1, slot->type.d2);
        val *t = make(l->arena, NMF_VALUE_GUID, 0);
        if (t && !guid.failed)
            t->as.text = nmf_arena_text(l->arena, guid.data, guid.size);
        free(guid.data);
        if (!typed || !t || !t->as.text.data)
            return false;
        put(typed, "type", t);
        for (size_t i = 0; v && i < v->as.record.count; i++)
            typed->as.record.fields[typed->as.record.count++] = v->as.record.fields[i];
        if (!(f = replaced(l->arena, f, key, typed, get(f, key) ? NULL : "name")))
            return false;
    }
    r->as.object.fields = f;
    return true;
}
/* A declaration the source leaves out, added to the document. */
static root *add_root(lowering *l, nmf_ast_t *a, nmf_text_t name, const char *cls, val *fields, nmf_span_t span)
{
    if (a->root_count == l->root_capacity) {
        size_t capacity = 2 * a->root_count + 16;
        root **grown = nmf_static_alloc(l->st, capacity * sizeof(root *));
        if (!grown)
            return NULL;
        memcpy(grown, a->roots, a->root_count * sizeof(root *));
        a->roots = grown;
        l->root_capacity = capacity;
    }
    root *r = nmf_static_alloc(l->st, sizeof(*r));
    if (!r || !fields)
        return NULL;
    memset(r, 0, sizeof(*r));
    r->kind = NMF_ROOT_OBJECT;
    r->span = span;
    r->name.text = name;
    r->as.object.type.name.text = word(cls);
    r->as.object.fields = fields;
    a->roots[a->root_count++] = r;
    return r;
}
/* A bound node's slot named after its block, `@[raw_name: "Saved"] pin Name: ...`,
 * is the record of the saved name; a pulse's saved name is what its uses write. An
 * output's line giving only its type, `pout Name: T;`, is its record's. */
/* A bound node's with without the pulses it adds, each of which must be a
 * pulse its document binding saved, in the order saved. */
static nmf_ast_items_t saved_pulses(lowering *l, nmf_text_t name, const val *proto, nmf_ast_items_t body)
{
    binding *child = find_child(l, name);
    const nmf_catalog_t *c = l->st->native_catalog;
    nmf_prototype_info_t info;
    nmf_entry_t entry = 0;
    describe_entry(c, proto, &info, &entry);
    const val *lists[2] = {child ? get(child->data, "inputs") : NULL, child ? get(child->data, "outputs") : NULL};
    size_t next[2] = {0, 0};
    nmf_ast_items_t kept = {nmf_arena_alloc(l->arena, (body.count + 1) * sizeof(*kept.data)), 0};
    if (!kept.data)
        return (nmf_ast_items_t){NULL, 1};
    for (size_t j = 0; j < body.count; j++) {
        item *e = body.data[j];
        if (e->kind != NMF_ITEM_PORT || !e->as.port.pulse) {
            kept.data[kept.count++] = e;
            continue;
        }
        /* One the node lacks: its saved pulses are the block's first ones. */
        if (e->as.port.absent)
            continue;
        int k = e->as.port.lane == NMF_PORT_OUT;
        const val *list = lists[k];
        nmf_text_t label = e->as.port.label.text.data ? e->as.port.label.text : e->as.port.name.text;
        bool existing = false;
        while (next[k] < length(list)) {
            const val *saved = get(at(list, next[k]), "name");
            if (is(saved, STRING) && nmf_text_equal(saved->as.text, label)) {
                if (!e->as.port.added || !prototype_slot(c, entry, k ? NMF_SLOT_PULSE_OUT : NMF_SLOT_PULSE_IN,
                                                          next[k]))
                    break;
                existing = true; /* An extra pulse may repeat a prototype name. */
            }
            next[k]++;
        }
        if (next[k]++ >= length(list)) {
            reject(l, e->span, existing ? "add cannot name a prototype slot"
                                        : "a bound script's node has the pulses its document saved; with adds none");
            return (nmf_ast_items_t){NULL, 1};
        }
    }
    return kept;
}
static bool saved_labels(lowering *l, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        item *x = items.data[i];
        if (x->kind == NMF_ITEM_GRAPH) {
            if (!saved_labels(l, x->as.graph.items))
                return false;
            continue;
        }
        if (x->kind != NMF_ITEM_NODE)
            continue;
        size_t kept = 0;
        for (size_t j = 0; j < x->as.node.body.count; j++) {
            item *e = x->as.node.body.data[j];
            /* A pin or output given only its type: its record has it. A
             * slot the node leaves out stays, for the places of the rest,
             * and so does a pin that says it is disabled. */
            if (e->kind == NMF_ITEM_PORT && !e->as.port.pulse && !e->as.port.absent && !e->as.port.typeless &&
                !e->as.port.disabled && !e->as.port.added &&
                (e->as.port.lane == NMF_PORT_OUT || e->as.port.lane == NMF_PORT_IN) &&
                !e->as.port.label.text.data && !e->as.port.value && !e->as.port.destination &&
                !e->as.port.alias.text.data)
                continue;
            /* Keep explicit additions until the saved lane has matched
             * them. Pulse aliases still need both names in saved_pulses. */
            if (e->kind == NMF_ITEM_PORT && !e->as.port.pulse && e->as.port.label.text.data) {
                item *named = nmf_arena_alloc(l->arena, sizeof(*named));
                if (!named)
                    return false;
                *named = *e;
                /* From here on the label keeps the block's name. */
                named->as.port.name = e->as.port.label;
                named->as.port.label = e->as.port.name;
                e = named;
            }
            x->as.node.body.data[kept++] = e;
        }
        x->as.node.body.count = kept;
    }
    return true;
}
static bool packed_binding(const binding *entry)
{
    return entry && !get(entry->data, "index");
}
/* Whether the line in its node of the pin its block names `name`, at
 * `place` among its pins, gives the constant of a local, rather than naming
 * the parameter that feeds it. */
static size_t line_index(const item *x);
static bool constant_line(lowering *l, const item *node, const char *name, size_t place)
{
    for (size_t i = 0; i < node->as.node.body.count; i++) {
        const item *x = node->as.node.body.data[i];
        if (x->kind != NMF_ITEM_PORT || x->as.port.pulse || x->as.port.lane != NMF_PORT_IN || !x->as.port.value)
            continue;
        if (x->as.port.override_index ? line_index(x) != place : !nmf_text_is(x->as.port.name.text, name))
            continue;
        const nmf_ast_expr_t *e = x->as.port.value;
        if (e->kind == NMF_EXPR_VALUE)
            return !is(e->as.value, NONE);
        nmf_text_t text;
        if (constructed(l->arena, e, x->as.port.type.name.text) || call_text(e, "key", &text) ||
            call_text(e, "message", &text) || call_text(e, "attribute", &text) ||
            call_text(e, "dependencies", &text))
            return true;
        size_t k = path_index(l, e);
        root *r = k == SIZE_MAX ? NULL : l->source->roots[k];
        return r && !type(r, "ParameterIn") && !type(r, "ParameterOut") && !type(r, "ParameterLocal");
    }
    return false;
}
/* A slot's place a with line gives, `local[N]`; SIZE_MAX for none. */
static size_t line_index(const item *x)
{
    const nmf_ast_expr_t *e = x->as.port.override_index;
    return e && e->kind == NMF_EXPR_VALUE && is(e->as.value, UNSIGNED) ? (size_t)e->as.value->as.unsigned_integer
                                                                       : SIZE_MAX;
}
/* Whether a node's body gives a setting or local of its block, or with
 * `output` an output, a value: by name, or one with no name by `place` in
 * its lane, `setting` or local. */
static bool local_line(const item *node, const char *name, bool output, bool setting, size_t place)
{
    for (size_t i = 0; i < node->as.node.body.count; i++) {
        const item *x = node->as.node.body.data[i];
        bool lane = output    ? x->as.port.lane == NMF_PORT_OUT
                    : name[0] ? x->as.port.lane == NMF_PORT_SETTING || x->as.port.lane == NMF_PORT_LOCAL
                              : x->as.port.lane == (setting ? NMF_PORT_SETTING : NMF_PORT_LOCAL);
        if (x->kind != NMF_ITEM_PORT || x->as.port.pulse || !x->as.port.value || !lane)
            continue;
        if (name[0] ? !x->as.port.override_index &&
                          (nmf_text_is(x->as.port.name.text, name) ||
                           (x->as.port.label.text.data && nmf_text_is(x->as.port.label.text, name)))
                    : line_index(x) == place)
            return true;
    }
    return false;
}
/* `x = VALUE via node;` gives the node's pin VALUE: it becomes that pin's
 * line in the node's body before anything reads the body, and the
 * statement then reads the pin. */
static bool unfold_block(lowering *l, nmf_ast_items_t items, nmf_ast_block_t body);
/* Gives a child node's pin `index` the line `value` says, as its body would. */
static bool slot_place(lowering *l, const val *list, const item *x, nmf_slot_kind_t kind, size_t *at);
/* Gives pin `index` of a node its value, as a line of its with. A pin its
 * with gives already is an error, unless `checked`: the statement then only
 * restates it, which restoring checks. */
static bool give_pin(lowering *l, const item *node, size_t index, const nmf_ast_expr_t *value, nmf_span_t span,
                     bool checked)
{
    const nmf_catalog_t *c = l->st->native_catalog;
    binding *child = find_child(l, node->as.node.name.text);
    const val *pins = child ? get(get(child->data, "settings"), "pins") : NULL;
    size_t at_pin = index < length(pins) && is(at(pins, index), REF)
                        ? nmf_doc_index(l->source, at(pins, index)->as.text) : SIZE_MAX;
    if (at_pin == SIZE_MAX)
        return reject(l, span, "the node has no such pin");
    /* The pin's saved name and type, or its prototype's when left out. */
    const val *f = l->source->roots[at_pin]->as.object.fields, *saved = get(f, "name");
    const val *t = get(get(f, get(f, "direct") ? "direct" : "shared"), "type");
    nmf_prototype_info_t info;
    nmf_entry_t outer = l->node, entry = 0;
    nmf_ast_items_t outer_body = l->node_body;
    if (c && c->slot)
        describe_entry(c, node_prototype(l, node), &info, &entry);
    l->node = entry;
    l->node_body = node->as.node.body;
    size_t proto_idx = own_place(l, NMF_SLOT_IN, index);
    nmf_slot_info_t slot = {0};
    if ((!is(saved, STRING) || !is(t, GUID)) &&
        (!c || !c->slot || !entry || c->slot(c->user, entry, NMF_SLOT_IN, proto_idx, &slot))) {
        l->node = outer;
        l->node_body = outer_body;
        return reject(l, span, "the pin's name or type is unknown");
    }
    nmf_guid_t type = slot.type;
    if (is(t, GUID) && !nmf_ast_guid(t, &type)) {
        l->node = outer;
        l->node_body = outer_body;
        return reject(l, t->span, "expected a type guid");
    }
    const char *type_name = c && c->type_name ? c->type_name(c->user, type) : NULL;
    nmf_text_t name = is(saved, STRING) ? saved->as.text : slot.name ? word(slot.name) : (nmf_text_t){0};
    if (!type_name || !name.size) {
        l->node = outer;
        l->node_body = outer_body;
        return reject(l, span, "the pin's name or type is unknown");
    }
    nmf_guid_t back;
    if (c->type && (!c->type(c->user, type_name, &back) || !nmf_guid_equal(type, back))) {
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s %08X-%08X", type_name, type.d1, type.d2);
        nmf_text_t both = b.failed ? (nmf_text_t){0} : nmf_arena_text(l->arena, b.data, b.size);
        free(b.data);
        type_name = both.data && c->type(c->user, both.data, &back) && nmf_guid_equal(type, back) ? both.data : NULL;
        if (!type_name) {
            l->node = outer;
            l->node_body = outer_body;
            return reject(l, span, "the pin's name or type is unknown");
        }
    }
    /* A line of the with names the pin by its place, as restoring finds it. */
    for (size_t i = 0; i < node->as.node.body.count; i++) {
        const item *x = node->as.node.body.data[i];
        size_t place = SIZE_MAX;
        if (x->kind == NMF_ITEM_PORT && !x->as.port.pulse && !x->as.port.absent && x->as.port.lane == NMF_PORT_IN &&
            (slot_place(l, pins, x, NMF_SLOT_IN, &place) ? place == index
                                                          : nmf_text_equal(x->as.port.name.text, name))) {
            l->node = outer;
            l->node_body = outer_body;
            if (!x->as.port.value && !x->as.port.typeless) {
                /* A label/type/disabled-only line already names this pin; fill
                 * in its value (and type if absent) on an arena copy. */
                item *filled = nmf_arena_alloc(l->arena, sizeof(*filled));
                nmf_text_t type_text = x->as.port.type.name.text.size
                                           ? x->as.port.type.name.text
                                           : nmf_arena_text(l->arena, type_name, strlen(type_name));
                if (!filled || !type_text.data)
                    return false;
                *filled = *x;
                filled->as.port.value = (nmf_ast_expr_t *)value;
                if (!filled->as.port.type.name.text.size)
                    filled->as.port.type.name = (nmf_ast_name_t){.text = type_text, .span = span};
                node->as.node.body.data[i] = filled;
                return true;
            }
            /* A via may fill an explicit type-only add line. The value,
             * unlike the declaration, then comes from outside the node. */
            const nmf_ast_expr_t *previous = x->as.port.value;
            bool given = previous && (previous->span.begin < node->span.begin ||
                                      previous->span.begin >= node->span.end);
            if (given && value && nmf_ast_expr_equal(previous, value) &&
                guid_is(node_prototype(l, node), "63eb2b0c-27e2767e"))
                return true;
            return checked || reject(l, x->span, "the pin's value is given by a via statement too");
        }
    }
    l->node = outer;
    l->node_body = outer_body;
    item *line = nmf_arena_alloc(l->arena, sizeof(*line));
    item **body = nmf_arena_alloc(l->arena, (node->as.node.body.count + 1) * sizeof(*body));
    nmf_text_t type_text = nmf_arena_text(l->arena, type_name, strlen(type_name));
    if (!line || !body || !type_text.data)
        return false;
    line->kind = NMF_ITEM_PORT;
    line->span = span;
    line->as.port.lane = NMF_PORT_IN;
    line->as.port.name = (nmf_ast_name_t){.text = name, .span = span};
    line->as.port.type.name = (nmf_ast_name_t){.text = type_text, .span = span};
    line->as.port.value = (nmf_ast_expr_t *)value;
    /* A slot of the block is named by its block's name, as a label line. */
    nmf_slot_info_t own = {0};
    if (entry && !c->slot(c->user, entry, NMF_SLOT_IN, proto_idx, &own) && own.name)
        line->as.port.label = (nmf_ast_name_t){.text = word(own.name), .span = span};
    for (size_t i = 0; i < node->as.node.body.count; i++)
        body[i] = node->as.node.body.data[i];
    body[node->as.node.body.count] = line;
    item *editable = (item *)node;
    editable->as.node.body = (nmf_ast_items_t){body, node->as.node.body.count + 1};
    return true;
}
/* `node.pin[index]`, which the statement read before it showed the value. */
static nmf_ast_expr_t *pin_read(lowering *l, const item *node, size_t index, nmf_span_t span)
{
    nmf_ast_expr_t *e = nmf_arena_alloc(l->arena, sizeof(*e)), *i = nmf_arena_alloc(l->arena, sizeof(*i));
    nmf_ast_postfix_t *s = nmf_arena_alloc(l->arena, sizeof(*s));
    val *n = number(l->arena, index);
    if (!e || !i || !s || !n)
        return NULL;
    i->kind = NMF_EXPR_VALUE;
    i->span = span;
    i->as.value = n;
    s->kind = NMF_POSTFIX_PORT;
    s->as.port.lane = (nmf_ast_name_t){.text = word("pin"), .span = span};
    s->as.port.index = i;
    e->kind = NMF_EXPR_PATH;
    e->span = span;
    e->as.path.name = node->as.node.name;
    e->as.path.postfix = s;
    e->as.path.count = 1;
    return e;
}
/* An operand that shows a value moves it to the pin and reads the pin. */
static bool unfold_operand(lowering *l, const item *node, size_t index, nmf_ast_expr_t **operand)
{
    size_t position;
    if (!*operand || bound_pin(NULL, *operand, 0, &position).size)
        return true;
    nmf_ast_expr_t *read = pin_read(l, node, index, (*operand)->span);
    if (!read || !give_pin(l, node, index, *operand, (*operand)->span, false))
        return false;
    *operand = read;
    return true;
}
static bool unfold_block(lowering *l, nmf_ast_items_t items, nmf_ast_block_t body);
static bool unfold_stmt(lowering *l, nmf_ast_items_t items, const nmf_ast_stmt_t *s)
{
    for (size_t i = 0; i < s->then_count; i++)
        if (!unfold_block(l, items, s->thens[i].body))
            return false;
    nmf_ast_stmt_t *edit = (nmf_ast_stmt_t *)s;
    if (s->kind == NMF_STMT_LET && computation(NULL, s->as.let.value).node.size) {
        /* `let x = node.pin[k];` names the output of the node it reads. */
        nmf_ast_name_t name = s->as.let.name;
        nmf_ast_expr_t *value = s->as.let.value;
        if (s->as.let.type.text.data)
            return reject(l, s->as.let.type.span, "a let a node makes has the type of the node's output");
        memset(&edit->as, 0, sizeof(edit->as));
        edit->kind = NMF_STMT_ASSIGN;
        edit->as.assign.name = name;
        edit->as.assign.value = value;
        edit->as.assign.declares = true;
    }
    nmf_ast_expr_t **via = NULL, **first = NULL, **second = NULL;
    size_t indices[2] = {0, 1};
    switch (s->kind) {
    case NMF_STMT_IF:
        if (!unfold_block(l, items, s->as.branch.then) || !unfold_block(l, items, s->as.branch.otherwise))
            return false;
        via = &edit->as.branch.via;
        if (*via && s->as.branch.condition->kind == NMF_EXPR_BINARY) {
            first = &edit->as.branch.condition->as.binary.left;
            second = &edit->as.branch.condition->as.binary.right;
            indices[0] = 1, indices[1] = 2;
        } else if (*via)
            first = &edit->as.branch.condition;
        break;
    case NMF_STMT_CASE:
        for (size_t i = 0; i < s->as.select.arm_count; i++)
            if (!unfold_block(l, items, s->as.select.arms[i].body))
                return false;
        if (!unfold_block(l, items, s->as.select.fallback))
            return false;
        via = &edit->as.select.via;
        first = &edit->as.select.value;
        break;
    case NMF_STMT_ASSIGN: {
        via = &edit->as.assign.via;
        nmf_ast_expr_t *v = s->as.assign.value;
        /* An Op computes from its operands; any other node copies a value,
         * which may itself be written like a call, `vector2(0.5, 0)`. */
        const item *by = *via && (*via)->kind == NMF_EXPR_PATH && !(*via)->as.path.base
                             ? child_node(items, (*via)->as.path.name.text) : NULL;
        bool op = by && guid_is(node_prototype(l, by), "2d5d6d01-6a353eb0");
        if (!op)
            first = &edit->as.assign.value;
        else if (v && v->kind == NMF_EXPR_BINARY) {
            first = &v->as.binary.left;
            second = &v->as.binary.right;
        } else if (v && native_call(l->entry, v)) {
            nmf_ast_arguments_t args = v->as.path.postfix[v->as.path.count - 1].as.call;
            if (args.count > 2)
                return reject(l, v->span, "an Op takes at most two operands");
            first = args.count ? &args.items[0].value : NULL;
            second = args.count > 1 ? &args.items[1].value : NULL;
        } else
            return reject(l, v ? v->span : s->span, "an Op's statement computes from its operands");
        break;
    }
    default:
        return true;
    }
    if (!*via)
        return true;
    const item *node;
    size_t k = 0;
    bool plain = s->kind == NMF_STMT_ASSIGN && first == &edit->as.assign.value;
    if ((s->kind == NMF_STMT_ASSIGN && s->as.assign.compound) || !via_pin(l, items, *via, &node, &k) ||
        (!plain && (*via)->as.path.count))
        return reject(l, (*via)->span, "via names no child node with one input, or no input of one");
    if (plain)
        indices[0] = k;
    if ((first && !unfold_operand(l, node, indices[0], first)) ||
        (second && !unfold_operand(l, node, indices[1], second)))
        return false;
    /* A comparison gives its Test the operator, a case its switch the labels. */
    if (s->kind == NMF_STMT_IF && second) {
        uint64_t code = 0;
        for (uint64_t i = 1; i < sizeof(comparisons) / sizeof(*comparisons); i++)
            if (!strcmp(comparisons[i], s->as.branch.condition->as.binary.op))
                code = i;
        nmf_ast_expr_t *e = nmf_arena_alloc(l->arena, sizeof(*e));
        val *number = make(l->arena, NMF_VALUE_UNSIGNED, 0);
        if (!e || !number || !code)
            return e && number ? reject(l, s->span, "the comparison is not a Test's") : false;
        number->as.unsigned_integer = code;
        *e = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = s->span, .as.value = number};
        if (!give_pin(l, node, 0, e, s->span, true))
            return false;
    }
    for (size_t i = 0; s->kind == NMF_STMT_CASE && i < s->as.select.arm_count; i++) {
        const nmf_ast_case_arm_t *arm = s->as.select.arms + i;
        if (arm->label_count != 1)
            return reject(l, arm->body.count ? arm->body.items[0]->span : s->span, "a case arm has one label");
        if (!give_pin(l, node, i + 1, arm->labels[0], arm->labels[0]->span, true))
            return false;
    }
    *via = NULL;
    return true;
}
static bool unfold_block(lowering *l, nmf_ast_items_t items, nmf_ast_block_t body)
{
    for (size_t i = 0; i < body.count; i++)
        if (!unfold_stmt(l, items, body.items[i]))
            return false;
    return true;
}
static bool unfold_via(lowering *l, nmf_ast_items_t items, nmf_text_t path)
{
    nmf_text_t scope = l->scope;
    l->scope = path;
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        if (x->kind == NMF_ITEM_HANDLER && !unfold_block(l, items, x->as.handler.body))
            return false;
        if (x->kind != NMF_ITEM_GRAPH)
            continue;
        nmf_text_t inner = nmf_ref_join(l->arena, path, x->as.graph.name.text);
        if (!inner.data || !unfold_via(l, x->as.graph.items, inner))
            return false;
        l->scope = path;
    }
    l->scope = scope;
    return true;
}

/* Before anything reads them, give the slots of every native node, and the
 * locals holding its pins' constants, what its prototype says. A packed
 * node's binding names slots the source does not declare: the first pass
 * adds them, the second the local of each that a line gives a constant. */
static bool fill_slots(lowering *l, nmf_ast_t *a, nmf_ast_items_t items, nmf_text_t path, int pass)
{
    static const char *const classes[] = {"ParameterIn", "ParameterOut", "ParameterLocal"};
    const nmf_catalog_t *c = l->st->native_catalog;
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        bool graph = x->kind == NMF_ITEM_GRAPH;
        if (!graph && x->kind != NMF_ITEM_NODE)
            continue;
        nmf_text_t inner = nmf_ref_join(l->arena, path, graph ? x->as.graph.name.text : x->as.node.name.text);
        if (!inner.data)
            return false;
        if (graph) {
            nmf_text_t scope = l->scope;
            l->scope = inner;
            for (size_t j = 0; !pass && j < x->as.graph.items.count; j++)
                if (!fill_declared(l, x->as.graph.items.data[j]))
                    return false;
            l->scope = scope;
            if (!fill_slots(l, a, x->as.graph.items, inner, pass))
                return false;
            continue;
        }
        binding *entry = find(l, inner);
        const val *proto = node_prototype(l, x), *settings = entry ? get(entry->data, "settings") : NULL;
        bool packed = packed_binding(entry);
        if (packed && !proto)
            return reject(l, entry->data->span, "a packed binding for a node without a prototype");
        for (int kind = NMF_SLOT_IN; packed && !pass && kind < NMF_SLOT_KINDS; kind++) {
            const val *list = get(settings, slot_list((nmf_slot_kind_t)kind));
            each(j, list) {
                const val *v = at(list, j);
                if (!is(v, REF))
                    return reject(l, v->span, "expected a parameter's name");
                if (nmf_doc_index(l->source, v->as.text) == SIZE_MAX &&
                    !add_root(l, a, v->as.text, classes[kind - NMF_SLOT_IN], make(l->arena, NMF_VALUE_RECORD, 0),
                              v->span))
                    return false;
            }
        }
        nmf_prototype_info_t info;
        nmf_entry_t found = 0;
        if (!pass || !settings || !c || !c->slot || !describe_entry(c, proto, &info, &found))
            continue;
        nmf_text_t scope = l->scope;
        l->scope = path;
        nmf_entry_t outer_node = l->node;
        nmf_ast_items_t outer_body = l->node_body;
        l->node = found;
        l->node_body = x->as.node.body;
        for (int kind = NMF_SLOT_IN; kind < NMF_SLOT_KINDS; kind++) {
            const val *list = get(settings, slot_list((nmf_slot_kind_t)kind));
            each(j, list) {
                nmf_slot_info_t slot = {0};
                size_t own = own_place(l, (nmf_slot_kind_t)kind, j);
                if (c->slot(c->user, found, (nmf_slot_kind_t)kind, own, &slot))
                    break;
                size_t k = nmf_doc_index(l->source, at(list, j)->as.text);
                root *r = k == SIZE_MAX ? NULL : a->roots[k];
                /* A pin the source leaves out whose line gives a constant is
                 * fed by a local of its own, which it leaves out too. */
                if (packed && kind == NMF_SLOT_IN && r && !r->as.object.fields->as.record.count && slot.name &&
                    constant_line(l, x, slot.name, own)) {
                    nmf_buffer_t b = {0};
                    nmf_printf(&b, "%.*s#value", (int)r->name.text.size, r->name.text.data);
                    nmf_text_t name = b.failed ? (nmf_text_t){0} : nmf_arena_text(l->arena, b.data, b.size);
                    free(b.data);
                    val *direct = make(l->arena, NMF_VALUE_RECORD, 2), *f = make(l->arena, NMF_VALUE_RECORD, 1);
                    if (!name.data || !direct || !f ||
                        !add_root(l, a, name, "ParameterLocal", make(l->arena, NMF_VALUE_RECORD, 0), r->span))
                        return false;
                    put(direct, "source", ref(l->arena, name));
                    put(f, "direct", direct);
                    r->as.object.fields = f;
                }
                /* An Op that names its operation gives the two locals
                 * keeping its guid their values. */
                nmf_guid_t operation;
                if (kind == NMF_SLOT_LOCAL && (j == 1 || j == 2) && r && x->as.node.operation.text.data &&
                    !get(r->as.object.fields, "parameter") && named_operation(l, x, &operation)) {
                    uint32_t w = j == 1 ? operation.d1 : operation.d2;
                    val *given = make(l->arena, NMF_VALUE_RECORD, 1);
                    val *value = record_value(l->arena, NMF_GUID_INT, (const uint8_t *)&w, 4);
                    if (!given || !value)
                        return false;
                    put(given, "value", value);
                    if (!(r->as.object.fields = replaced(l->arena, r->as.object.fields, "parameter", given, NULL)))
                        return false;
                }
                /* A setting or local its line gives takes that value, not
                 * its default. */
                bool lined = (kind == NMF_SLOT_LOCAL || kind == NMF_SLOT_OUT) && slot.name &&
                             local_line(x, slot.name, kind == NMF_SLOT_OUT, slot.setting,
                                        kind == NMF_SLOT_LOCAL ? lane_place(c, found, own, slot.setting) : 0);
                if (!fill_slot(l, at(list, j), &slot, lined ? NMF_SLOT_IN : (nmf_slot_kind_t)kind))
                    return false;
                if (kind != NMF_SLOT_IN || !r)
                    continue;
                const val *source = get(get(r->as.object.fields, "direct"), "source");
                if (is(source, REF) && !fill_slot(l, source, &slot, NMF_SLOT_IN))
                    return false;
            }
        }
        l->node = outer_node;
        l->node_body = outer_body;
        l->scope = scope;
    }
    return true;
}

/* The local or output that feeds a packed node's pin from just before it:
 * one no packed node lists and object_order does not place. */
static size_t own_local(const nmf_ast_t *a, const root *pin, const bool *ordered, const bool *listed)
{
    const val *source = get(get(pin->as.object.fields, "direct"), "source");
    size_t k = is(source, REF) ? nmf_doc_index(a, source->as.text) : SIZE_MAX;
    return k != SIZE_MAX && (type(a->roots[k], "ParameterLocal") || type(a->roots[k], "ParameterOut")) &&
                   !ordered[k] && !listed[k]
               ? k
               : SIZE_MAX;
}
static bool run_add(lowering *l, root **sequence, size_t *length_of, root *r)
{
    if (!r || *length_of == l->count)
        return false;
    sequence[(*length_of)++] = r;
    return true;
}
/* A packed node's records, in the order they are saved. */
static bool run(lowering *l, nmf_ast_t *a, const packed_record *node, root **sequence, size_t *length_of, bool *placed,
                const bool *ordered, const bool *listed)
{
    const val *id = node->binding, *settings = get(id, "settings");
    for (int k = 0; k < 2; k++) {
        const val *ports = get(id, lane(k));
        each(i, ports) {
            if (get(at(ports, i), "index"))
                continue;
            packed_record key = {.symbol = get(at(ports, i), "symbol")->as.text};
            const packed_record *e = nmf_set_find(&l->packed, nmf_hash_text(key.symbol), &key);
            if (!run_add(l, sequence, length_of, e ? e->object : NULL))
                return reject(l, at(ports, i)->span, "a packed node's pulse is missing");
        }
    }
    for (int kind = NMF_SLOT_IN; kind <= NMF_SLOT_KINDS; kind++) {
        const val *list = kind < NMF_SLOT_KINDS ? get(settings, slot_list((nmf_slot_kind_t)kind)) : NULL;
        const val *one = kind == NMF_SLOT_KINDS ? get(settings, "target") : NULL;
        for (size_t j = 0; j < (one ? 1 : length(list)); j++) {
            const val *v = one ? one : at(list, j);
            size_t k = is(v, REF) ? nmf_doc_index(a, v->as.text) : SIZE_MAX;
            if (k != SIZE_MAX && ordered[k])
                continue; /* Saved elsewhere, where object_order puts it. */
            if (k == SIZE_MAX || placed[k])
                return reject(l, v->span, "a packed node's parameter is missing or placed twice");
            size_t own = kind == NMF_SLOT_IN || kind == NMF_SLOT_KINDS ? own_local(a, a->roots[k], ordered, listed)
                                                                      : SIZE_MAX;
            if (own != SIZE_MAX) {
                if (placed[own])
                    return reject(l, v->span, "a parameter feeds more than one packed pin");
                placed[own] = true;
                if (!run_add(l, sequence, length_of, a->roots[own]))
                    return reject(l, v->span, "inconsistent object order");
            }
            placed[k] = true;
            if (!run_add(l, sequence, length_of, a->roots[k]))
                return reject(l, v->span, "inconsistent object order");
        }
    }
    if (!run_add(l, sequence, length_of, node->object))
        return reject(l, id->span, "inconsistent object order");
    return true;
}
/* A packed node's records have the file IDs before its own, in turn: a
 * record without one has one less than the next record's. */
static bool number_run(lowering *l, const packed_record *node, root **records, size_t n)
{
    const val *last = get(node->binding, "id");
    if (!is(last, UNSIGNED) || !last->as.unsigned_integer)
        return reject(l, node->binding->span, "invalid packed node identity");
    uint64_t next = last->as.unsigned_integer + 1;
    for (size_t i = n; i-- > 0;) {
        root *r = records[i];
        const val *have = get(r->as.object.fields, "id");
        if (have) {
            if (!is(have, UNSIGNED) || !have->as.unsigned_integer)
                return reject(l, have->span, "invalid file ID");
            next = have->as.unsigned_integer;
            continue;
        }
        if (next <= 1)
            return reject(l, node->binding->span, "invalid packed node identity");
        uint64_t want = --next;
        val *n_id = make(l->arena, NMF_VALUE_UNSIGNED, 0), *f;
        if (!n_id)
            return false;
        n_id->as.unsigned_integer = want;
        f = make(l->arena, NMF_VALUE_RECORD, r->as.object.fields->as.record.count + 1);
        if (!f)
            return false;
        put(f, "id", n_id);
        for (size_t k = 0; k < r->as.object.fields->as.record.count; k++)
            f->as.record.fields[f->as.record.count++] = r->as.object.fields->as.record.fields[k];
        r->as.object.fields = f;
    }
    return true;
}

/* A lifted document keeps its nodes' editor layout in its `layout` field.
 * Put each node's parts back on the binding of the instance it names, and
 * leave the field out of the document written. */
static bool attach_layouts(lowering *l)
{
    const val *nodes = get(l->document->as.object.fields, "layout");
    if (!nodes)
        return true;
    val *ids = (val *)get(l->document->as.object.fields, "script_bindings");
    if (!is(nodes, ARRAY))
        return reject(l, nodes->span, "expected a layout of nodes");
    if (!is(ids, ARRAY))
        return reject(l, nodes->span, "layout without native bindings");
    val *rest = copy_except(l->arena, l->document->as.object.fields, (const char *[]){"layout", NULL}, 0);
    if (!rest)
        return false;
    l->document->as.object.fields = rest;
    each(i, nodes)
    {
        const val *node = at(nodes, i), *instance = get(node, "instance"), *parts = get(node, "parts");
        if (!is(node, RECORD) || node->as.record.count != 2 || !is(instance, REF) || !length(parts))
            return reject(l, node->span, "expected a node's instance and layout parts");
        size_t j = 0;
        for (; j < length(ids); j++) {
            const val *named = get(at(ids, j), "instance");
            if (is(named, REF) && nmf_text_equal(named->as.text, instance->as.text))
                break;
        }
        if (j == length(ids))
            return reject(l, instance->span, "layout of an unknown node");
        const val *b = at(ids, j);
        if (!is(b, RECORD) || get(b, "layout"))
            return reject(l, instance->span, "layout given twice");
        val *copy = make(l->arena, NMF_VALUE_RECORD, b->as.record.count + 1);
        if (!copy)
            return false;
        copy->span = b->span;
        memcpy(copy->as.record.fields, b->as.record.fields, b->as.record.count * sizeof(nmf_ast_field_t));
        copy->as.record.count = b->as.record.count;
        put(copy, "layout", parts);
        at(ids, j) = copy;
    }
    return true;
}

/* Bytes as a `bytes"…"` value. */
static val *bytes_value(lowering *l, const void *data, size_t size, nmf_span_t span)
{
    char *hex = nmf_arena_alloc(l->arena, size * 2 + 1);
    val *bytes = hex ? make(l->arena, NMF_VALUE_BYTES, 0) : NULL;
    if (!bytes)
        return NULL;
    for (size_t j = 0; j < size; j++) {
        uint8_t byte = ((const uint8_t *)data)[j];
        hex[2 * j] = "0123456789abcdef"[byte >> 4];
        hex[2 * j + 1] = "0123456789abcdef"[byte & 15];
    }
    hex[size * 2] = 0;
    bytes->span = span;
    bytes->as.text = (nmf_text_t){hex, size * 2};
    return bytes;
}
/* `name(argument)`, a call of a value constructor; NULL when memory runs
 * out. */
static nmf_ast_expr_t *value_call(nmf_arena_t *a, const char *name, val *argument, nmf_span_t span)
{
    nmf_ast_expr_t *arg = nmf_arena_alloc(a, sizeof(*arg));
    nmf_ast_expr_t *call = arg ? nmf_arena_alloc(a, sizeof(*call)) : NULL;
    nmf_ast_argument_t *args = call ? nmf_arena_alloc(a, sizeof(*args)) : NULL;
    nmf_ast_postfix_t *post = args ? nmf_arena_alloc(a, sizeof(*post)) : NULL;
    if (!post)
        return NULL;
    *arg = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = span, .as.value = argument};
    *args = (nmf_ast_argument_t){.value = arg};
    *post = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {args, 1}};
    *call = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .span = span};
    call->as.path.name = (nmf_ast_name_t){.text = {name, strlen(name)}, .span = span};
    call->as.path.postfix = post;
    call->as.path.count = 1;
    return call;
}
/* A script no binding restores stores a record literal as the sub-chunk
 * its value saves, and a string with zero bytes in it as the
 * bytes of the string and its end. */
static bool encode_records(lowering *l, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        item *x = items.data[i];
        if (x->kind == NMF_ITEM_NODE && !encode_records(l, x->as.node.body))
            return false;
        if ((x->kind == NMF_ITEM_GRAPH || x->kind == NMF_ITEM_STATE) && !encode_records(l, x->as.graph.items))
            return false;
        if (x->kind == NMF_ITEM_FSM && !encode_records(l, x->as.fsm.items))
            return false;
        if (x->kind == NMF_ITEM_GENERATE && !encode_records(l, x->as.generate.items))
            return false;
        if (x->kind == NMF_ITEM_DECLARATION && x->as.definition && x->as.definition->kind == NMF_ROOT_BLOCK &&
            !encode_records(l, x->as.definition->as.block.items))
            return false;
        nmf_ast_expr_t *e = x->kind == NMF_ITEM_PORT ? x->as.port.value : NULL;
        if (e && e->kind == NMF_EXPR_VALUE && is(e->as.value, STRING) &&
            memchr(e->as.value->as.text.data, 0, e->as.value->as.text.size) &&
            nmf_text_is(x->as.port.type.name.text, "string")) {
            const nmf_text_t text = e->as.value->as.text;
            val *bytes = bytes_value(l, text.data, text.size + 1, e->span);
            nmf_ast_expr_t *v = bytes ? nmf_arena_alloc(l->arena, sizeof(*v)) : NULL;
            if (!v)
                return false;
            *v = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = e->span, .as.value = bytes};
            x->as.port.value = v;
            continue;
        }
        if (!e || e->kind != NMF_EXPR_VALUE || !is(e->as.value, RECORD))
            continue;
        const state_kind *kind = state_kind_of(x->as.port.type.name.text);
        if (!kind)
            return reject(l, e->span, "a record is the value of a 2D Curve, a Collection or a Dependencies type only");
        val *state = state_record(l, kind, e->as.value);
        nmf_buffer_t chunk = {0};
        const char *why = NULL;
        if (!state)
            return false;
        /* The objects a Collection holds, by the numbers the document saves
         * them under: objects([N, ...]). */
        const val *held = kind->cls == COLLECTION_STATE ? get(e->as.value, "objects") : NULL;
        if (length(held)) {
            if (e->as.value->as.record.count != 1)
                return reject(l, e->span, "unexpected Collection field");
            val *ids = make(l->arena, NMF_VALUE_ARRAY, length(held));
            for (size_t k = 0; ids && k < length(held); k++) {
                /* An object the document declares, by its name there, or
                 * object(file_id: N). */
                const val *item = at(held, k), *id = NULL;
                uint32_t saved = is(item, EXPRESSION) ? nmf_selector_stored_id(nmf_selector_argument(
                                                            item->as.expression, "object"))
                                                      : 0;
                if (is(item, TYPE) && !item->as.type.qualifier.text.size)
                    id = get(source_fields(l, ref(l->arena, item->as.type.name.text)), "id");
                if (is(id, UNSIGNED) && id->as.unsigned_integer && id->as.unsigned_integer < UINT32_MAX)
                    saved = (uint32_t)id->as.unsigned_integer;
                if (!saved)
                    return reject(l, e->span, "a Collection holds objects the document saves, each "
                                              "by its name in the document or object(file_id: N)");
                push(ids, number(l->arena, saved));
            }
            if (!ids || ids->as.array.count != length(held) ||
                !(x->as.port.value = value_call(l->arena, "objects", ids, e->span)))
                return false;
            continue;
        }
        if (!nmf_indexed_state_chunk(state, &chunk, &why)) {
            free(chunk.data);
            return reject(l, e->span, why);
        }
        val *bytes = bytes_value(l, chunk.data, chunk.size, e->span);
        free(chunk.data);
        if (!bytes || !(x->as.port.value = value_call(l->arena, "subchunk", bytes, e->span)))
            return false;
    }
    return true;
}
/* The document's references to a new script's behaviors and pulses, by
 * the script's name, a path below it or a pulse: each different one becomes
 * a stand-in record, a Behavior or a BehaviorIO with an ID of its own, that
 * the compiler replaces once the script is built (nmf_ast_stub_t). */
typedef struct stubbing {
    lowering *l;
    root **scripts; /* The new ones. */
    size_t script_count;
    nmf_buffer_t *stubs, *referrers; /* Per script: nmf_ast_stub_t, uint32_t. */
    root **added;
    size_t added_count;
    uint64_t next_id;
    uint32_t referrer;
    bool failed;
} stubbing;

static root *stub_root(stubbing *s, nmf_text_t script, size_t n, uint32_t id, const nmf_ast_ref_port_t *port)
{
    nmf_arena_t *arena = s->l->arena;
    nmf_buffer_t name = {0};
    nmf_printf(&name, "%.*s stand-in %zu", (int)script.size, script.data, n);
    while (!name.failed && nmf_doc_index(s->l->source, (nmf_text_t){name.data, name.size}) != SIZE_MAX)
        nmf_append(&name, "'", 1);
    root *r = nmf_static_alloc(s->l->st, sizeof(*r));
    val *fields = make(arena, NMF_VALUE_RECORD, 3), *label = make(arena, NMF_VALUE_STRING, 0);
    val *behavior = port ? NULL : make(arena, NMF_VALUE_RECORD, 1);
    nmf_text_t symbol = name.failed ? (nmf_text_t){0} : nmf_arena_text(arena, name.data, name.size);
    free(name.data);
    if (!r || !fields || !label || (!port && !behavior) || !symbol.data)
        return NULL;
    label->as.text = port ? port->name : word("");
    memset(r, 0, sizeof(*r));
    r->kind = NMF_ROOT_OBJECT;
    r->name.text = symbol;
    r->as.object.type.name.text = word(port ? "BehaviorIO" : "Behavior");
    r->as.object.class_id = port ? 9 : 8;
    r->as.object.fields = fields;
    put(fields, "id", number(arena, id));
    put(fields, "name", label);
    if (port) {
        put(fields, "flags", number(arena, port->output ? 2 : 1));
    } else {
        put(behavior, "flags", number(arena, 0));
        put(fields, "behavior", behavior);
    }
    return fields->as.record.count == 3 ? r : NULL;
}

static void stub_refs(stubbing *s, val *v)
{
    if (s->failed)
        return;
    if (is(v, ARRAY)) {
        each(i, v) stub_refs(s, (val *)at(v, i));
        return;
    }
    if (is(v, RECORD)) {
        for (size_t i = 0; i < v->as.record.count; i++)
            stub_refs(s, v->as.record.fields[i].value);
        return;
    }
    if (!is(v, REF))
        return;
    nmf_text_t text = v->as.text;
    const char *dot = memchr(text.data, 0, text.size);
    nmf_text_t head = {text.data, dot ? (size_t)(dot - text.data) : text.size};
    size_t k = 0;
    while (k < s->script_count && !nmf_text_equal(s->scripts[k]->name.text, head))
        k++;
    if (k == s->script_count)
        return;
    nmf_text_t path = dot ? (nmf_text_t){dot + 1, text.size - head.size - 1} : (nmf_text_t){0};
    nmf_ast_stub_t *list = (nmf_ast_stub_t *)s->stubs[k].data;
    size_t n = s->stubs[k].size / sizeof(*list), i = 0;
    while (i < n && !(nmf_text_equal(list[i].path, path) && !list[i].port == !v->port &&
                      (!v->port || (list[i].port->output == v->port->output &&
                                    nmf_text_equal(list[i].port->name, v->port->name)))))
        i++;
    root *r = NULL;
    if (i == n) {
        if (s->next_id >= 0x80000000u) {
            s->failed = !reject(s->l, v->span, "no file ID is left for a stand-in record");
            return;
        }
        nmf_ast_stub_t stub = {(uint32_t)s->next_id++, path, v->port};
        r = stub_root(s, head, n, stub.file_id, v->port);
        root **grown = r ? realloc(s->added, (s->added_count + 1) * sizeof(*grown)) : NULL;
        if (!grown) {
            s->failed = true;
            return;
        }
        s->added = grown;
        s->added[s->added_count++] = r;
        nmf_append(&s->stubs[k], &stub, sizeof(stub));
    } else
        for (size_t j = 0; j < s->added_count && !r; j++) {
            const val *id = get(s->added[j]->as.object.fields, "id");
            if (id->as.unsigned_integer == list[i].file_id)
                r = s->added[j];
        }
    v->as.text = r->name.text;
    v->port = NULL;
    nmf_append(&s->referrers[k], &s->referrer, sizeof(s->referrer));
}

/* Stand-ins for the references the document's objects make to new
 * scripts, added after its other objects. */
static bool stub_scripts(lowering *l, nmf_ast_t *a, root *doc)
{
    stubbing state = {.l = l}, *s = &state;
    s->scripts = nmf_static_alloc(l->st, (a->root_count + 1) * sizeof(root *));
    if (!s->scripts)
        return false;
    for (size_t i = 0; i < a->root_count; i++)
        if (a->roots[i]->kind == NMF_ROOT_SCRIPT && !find(l, a->roots[i]->name.text))
            s->scripts[s->script_count++] = a->roots[i];
    if (!s->script_count)
        return true;
    const val *max = get(doc->as.object.fields, "max_id");
    s->next_id = is(max, UNSIGNED) ? max->as.unsigned_integer : 0;
    for (size_t i = 0; i < a->root_count; i++) {
        const val *id = a->roots[i]->kind == NMF_ROOT_OBJECT ? get(a->roots[i]->as.object.fields, "id") : NULL;
        if (is(id, UNSIGNED) && id->as.unsigned_integer > s->next_id)
            s->next_id = id->as.unsigned_integer;
    }
    s->next_id++;
    s->stubs = calloc(2 * s->script_count, sizeof(nmf_buffer_t));
    if (!s->stubs)
        return false;
    s->referrers = s->stubs + s->script_count;
    for (size_t i = 0; i < a->root_count && !s->failed; i++) {
        root *r = a->roots[i];
        const val *id = r != doc && r->kind == NMF_ROOT_OBJECT ? get(r->as.object.fields, "id") : NULL;
        if (!is(id, UNSIGNED))
            continue;
        s->referrer = (uint32_t)id->as.unsigned_integer;
        stub_refs(s, r->as.object.fields);
    }
    bool ok = !s->failed;
    for (size_t k = 0; ok && k < s->script_count; k++) {
        nmf_buffer_t *stubs = &s->stubs[k], *referrers = &s->referrers[k];
        root *script = s->scripts[k];
        ok = !stubs->failed && !referrers->failed;
        if (!ok || !stubs->size)
            continue;
        void *list = nmf_static_alloc(l->st, stubs->size), *ids = nmf_static_alloc(l->st, referrers->size);
        ok = list && ids;
        if (ok) {
            memcpy(list, stubs->data, stubs->size);
            memcpy(ids, referrers->data, referrers->size);
            script->as.script.stubs = list;
            script->as.script.stub_count = stubs->size / sizeof(nmf_ast_stub_t);
            script->as.script.referrers = ids;
            script->as.script.referrer_count = referrers->size / sizeof(uint32_t);
        }
    }
    if (ok && s->added_count) {
        root **roots = nmf_static_alloc(l->st, (a->root_count + s->added_count) * sizeof(*roots));
        val *top = number(l->arena, s->next_id - 1);
        ok = roots && top;
        for (size_t i = 0; ok && i < doc->as.object.fields->as.record.count; i++)
            if (nmf_text_is(doc->as.object.fields->as.record.fields[i].key, "max_id"))
                doc->as.object.fields->as.record.fields[i].value = top;
        if (ok) {
            memcpy(roots, a->roots, a->root_count * sizeof(*roots));
            memcpy(roots + a->root_count, s->added, s->added_count * sizeof(*roots));
            a->roots = roots;
            a->root_count += s->added_count;
        }
    }
    for (size_t k = 0; k < 2 * s->script_count; k++)
        free(s->stubs[k].data);
    free(s->stubs);
    free(s->added);
    return ok;
}

bool nmf_indexed_restore_scripts(nmf_static_t *st, nmf_ast_t *a, const nmf_ast_t *entry, root *doc, root ***scripts_out,
                                 size_t *count_out)
{
    lowering state = {.document = doc, .source = a, .entry = entry, .st = st, .arena = st->arena}, *l = &state;
    if (!attach_layouts(l))
        return false;
    const val *ids = get(doc->as.object.fields, "script_bindings");
    l->size = length(ids);
    if (ids && !l->size)
        return reject(l, doc->span, "expected nonempty script_bindings");
    l->scripts = nmf_static_alloc(st, (l->size + a->root_count) * sizeof(root *));
    if (!l->scripts)
        return false;
    l->bindings = nmf_static_alloc(st, (1 + l->size) * sizeof(binding));
    if (!l->bindings)
        return false;
    l->count = l->size;
    each(i, ids)
    {
        const val *id = at(ids, i), *name = get(id, "instance");
        /* A native node's name may come from its prototype. */
        if (!is(name, REF) || name->port || !get(id, "id") || !get(id, "symbol") || !get(id, "settings"))
            return reject(l, id->span, "missing instance or native identity");
        size_t expected = 4 + !!get(id, "index") + !!get(id, "name") + !!get(id, "activity") + !!get(id, "layout");
        const char *lists[] = {"inputs", "outputs", "routes"};
        for (size_t j = 0; j < 3; j++) {
            const val *list = get(id, lists[j]);
            if (!list)
                continue;
            if (!length(list))
                return reject(l, list->span, "expected nonempty binding list");
            l->count += length(list);
            expected++;
        }
        if (expected != id->as.record.count)
            return reject(l, id->span, "unexpected binding field");
        l->bindings[i] = (binding){.data = id, .name = name->as.text};
    }
    qsort(l->bindings, l->size, sizeof(binding), compare_bindings);
    for (size_t i = 1; i < l->size; i++)
        if (nmf_text_equal(l->bindings[i - 1].name, l->bindings[i].name))
            return reject(l, l->bindings[i].data->span, "duplicate instance binding");
    l->packed = (nmf_set_t){.arena = l->arena, .same = nmf_set_same_text};
    l->root_capacity = a->root_count;
    for (size_t i = 0; i < a->root_count; i++)
        if (a->roots[i]->kind == NMF_ROOT_SCRIPT && find(l, a->roots[i]->name.text) &&
            !saved_labels(l, a->roots[i]->as.script.items))
            return false;
    /* The first pass adds the records a packed node leaves out; via
     * assignments then give pins their lines before the second reads them. */
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0, n = a->root_count; i < n; i++) {
            if (pass && !i)
                for (size_t j = 0; j < a->root_count; j++)
                    if (a->roots[j]->kind == NMF_ROOT_SCRIPT && find(l, a->roots[j]->name.text) &&
                        !unfold_via(l, a->roots[j]->as.script.items, a->roots[j]->name.text))
                        return false;
            root *s = a->roots[i];
            if (s->kind != NMF_ROOT_SCRIPT || !find(l, s->name.text))
                continue;
            l->scope = s->name.text;
            for (size_t j = 0; !pass && j < s->as.script.items.count; j++)
                if (!fill_declared(l, s->as.script.items.data[j]))
                    return false;
            l->scope = (nmf_text_t){0};
            if (!fill_slots(l, a, s->as.script.items, s->name.text, pass))
                return false;
        }
    for (size_t i = 0; i < a->root_count && !st->failed; i++)
        if (a->roots[i]->kind == NMF_ROOT_SCRIPT && find(l, a->roots[i]->name.text))
            nmf_static_loops(st, a->roots[i]->as.script.items, false);
    if (st->failed || !stub_scripts(l, a, doc))
        return false;
    for (size_t i = 0; i < a->root_count; i++) {
        root *r = a->roots[i];
        if (r->kind == NMF_ROOT_OBJECT)
            l->count++;
        else if (r != doc && r->kind != NMF_ROOT_SCRIPT)
            return reject(l, r->span, "unexpected declaration");
    }
    l->objects = nmf_static_alloc(st, (l->count + 1) * sizeof(root *));
    if (!l->objects)
        return false;
    for (size_t i = 0; i < a->root_count; i++) {
        root *s = a->roots[i];
        if (s->kind != NMF_ROOT_SCRIPT || find(l, s->name.text))
            continue;
        if (nmf_doc_index(a, s->name.text) != i)
            return reject(l, s->span, "duplicate script name");
        size_t pos = nmf_doc_index(a, s->as.script.owner_symbol.text);
        if (pos == SIZE_MAX || a->roots[pos]->kind != NMF_ROOT_OBJECT)
            return reject(l, s->span, "missing script host");
        const val *host = get(a->roots[pos]->as.object.fields, "id");
        if (!is(host, UNSIGNED) || !host->as.unsigned_integer || host->as.unsigned_integer > UINT32_MAX)
            return reject(l, s->span, "invalid script host identity");
        root *add = nmf_static_alloc(st, sizeof(*add));
        if (!add)
            return false;
        *add = *s;
        add->as.script.native_host = (uint32_t)host->as.unsigned_integer;
        if (!encode_records(l, add->as.script.items))
            return false;
        l->scripts[l->script_count++] = add;
    }
    /* An empty scripts section fixes its position among the host's other
     * native sections. Its contents come exclusively from script ... on. */
    size_t hosted = 0, scripts = 0;
    for (size_t i = 0; i < a->root_count; i++) {
        root *r = a->roots[i];
        if (r->kind == NMF_ROOT_SCRIPT) {
            if (find(l, r->name.text))
                scripts++;
            continue;
        }
        if (r->kind != NMF_ROOT_OBJECT)
            continue;
        const val *slot = get(r->as.object.fields, "scripts");
        if (!slot || !ids)
            continue;
        if (!is(slot, ARRAY) || length(slot))
            return reject(l, slot->span, "expected an empty scripts section");
        size_t count = 0;
        for (size_t j = 0; j < a->root_count; j++) {
            root *s = a->roots[j];
            if (s->kind == NMF_ROOT_SCRIPT && find(l, s->name.text) &&
                nmf_text_equal(s->as.script.owner_symbol.text, r->name.text))
                count++;
        }
        if (!count)
            continue;
        val *list = make(l->arena, NMF_VALUE_ARRAY, count);
        val *f = copy_except(l->arena, r->as.object.fields, (const char *[]){NULL}, 0);
        if (!f || !list)
            return false;
        for (size_t j = 0; j < f->as.record.count; j++)
            if (f->as.record.fields[j].value == slot)
                f->as.record.fields[j].value = list;
        r->as.object.fields = f;
        for (size_t j = 0; j < a->root_count; j++) {
            root *s = a->roots[j];
            if (s->kind != NMF_ROOT_SCRIPT || !find(l, s->name.text) ||
                !nmf_text_equal(s->as.script.owner_symbol.text, r->name.text))
                continue;
            const nmf_ast_attribute_t *state = nmf_ast_attribute(s, "behavior_state");
            if (s->attribute_count > (state != NULL))
                return reject(l, s->span, "unexpected script attributes");
            const val *id = restore(l, s->name.text, s->as.script.items, NULL, true,
                                    state ? state->value : NULL, s->span);
            if (!id)
                return false;
            push(list, (val *)id);
            hosted++;
        }
    }
    if (l->constants)
        for (size_t i = 0; i < a->root_count; i++) {
            root *r = a->roots[i];
            if (!type(r, "ParameterOut"))
                continue;
            const val *dest = get(r->as.object.fields, "destinations");
            each(j, dest)
            {
                const val *v = at(dest, j);
                size_t k = is(v, REF) ? nmf_doc_index(a, v->as.text) : SIZE_MAX;
                if (k != SIZE_MAX && l->constants[k])
                    return reject(l, v->span, "case parameter has a writer");
            }
        }
    if (hosted != scripts)
        return reject(l, doc->span, "script owner missing or lacks scripts section");
    for (size_t j = 0; j < l->size; j++)
        if (!l->bindings[j].used)
            return reject(l, l->bindings[j].data->span, "unused instance binding");
    for (size_t i = 0; i < a->root_count; i++)
        if (a->roots[i] != doc && outside_behaviors(a->roots[i]))
            bind_scripts(l, (val *)a->roots[i]->as.object.fields);
    /* Objects fill the remaining places in object_order, then any it does
     * not name in the order they are declared. A packed node there stands
     * for its records, together: its pulses, each pin after the local of
     * its own that feeds it, its outputs, locals and target, then itself. */
    const val *order = get(doc->as.object.fields, "object_order");
    size_t total = a->root_count + 1;
    bool *placed = nmf_static_alloc(l->st, 3 * total * sizeof(bool));
    root **sequence = nmf_static_alloc(l->st, (l->count + 1) * sizeof(root *));
    if (!placed || !sequence)
        return false;
    memset(placed, 0, 3 * total * sizeof(bool));
    bool *ordered = placed + total, *listed = ordered + total;
    if (order && !is(order, ARRAY))
        return reject(l, order->span, "expected a list of objects");
    each(i, order) {
        const val *v = at(order, i);
        size_t k = is(v, REF) ? nmf_doc_index(a, v->as.text) : SIZE_MAX;
        if (k != SIZE_MAX)
            ordered[k] = true;
    }
    for (size_t i = 0; i < l->size; i++) {
        const val *settings = get(l->bindings[i].data, "settings");
        for (int kind = NMF_SLOT_IN; packed_binding(l->bindings + i) && kind <= NMF_SLOT_KINDS; kind++) {
            const val *list = kind < NMF_SLOT_KINDS ? get(settings, slot_list((nmf_slot_kind_t)kind)) : NULL;
            const val *one = kind == NMF_SLOT_KINDS ? get(settings, "target") : NULL;
            for (size_t j = 0; j < (one ? 1 : length(list)); j++) {
                const val *v = one ? one : at(list, j);
                size_t k = is(v, REF) ? nmf_doc_index(a, v->as.text) : SIZE_MAX;
                if (k != SIZE_MAX)
                    listed[k] = true;
            }
        }
    }
    size_t pos = 0, named = length(order), length_of = 0;
    for (size_t i = 0; i < named + a->root_count; i++) {
        root *r;
        if (i < named) {
            const val *v = at(order, i);
            size_t k = is(v, REF) ? nmf_doc_index(a, v->as.text) : SIZE_MAX;
            const packed_record *node = NULL;
            if (k == SIZE_MAX && is(v, REF)) {
                packed_record key = {.symbol = v->as.text};
                node = nmf_set_find(&l->packed, nmf_hash_text(key.symbol), &key);
            }
            if (node && node->binding) {
                size_t start = length_of;
                if (!run(l, a, node, sequence, &length_of, placed, ordered, listed))
                    return false;
                if (!number_run(l, node, sequence + start, length_of - start))
                    return false;
                continue;
            }
            if (k == SIZE_MAX || a->roots[k]->kind != NMF_ROOT_OBJECT || placed[k])
                return reject(l, v->span, "object_order names a missing or repeated object");
            placed[k] = true;
            r = a->roots[k];
        } else {
            r = a->roots[i - named];
            if (r->kind != NMF_ROOT_OBJECT || placed[i - named])
                continue;
            if (listed[i - named])
                return reject(l, r->span, "a packed node's parameter outside its node");
        }
        if (length_of == l->count)
            return reject(l, doc->span, "inconsistent object order");
        sequence[length_of++] = r;
    }
    for (size_t i = 0; i < length_of; i++) {
        while (pos < l->count && l->objects[pos])
            pos++;
        if (pos == l->count)
            return reject(l, doc->span, "inconsistent object order");
        l->objects[pos++] = sequence[i];
    }
    for (size_t j = 0; j < l->count; j++)
        if (!l->objects[j])
            return reject(l, doc->span, "missing object");
    if (l->retired_count)
        for (size_t j = 0; j < l->count; j++) {
            root *r = l->objects[j];
            if (r && type(r, "Behavior") && !prune_layout(l, r))
                return false;
        }
    doc->as.object.fields =
        copy_except(l->arena, doc->as.object.fields, (const char *[]){"script_bindings", "object_order", NULL}, 0);
    if (!doc->as.object.fields)
        return false;
    size_t kept = 0;
    for (size_t i = 0; i < l->count; i++)
        if (l->objects[i] != doc)
            l->objects[kept++] = l->objects[i];
    l->count = kept;
    *scripts_out = l->scripts;
    *count_out = l->script_count;
    l->objects[l->count] = doc;
    a->root_count = l->count + 1;
    a->roots = l->objects;
    return true;
}
