/* Questions the file adapter asks about a JSON tree. They go away with the
 * JSON tree itself. */
#include "behavior.h"

#include <string.h>

static yyjson_mut_val *get(yyjson_mut_val *v, const char *k)
{
    return yyjson_mut_obj_get(v, k);
}
static const char *str(yyjson_mut_val *v, const char *k)
{
    return yyjson_mut_get_str(get(v, k));
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static bool is(yyjson_mut_val *v, const char *k)
{
    return eq(str(v, "kind"), k);
}
bool flow_rtl_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if (is(v, "reg") || is(v, "on") || is(v, "lifecycle") ||
                                               is(v, "fsm")) return true;
    return false;
}
static bool has_rtl(yyjson_mut_val *items, unsigned depth)
{
    if (depth > 33 || flow_rtl_items(items))
        return true;
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if (get(v, "items") &&
                                               has_rtl(get(v, "items"), depth + 1)) return true;
    return false;
}
bool flow_rtl_source(yyjson_mut_doc *doc)
{
    return has_rtl(yyjson_mut_doc_get_root(doc), 0);
}
static bool array_action(yyjson_mut_val *v)
{
    return get(v, "args") && (eq(str(v, "name"), "read") || eq(str(v, "name"), "write"));
}
bool flow_rtl_effect_syntax(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "extern_array") || is(v, "replace") || is(v, "if_let") || is(v, "call") ||
            (is(v, "let") && (array_action(get(v, "value")) || eq(str(v, "name"), "_"))) ||
            flow_rtl_effect_syntax(get(v, "items")) || flow_rtl_effect_syntax(get(v, "body")) ||
            flow_rtl_effect_syntax(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_effect_syntax(get(arm, "body"))) return true;
    }
    return false;
}
bool flow_rtl_source_effects(yyjson_mut_doc *doc)
{
    return flow_rtl_effect_syntax(yyjson_mut_doc_get_root(doc));
}
static bool flow_rtl_frame_event(yyjson_mut_val *event)
{
    return yyjson_mut_obj_size(event) == 1 && eq(str(event, "name"), "frame");
}
static bool flow_rtl_frame_port(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n,
                           v) if (is(v, "in") && eq(str(v, "name"), "frame")) return true;
    return false;
}
bool flow_rtl_timed_items(yyjson_mut_val *items)
{
    bool legacy_pulse = flow_rtl_frame_port(items);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "after") || is(v, "cancel") ||
            (!legacy_pulse && is(v, "on") && flow_rtl_frame_event(get(v, "event"))) ||
            flow_rtl_timed_items(get(v, "items")) || flow_rtl_timed_items(get(v, "body")) ||
            flow_rtl_timed_items(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_timed_items(get(arm, "body"))) return true;
    }
    return false;
}
static bool time_syntax(yyjson_mut_val *v, unsigned depth)
{
    /* The type checker has a smaller expression limit. Bound the scan even
     * for rejected expressions with a long left-associative operator chain. */
    if (depth > 128)
        return false;
    if (yyjson_mut_obj_size(v) == 1 && get(v, "$time"))
        return true;
    yyjson_mut_val *value = get(v, "value");
    if (is(v, "after") && !(eq(str(value, "name"), "frames") && get(value, "args")))
        return true;
    if ((is(v, "reg") || is(v, "let") || is(v, "const")) && eq(str(v, "type"), "time"))
        return true;
    size_t i, n;
    yyjson_mut_val *item, *key;
    yyjson_mut_arr_foreach(v, i, n, item) if (time_syntax(item, depth + 1)) return true;
    yyjson_mut_obj_foreach(v, i, n, key, item) if (time_syntax(item, depth + 1)) return true;
    return false;
}
bool flow_rtl_time_items(yyjson_mut_val *items)
{
    if (flow_rtl_items(items))
        return time_syntax(items, 0);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n,
                           v) if (flow_rtl_time_items(get(v, "items")) ||
                                  (is(v, "replace") && time_syntax(get(v, "body"), 0))) return true;
    return false;
}
static bool flow_rtl_subscription(yyjson_mut_val *event)
{
    const char *name = str(event, "name");
    return get(event, "args") && (eq(name, "message") || eq(name, "all"));
}
bool flow_rtl_event_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if ((is(v, "on") && flow_rtl_subscription(get(v, "event"))) ||
                                               flow_rtl_event_items(get(v, "items"))) return true;
    return false;
}
static bool any_event(yyjson_mut_val *event)
{
    return get(event, "args") && eq(str(event, "name"), "any");
}
bool flow_rtl_any_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if ((is(v, "on") && any_event(get(v, "event"))) ||
                                               flow_rtl_any_items(get(v, "items"))) return true;
    return false;
}
static flow_event_kind_t edge_kind(yyjson_mut_val *event)
{
    const char *name = str(event, "name");
    if (get(event, "args")) {
        if (eq(name, "rise"))
            return FLOW_EVENT_RISE;
        if (eq(name, "fall"))
            return FLOW_EVENT_FALL;
        if (eq(name, "change"))
            return FLOW_EVENT_CHANGE;
    }
    return FLOW_EVENT_MESSAGE;
}
static const char *flow_rtl_first_edge(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        yyjson_mut_val *event = get(v, "event");
        if (is(v, "on") && flow_event_is_edge(edge_kind(event)))
            return str(event, "name");
        const char *nested = flow_rtl_first_edge(get(v, "items"));
        if (nested)
            return nested;
    }
    return NULL;
}
bool flow_rtl_edge_items(yyjson_mut_val *items)
{
    return flow_rtl_first_edge(items) != NULL;
}
bool flow_rtl_fsm_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "fsm") || is(v, "state") || is(v, "enter") || is(v, "exit") || is(v, "goto") ||
            flow_rtl_fsm_items(get(v, "items")) || flow_rtl_fsm_items(get(v, "body")) ||
            flow_rtl_fsm_items(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_fsm_items(get(arm, "body"))) return true;
    }
    return false;
}
static bool wall_duration(yyjson_mut_val *v)
{
    return eq(str(v, "name"), "wall") && get(v, "args");
}
bool flow_rtl_wall_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if ((is(v, "after") && wall_duration(get(v, "value"))) ||
            flow_rtl_wall_items(get(v, "items")) || flow_rtl_wall_items(get(v, "body")) ||
            flow_rtl_wall_items(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_wall_items(get(arm, "body"))) return true;
    }
    return false;
}
static bool entity_syntax(yyjson_mut_val *v, unsigned depth)
{
    if (depth > 128)
        return false;
    if (is(v, "extern_object") || (is(v, "in") && eq(str(v, "type"), "time")) ||
        eq(str(v, "type"), "vec3") || (get(v, "args") &&
            (eq(str(v, "name"), "vec3") || eq(str(v, "name"), "GetPosition"))) ||
        (is(v, "node") && (eq(str(v, "prototype"), "Translate") ||
                          eq(str(v, "prototype"), "Set Position"))))
        return true;
    size_t i, n;
    yyjson_mut_val *item, *key;
    yyjson_mut_arr_foreach(v, i, n, item) if (entity_syntax(item, depth + 1)) return true;
    yyjson_mut_obj_foreach(v, i, n, key, item) if (entity_syntax(item, depth + 1)) return true;
    return false;
}
bool flow_rtl_entity_items(yyjson_mut_val *items)
{
    if (flow_rtl_items(items))
        return entity_syntax(items, 0);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
        if (flow_rtl_entity_items(get(v, "items")))
            return true;
    return false;
}
static bool static_selector(yyjson_mut_val *v, unsigned depth)
{
    if (depth > 64)
        return true;
    if (get(v, "expr") || get(v, "access") || eq(str(v, "name"), "str"))
        return true;
    size_t i, n;
    yyjson_mut_val *item, *key;
    if (yyjson_mut_is_arr(v)) {
        yyjson_mut_arr_foreach(v, i, n, item) if (static_selector(item, depth + 1)) return true;
    }
    if (yyjson_mut_is_obj(v)) {
        yyjson_mut_obj_foreach(v, i, n, key,
                               item) if (static_selector(item, depth + 1)) return true;
    }
    return false;
}
bool flow_source_uses_templates(yyjson_mut_doc *doc)
{
    if (flow_rtl_source(doc) || flow_rtl_source_effects(doc))
        return true;
    /* A structural shorthand requires elaboration too. */
    yyjson_mut_val *roots = yyjson_mut_doc_get_root(doc);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(roots, i, n,
                           v) if (is(v, "module") || is(v, "const") || is(v, "import")) return true;
    /* bounded recursive walk */
    yyjson_mut_val *stack[8192];
    size_t count = 0;
    stack[count++] = roots;
    while (count) {
        yyjson_mut_val *a = stack[--count], *x;
        size_t j, m;
        yyjson_mut_arr_foreach(a, j, m, x)
        {
            if (is(x, "generate") || is(x, "const") || is(x, "local") || is(x, "setting") ||
                is(x, "target") || (get(x, "type") && (is(x, "in") || is(x, "out"))) ||
                (is(x, "node") && !eq(str(x, "prototype"), "Nop")) ||
                (is(x, "node") && (!get(x, "items") || get(x, "arguments"))) ||
                static_selector(get(x, "selector"), 0) || static_selector(get(x, "from"), 0) ||
                static_selector(get(x, "to"), 0) || static_selector(get(x, "value"), 0))
                return true;
            if (get(x, "items")) {
                if (count == 8192)
                    return true;
                stack[count++] = get(x, "items");
            }
        }
    }
    return false;
}
/* Scoped declaration names are compiler output, never a user-supplied shortcut
 * into another generator's ownership. Prototype name literals are unaffected. */
nemoflow_status_t flow_core_names_valid(yyjson_mut_doc *doc, nemoflow_diagnostic_t *r)
{
    yyjson_mut_val *stack[8192];
    bool labels[8192] = {0};
    size_t count = 0;
    stack[count++] = yyjson_mut_doc_get_root(doc);
    while (count) {
        --count;
        bool literal_labels = labels[count];
        yyjson_mut_val *items = stack[count], *v;
        size_t i, n;
        yyjson_mut_arr_foreach(items, i, n, v)
        {
            const char *name = str(v, "name");
            if (!literal_labels && str(v, "kind") && !is(v, "delete_region") && !is(v, "delete") &&
                !is(v, "connect") && name &&
                (strchr(name, '.') || strchr(name, '[') || strchr(name, ']')))
                return flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                                  "E_FLOW_STATIC: scoped declaration names are reserved for "
                                  "compiler elaboration");
            if (get(v, "items")) {
                if (count == 8192)
                    return flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                                      "E_FLOW_STATIC: declaration scope limit exceeded");
                labels[count] = is(v, "node");
                stack[count++] = get(v, "items");
            }
        }
    }
    return NEMOFLOW_OK;
}
