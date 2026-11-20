/* Static elaboration has no engine, file writes, or edit transactions. */
#include "behavior.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <float.h>

enum { EXPAND_LIMIT = 8192, MODULE_LIMIT = 64, STATIC_BINDINGS = 256, STATIC_DEPTH = 32 };
typedef struct binding {
    const char *name;
    yyjson_mut_val *value, *definition;
    const char *type;
    bool resolving;
} binding_t;
typedef struct environment {
    struct environment *parent;
    binding_t values[STATIC_BINDINGS];
    size_t count, unit;
} environment_t;
typedef struct symbols {
    struct symbols *parent;
    const char *prefix;
    const char *names[STATIC_BINDINGS];
    size_t count;
} symbols_t;
typedef struct module_definition {
    yyjson_mut_val *decl;
    size_t unit;
} module_definition_t;
typedef struct expansion {
    yyjson_mut_doc *doc;
    module_definition_t modules[MODULE_LIMIT];
    size_t modules_count, work, copied_bytes;
    const flow_frontend_catalog_t *catalog;
    const flow_sources_t *sources;
    environment_t *globals;
    const module_definition_t *stack[STATIC_DEPTH];
    size_t depth;
    nemoflow_diagnostic_t *report;
    nemoflow_status_t status;
} expansion_t;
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
static yyjson_mut_val *error(expansion_t *e, const char *s)
{
    if (e->status == NEMOFLOW_OK)
        e->status = flow_core_error(e->report, NEMOFLOW_INVALID_SOURCE, "E_FLOW_STATIC: %s", s);
    return NULL;
}
static size_t static_bytes(yyjson_mut_val *v, unsigned depth)
{
    if (depth > 64)
        return 64u * 1024u * 1024u + 1;
    if (yyjson_mut_is_str(v))
        return yyjson_mut_get_len(v);
    size_t sum = 0, i, n;
    yyjson_mut_val *item, *key;
    if (yyjson_mut_is_arr(v)) {
        yyjson_mut_arr_foreach(v, i, n, item)
        {
            sum += static_bytes(item, depth + 1);
            if (sum > 64u * 1024u * 1024u)
                return sum;
        }
    } else if (yyjson_mut_is_obj(v)) {
        yyjson_mut_obj_foreach(v, i, n, key, item)
        {
            sum += yyjson_mut_get_len(key) + static_bytes(item, depth + 1);
            if (sum > 64u * 1024u * 1024u)
                return sum;
        }
    }
    return sum;
}
static yyjson_mut_val *copy(expansion_t *e, yyjson_mut_val *v)
{
    size_t bytes = static_bytes(v, 0);
    if (bytes > 64u * 1024u * 1024u - e->copied_bytes)
        return error(e, "static expansion byte budget exceeded");
    e->copied_bytes += bytes;
    yyjson_mut_val *r = yyjson_mut_val_mut_copy(e->doc, v);
    if (!r)
        error(e, "allocation failed");
    return r;
}
static bool charge(expansion_t *e)
{
    if (++e->work > EXPAND_LIMIT) {
        error(e, "elaboration work/item limit exceeded");
        return false;
    }
    return e->status == NEMOFLOW_OK;
}
static yyjson_mut_val *find(environment_t *v, const char *name)
{
    for (; v; v = v->parent)
        for (size_t i = 0; i < v->count; ++i)
            if (eq(v->values[i].name, name))
                return v->values[i].value;
    return NULL;
}
static bool bind(expansion_t *e, environment_t *v, const char *name, yyjson_mut_val *value)
{
    for (size_t i = 0; i < v->count; ++i)
        if (eq(v->values[i].name, name)) {
            error(e, "duplicate constant/template binding");
            return false;
        }
    if (v->count == STATIC_BINDINGS || !name || !value) {
        error(e, "invalid or excessive static bindings");
        return false;
    }
    v->values[v->count++] = (binding_t){.name = name, .value = value};
    return true;
}
static bool number(yyjson_mut_val *v, int64_t *out)
{
    if (!yyjson_mut_is_int(v))
        return false;
    if (yyjson_mut_is_uint(v) && yyjson_mut_get_uint(v) > INT32_MAX)
        return false;
    *out = yyjson_mut_get_sint(v);
    return *out >= INT32_MIN && *out <= INT32_MAX;
}
static yyjson_mut_val *integer_value(expansion_t *e, int64_t n)
{
    if (n < INT32_MIN || n > INT32_MAX)
        return error(e, "int32 constant overflow");
    return n < 0 ? yyjson_mut_sint(e->doc, n) : yyjson_mut_uint(e->doc, (uint64_t)n);
}
static yyjson_mut_val *eval(expansion_t *, environment_t *, yyjson_mut_val *, unsigned);
static bool entity_binding(yyjson_mut_val *v)
{
    yyjson_mut_val *args = get(v, "args");
    yyjson_mut_val *arg = yyjson_mut_arr_get(args, 0);
    const char *name = yyjson_mut_get_str(arg);
    return yyjson_mut_obj_size(v) == 2 && eq(str(v, "name"), "object") &&
           yyjson_mut_arr_size(args) == 1 && name && *name && strlen(name) == yyjson_mut_get_len(arg);
}
static bool typed(expansion_t *, const char *, yyjson_mut_val *);
static bool declare_constant(expansion_t *e, environment_t *env, yyjson_mut_val *decl)
{
    if (!bind(e, env, str(decl, "name"), get(decl, "value")))
        return false;
    binding_t *b = &env->values[env->count - 1];
    b->definition = b->value;
    b->value = NULL;
    b->type = str(decl, "type");
    return true;
}
static yyjson_mut_val *resolve(expansion_t *e, environment_t *env, const char *name, unsigned depth)
{
    for (; env; env = env->parent)
        for (size_t i = 0; i < env->count; ++i) {
            binding_t *b = &env->values[i];
            if (!eq(b->name, name))
                continue;
            if (b->value)
                return b->value;
            if (b->resolving)
                return error(e, "cyclic constant dependency");
            b->resolving = true;
            yyjson_mut_val *value = eval(e, env, b->definition, depth + 1);
            b->resolving = false;
            if (!value || !typed(e, b->type, value))
                return NULL;
            b->value = value;
            return value;
        }
    return error(e, "unbound/nonconstant static value");
}

static yyjson_mut_val *time_literal(yyjson_mut_val *v)
{
    yyjson_mut_val *ms = get(v, "$time");
    return yyjson_mut_obj_size(v) == 1 && yyjson_mut_is_real(ms) ? ms : NULL;
}
static yyjson_mut_val *static_time(expansion_t *e, double ms)
{
    if (ms < -FLT_MAX || ms > FLT_MAX)
        return error(e, "static time overflow");
    yyjson_mut_val *v = yyjson_mut_obj(e->doc);
    if (!v || !yyjson_mut_obj_add_real(e->doc, v, "$time", (float)ms))
        return error(e, "cannot allocate static time value");
    return v;
}
static yyjson_mut_val *binary(expansion_t *e, environment_t *env, yyjson_mut_val *v, unsigned depth)
{
    const char *op = str(v, "op");
    yyjson_mut_val *a = eval(e, env, get(v, "left"), depth + 1);
    if (!a)
        return NULL;
    if (eq(op, "&&") || eq(op, "||")) {
        if (!yyjson_mut_is_bool(a))
            return error(e, "logical operands must be bool");
        bool x = yyjson_mut_get_bool(a);
        if ((eq(op, "&&") && !x) || (eq(op, "||") && x))
            return copy(e, a);
        yyjson_mut_val *b = eval(e, env, get(v, "right"), depth + 1);
        if (!yyjson_mut_is_bool(b))
            return error(e, "logical operands must be bool");
        return copy(e, b);
    }
    yyjson_mut_val *b = eval(e, env, get(v, "right"), depth + 1);
    if (!b)
        return NULL;
    yyjson_mut_val *a_ms = time_literal(a), *b_ms = time_literal(b);
    if (a_ms || b_ms) {
        if (!a_ms || !b_ms)
            return error(e, "static time operators require two time operands");
        double x = (float)yyjson_mut_get_real(a_ms), y = (float)yyjson_mut_get_real(b_ms);
        if (eq(op, "+") || eq(op, "-"))
            return static_time(e, eq(op, "+") ? x + y : x - y);
        if (eq(op, "=="))
            return yyjson_mut_bool(e->doc, x == y);
        if (eq(op, "!="))
            return yyjson_mut_bool(e->doc, x != y);
        if (eq(op, "<"))
            return yyjson_mut_bool(e->doc, x < y);
        if (eq(op, "<="))
            return yyjson_mut_bool(e->doc, x <= y);
        if (eq(op, ">"))
            return yyjson_mut_bool(e->doc, x > y);
        if (eq(op, ">="))
            return yyjson_mut_bool(e->doc, x >= y);
        return error(e, "unsupported static time operator");
    }
    if (eq(op, "+") && yyjson_mut_is_str(a) && yyjson_mut_is_str(b)) {
        flow_buffer_t text = {0};
        flow_append(&text, yyjson_mut_get_str(a), yyjson_mut_get_len(a));
        flow_append(&text, yyjson_mut_get_str(b), yyjson_mut_get_len(b));
        yyjson_mut_val *r = !text.failed && text.size <= 65536
                                ? yyjson_mut_strncpy(e->doc, text.data, text.size)
                                : NULL;
        free(text.data);
        return r ? r : error(e, "static string limit exceeded");
    }
    int64_t x = 0, y = 0;
    bool ints = number(a, &x) && number(b, &y);
    if (eq(op, "==") || eq(op, "!=")) {
        bool same = (ints || (yyjson_mut_is_str(a) && yyjson_mut_is_str(b)) ||
                     (yyjson_mut_is_bool(a) && yyjson_mut_is_bool(b)));
        if (!same)
            return error(e, "equality requires scalar operands of the same type");
        bool equal = ints ? x == y : yyjson_mut_equals(a, b);
        return yyjson_mut_bool(e->doc, eq(op, "==") ? equal : !equal);
    }
    if (!ints)
        return error(e, "operator requires int32 operands");
    if (eq(op, "+"))
        return integer_value(e, x + y);
    if (eq(op, "-"))
        return integer_value(e, x - y);
    if (eq(op, "*"))
        return integer_value(e, x * y);
    if (eq(op, "/") || eq(op, "%")) {
        if (!y)
            return error(e, "division by zero");
        if (x == INT32_MIN && y == -1)
            return error(e, "int32 constant overflow");
        return integer_value(e, eq(op, "/") ? x / y : x % y);
    }
    if (eq(op, "<"))
        return yyjson_mut_bool(e->doc, x < y);
    if (eq(op, ">"))
        return yyjson_mut_bool(e->doc, x > y);
    if (eq(op, "<="))
        return yyjson_mut_bool(e->doc, x <= y);
    if (eq(op, ">="))
        return yyjson_mut_bool(e->doc, x >= y);
    return error(e, "unknown static operator");
}
static yyjson_mut_val *eval(expansion_t *e, environment_t *env, yyjson_mut_val *v, unsigned depth)
{
    if (!v || e->status != NEMOFLOW_OK)
        return NULL;
    if (depth > 64 || !charge(e))
        return error(e, "static expression cost/depth limit exceeded");
    if (yyjson_mut_is_int(v)) {
        int64_t n;
        if (!number(v, &n))
            return error(e, "int32 literal overflow");
        return copy(e, v);
    }
    if (yyjson_mut_is_str(v)) {
        if (memchr(yyjson_mut_get_str(v), 0, yyjson_mut_get_len(v)))
            return error(e, "embedded NUL in static string");
        return copy(e, v);
    }
    if (yyjson_mut_is_real(v) || yyjson_mut_is_bool(v) || yyjson_mut_is_null(v) ||
        get(v, "$bytes") || time_literal(v))
        return copy(e, v);
    if (yyjson_mut_is_arr(v)) {
        yyjson_mut_val *a = yyjson_mut_arr(e->doc), *entry;
        size_t i, n;
        yyjson_mut_arr_foreach(v, i, n, entry)
        {
            yyjson_mut_val *x = eval(e, env, entry, depth + 1);
            if (!x)
                return NULL;
            yyjson_mut_arr_append(a, x);
        }
        return a;
    }
    const char *kind = str(v, "expr");
    if (eq(kind, "binary"))
        return binary(e, env, v, depth);
    if (eq(kind, "conditional")) {
        yyjson_mut_val *c = eval(e, env, get(v, "condition"), depth + 1);
        if (!yyjson_mut_is_bool(c))
            return error(e, "conditional requires bool");
        return eval(e, env, get(v, yyjson_mut_get_bool(c) ? "then" : "else"), depth + 1);
    }
    if (eq(kind, "unary")) {
        yyjson_mut_val *x = eval(e, env, get(v, "value"), depth + 1);
        if (!x)
            return NULL;
        const char *op = str(v, "op");
        if (eq(op, "!") && yyjson_mut_is_bool(x))
            return yyjson_mut_bool(e->doc, !yyjson_mut_get_bool(x));
        yyjson_mut_val *ms = time_literal(x);
        if (ms && (eq(op, "+") || eq(op, "-")))
            return static_time(e, eq(op, "-") ? -yyjson_mut_get_real(ms) : yyjson_mut_get_real(ms));
        int64_t n;
        if (!number(x, &n))
            return error(e, "unary arithmetic requires int32");
        return integer_value(e, eq(str(v, "op"), "-") ? -n : n);
    }
    const char *name = str(v, "name");
    yyjson_mut_val *args = get(v, "args");
    if (args) {
        if (eq(name, "object") || eq(name, "saved_value") || eq(name, "subchunk") ||
            eq(name, "message") || eq(name, "attribute")) {
            if (yyjson_mut_arr_size(args) != 1)
                return error(e, "storage constructors require exactly one argument");
            if (get(v, "access") || get(v, "port"))
                return error(e, "storage constructors do not have members or ports");
            yyjson_mut_val *arg = yyjson_mut_arr_get(args, 0), *out = yyjson_mut_obj(e->doc),
                           *list = yyjson_mut_arr(e->doc);
            yyjson_mut_val *x =
                (eq(name, "object") || eq(name, "saved_value")) && yyjson_mut_is_uint(arg)
                    ? copy(e, arg)
                    : eval(e, env, arg, depth + 1);
            if (!x)
                return NULL;
            yyjson_mut_obj_add_strcpy(e->doc, out, "name", name);
            yyjson_mut_obj_add_val(e->doc, out, "args", list);
            yyjson_mut_arr_append(list, x);
            return out;
        }
        if (!eq(name, "str") || yyjson_mut_arr_size(args) != 1)
            return error(e, "only str(int/bool/string) is a static function");
        yyjson_mut_val *x = eval(e, env, yyjson_mut_arr_get(args, 0), depth + 1);
        if (!x)
            return NULL;
        if (yyjson_mut_is_str(x))
            return x;
        char text[32];
        int64_t n = 0;
        if (number(x, &n))
            snprintf(text, sizeof(text), "%lld", (long long)n);
        else if (yyjson_mut_is_bool(x))
            snprintf(text, sizeof(text), "%s", yyjson_mut_get_bool(x) ? "true" : "false");
        else
            return error(e, "str accepts a static scalar");
        return yyjson_mut_strcpy(e->doc, text);
    }
    yyjson_mut_val *bound = name ? resolve(e, env, name, depth + 1) : NULL;
    if (!bound)
        return error(e, "unbound/nonconstant static value");
    yyjson_mut_val *entry;
    size_t i, n;
    yyjson_mut_arr_foreach(get(v, "access"), i, n, entry)
    {
        int64_t index = 0;
        yyjson_mut_val *x = eval(e, env, get(entry, "index"), depth + 1);
        if (!number(x, &index) || !yyjson_mut_is_arr(bound) || index < 0 ||
            (uint64_t)index >= yyjson_mut_arr_size(bound))
            return error(e, "constant array index out of range");
        bound = yyjson_mut_arr_get(bound, (size_t)index);
    }
    if (get(v, "port"))
        return error(e, "runtime endpoint is not a constant");
    return copy(e, bound);
}
static bool typed(expansion_t *e, const char *type, yyjson_mut_val *v)
{
    if (!type)
        return true;
    int64_t n = 0;
    if ((eq(type, "int") && number(v, &n)) || (eq(type, "bool") && yyjson_mut_is_bool(v)) ||
        (eq(type, "str") && yyjson_mut_is_str(v)) || (eq(type, "time") && time_literal(v)) ||
        (eq(type, "Entity3D") && entity_binding(v)))
        return true;
    error(e, "static binding type mismatch or unsupported template parameter type");
    return false;
}
static const char *join(expansion_t *e, const char *prefix, const char *name)
{
    flow_buffer_t b = {0};
    if (prefix && prefix[0])
        flow_printf(&b, "%s.", prefix);
    flow_printf(&b, "%s", name);
    yyjson_mut_val *s = !b.failed ? yyjson_mut_strcpy(e->doc, b.data) : NULL;
    free(b.data);
    if (!s) {
        error(e, "allocation failed");
        return NULL;
    }
    return yyjson_mut_get_str(s);
}
static const char *symbol(expansion_t *e, symbols_t *s, const char *name)
{
    for (; s; s = s->parent)
        for (size_t i = 0; i < s->count; ++i)
            if (eq(s->names[i], name))
                return join(e, s->prefix, name);
    error(e, "unbound structural symbol (template bodies do not capture caller locals)");
    return NULL;
}
static yyjson_mut_val *endpoint(expansion_t *e, environment_t *env, symbols_t *symbols,
                                yyjson_mut_val *v)
{
    const char *name = yyjson_mut_is_str(v) ? yyjson_mut_get_str(v) : str(v, "name");
    const char *bound = name ? symbol(e, symbols, name) : NULL;
    if (!bound)
        return NULL;
    flow_buffer_t b = {0};
    flow_printf(&b, "%s", bound);
    size_t i, n;
    yyjson_mut_val *a;
    yyjson_mut_arr_foreach(get(v, "access"), i, n, a)
    {
        if (get(a, "member"))
            flow_printf(&b, ".%s", str(a, "member"));
        else {
            int64_t index = 0;
            yyjson_mut_val *x = eval(e, env, get(a, "index"), 0);
            if (!number(x, &index)) {
                free(b.data);
                return error(e, "generated symbol index requires int32");
            }
            flow_printf(&b, "[%lld]", (long long)index);
        }
    }
    yyjson_mut_val *out = yyjson_mut_obj(e->doc);
    if (b.failed) {
        free(b.data);
        return error(e, "allocation failed");
    }
    yyjson_mut_obj_add_strcpy(e->doc, out, "name", b.data);
    free(b.data);
    if (get(v, "port")) {
        yyjson_mut_obj_add_strcpy(e->doc, out, "port", str(v, "port"));
        yyjson_mut_obj_add_val(e->doc, out, "index", eval(e, env, get(v, "index"), 0));
    }
    return e->status == NEMOFLOW_OK ? out : NULL;
}
static yyjson_mut_val *selector_value(expansion_t *e, environment_t *env, symbols_t *syms,
                                      yyjson_mut_val *v)
{
    const char *name = str(v, "name");
    yyjson_mut_val *args = get(v, "args");
    if (!args)
        return endpoint(e, env, syms, v);
    if (!eq(name, "path") && !eq(name, "file_id") && !eq(name, "edge") && !eq(name, "script"))
        return error(e, "unsupported static identity selector");
    yyjson_mut_val *out = yyjson_mut_obj(e->doc), *list = yyjson_mut_arr(e->doc), *arg;
    size_t i, n;
    yyjson_mut_obj_add_strcpy(e->doc, out, "name", name);
    yyjson_mut_obj_add_val(e->doc, out, "args", list);
    yyjson_mut_arr_foreach(args, i, n, arg)
    {
        yyjson_mut_val *x = NULL;
        if (eq(name, "edge") && i < 2)
            x = endpoint(e, env, syms, arg);
        else if (get(arg, "key")) {
            x = yyjson_mut_obj(e->doc);
            yyjson_mut_obj_add_val(e->doc, x, "key", copy(e, get(arg, "key")));
            yyjson_mut_obj_add_val(e->doc, x, "value", eval(e, env, get(arg, "value"), 0));
        } else if (eq(name, "file_id") && yyjson_mut_is_uint(arg))
            x = copy(e, arg);
        else
            x = eval(e, env, arg, 0);
        if (!x)
            return NULL;
        yyjson_mut_arr_append(list, x);
    }
    return out;
}
static const void *native_named(const expansion_t *e, const char *name)
{
    return e->catalog ? e->catalog->find(e->catalog->user, name) : NULL;
}
static const module_definition_t *module(expansion_t *e, size_t unit, const char *name)
{
    for (size_t i = 0; i < e->modules_count; ++i)
        if (e->modules[i].unit == unit && eq(str(e->modules[i].decl, "name"), name))
            return &e->modules[i];
    return NULL;
}
static const module_definition_t *module_reference(expansion_t *e, environment_t *env,
                                                   const char *qualifier, const char *name)
{
    while (env->parent)
        env = env->parent;
    if (!qualifier || eq(qualifier, "templates"))
        return module(e, env->unit, name);
    for (size_t i = 0; i < e->sources->import_count; ++i) {
        const flow_import_t *import = &e->sources->imports[i];
        if (import->from == env->unit && eq(import->alias, qualifier))
            return module(e, import->to, name);
    }
    return NULL;
}
static nemoflow_status_t items(expansion_t *, environment_t *, symbols_t *, yyjson_mut_val *,
                          yyjson_mut_val *, const char *, unsigned, bool);
static yyjson_mut_val *instance(expansion_t *e, environment_t *caller, yyjson_mut_val *node,
                                const module_definition_t *definition, unsigned depth)
{
    if (get(node, "items"))
        return error(e, "module instance cannot override its template body");
    if (e->depth == STATIC_DEPTH)
        return error(e, "module nesting limit exceeded");
    for (size_t i = 0; i < e->depth; ++i)
        if (e->stack[i] == definition)
            return error(e, "recursive module instantiation");
    environment_t env = {.parent = &e->globals[definition->unit]};
    yyjson_mut_val *args = get(node, "arguments"), *params = get(definition->decl, "params"), *arg;
    size_t i, n;
    bool rtl = flow_rtl_items(get(definition->decl, "items"));
    /* Every actual is evaluated in the caller before defaults bind in the callee. */
    environment_t actual = {0};
    yyjson_mut_arr_foreach(args, i, n, arg)
    {
        const char *key = str(get(arg, "key"), "name");
        if (!key || yyjson_mut_obj_size(get(arg, "key")) != 1)
            return error(e, "module arguments must be named");
        bool known = false;
        size_t j, m;
        yyjson_mut_val *p;
        yyjson_mut_arr_foreach(params, j, m, p) if (eq(str(p, "name"), key)) known = true;
        if (!known || !bind(e, &actual, key, eval(e, caller, get(arg, "value"), 0)))
            return error(e, "unknown or duplicate module argument");
    }
    yyjson_mut_val *param;
    yyjson_mut_arr_foreach(params, i, n, param)
    {
        const char *key = str(param, "name");
        if (rtl && !eq(str(param, "type"), "time") && !eq(str(param, "type"), "Entity3D"))
            return error(e, "RTL modules support time and Entity3D template parameters");
        yyjson_mut_val *value = find(&actual, key);
        if (!value && get(param, "default"))
            value = eval(e, &env, get(param, "default"), 0);
        if (!value || !typed(e, str(param, "type"), value) || !bind(e, &env, key, value))
            return error(e, "missing or invalid module parameter");
    }
    e->stack[e->depth++] = definition;
    yyjson_mut_val *body = yyjson_mut_arr(e->doc);
    nemoflow_status_t status =
        items(e, &env, NULL, get(definition->decl, "items"), body, "", depth + 1, false);
    e->depth--;
    return status == NEMOFLOW_OK ? body : NULL;
}
static yyjson_mut_val *declaration(expansion_t *e, const char *kind, const char *name)
{
    yyjson_mut_val *v = yyjson_mut_obj(e->doc);
    if (!v || !yyjson_mut_obj_add_str(e->doc, v, "kind", kind) ||
        (name && !yyjson_mut_obj_add_strcpy(e->doc, v, "name", name)))
        return error(e, "allocation failed");
    return v;
}
static bool uses_name(yyjson_mut_val *v, const char *name, unsigned depth)
{
    if (depth > 160)
        return false;
    if (eq(str(v, "name"), name))
        return true;
    size_t i, n;
    yyjson_mut_val *child, *key;
    yyjson_mut_arr_foreach(v, i, n, child) if (uses_name(child, name, depth + 1)) return true;
    yyjson_mut_obj_foreach(v, i, n, key, child) if (uses_name(child, name, depth + 1)) return true;
    return false;
}
static bool declares(yyjson_mut_val *items, const char *name)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if (eq(str(v, "name"), name)) return true;
    return false;
}
static void rtl_dependencies(expansion_t *e, environment_t *env, yyjson_mut_val *input,
                             yyjson_mut_val *output)
{
    size_t unit = e->depth ? e->stack[e->depth - 1]->unit : 0;
    yyjson_mut_val *roots = yyjson_mut_doc_get_root(e->sources->units[unit].ast);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(roots, i, n, v)
    {
        const char *name = str(v, "name");
        if (is(v, "extern_array") && uses_name(input, name, 0)) {
            if (declares(output, name) || declares(input, name)) {
                error(e, "duplicate extern array or conflicting declaration");
                return;
            }
            yyjson_mut_arr_append(output, copy(e, v));
        }
    }
    for (environment_t *scope = env; scope && e->status == NEMOFLOW_OK; scope = scope->parent)
        for (size_t j = 0; j < scope->count; ++j) {
            const char *name = scope->values[j].name;
            if (!uses_name(input, name, 0) || declares(input, name) || declares(output, name))
                continue;
            yyjson_mut_val *value = resolve(e, env, name, 0);
            bool object = entity_binding(value);
            if (!object && !yyjson_mut_is_bool(value) && !yyjson_mut_is_int(value) &&
                !time_literal(value))
                continue;
            v = declaration(e, object ? "extern_object" : "const", name);
            if (object)
                yyjson_mut_obj_add_str(e->doc, v, "type", "Entity3D");
            yyjson_mut_obj_add_val(e->doc, v, "value", copy(e, value));
            yyjson_mut_arr_append(output, v);
        }
}
static void replacement_emits(expansion_t *e, environment_t *env, symbols_t *syms,
                              yyjson_mut_val *items, yyjson_mut_val *target)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "emit")) {
            yyjson_mut_val *selected = endpoint(e, env, syms, get(v, "target"));
            if (!selected || !yyjson_mut_equals(selected, target)) {
                error(e, "replace can emit only to the replaced edge destination");
                return;
            }
            yyjson_mut_obj_remove_key(v, "target");
            yyjson_mut_obj_add_str(e->doc, v, "name", "Done");
        }
        replacement_emits(e, env, syms, get(v, "body"), target);
        replacement_emits(e, env, syms, get(v, "else"), target);
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m, arm)
            replacement_emits(e, env, syms, get(arm, "body"), target);
    }
}
static void replacement(expansion_t *e, environment_t *env, symbols_t *syms, yyjson_mut_val *item,
                        yyjson_mut_val *scope, yyjson_mut_val *output)
{
    const char *old = str(item, "old"), *name = str(item, "name");
    yyjson_mut_val *value = NULL, *v;
    size_t i, n;
    yyjson_mut_arr_foreach(scope, i, n, v) if (is(v, "ref") && eq(str(v, "name"), old)) value =
        get(v, "value");
    if (!eq(str(value, "name"), "edge")) {
        error(e, "replace requires an edge reference in the same scope");
        return;
    }
    yyjson_mut_val *edge = selector_value(e, env, syms, value);
    yyjson_mut_val *from = yyjson_mut_arr_get(get(edge, "args"), 0);
    yyjson_mut_val *to = yyjson_mut_arr_get(get(edge, "args"), 1);
    if (!from || !to || e->status != NEMOFLOW_OK) {
        error(e, "replace requires an edge with two endpoints");
        return;
    }
    yyjson_mut_val *statements = copy(e, get(item, "body"));
    replacement_emits(e, env, syms, statements, to);
    const char *region = join(e, syms->prefix, name);
    yyjson_mut_val *graph = declaration(e, "graph", region);
    yyjson_mut_val *body = yyjson_mut_arr(e->doc);
    yyjson_mut_obj_add_val(e->doc, graph, "items", body);
    yyjson_mut_arr_append(body, declaration(e, "in", "Activate"));
    yyjson_mut_arr_append(body, declaration(e, "out", "Done"));
    yyjson_mut_val *handler = declaration(e, "on", "replacement");
    yyjson_mut_val *event = yyjson_mut_obj(e->doc);
    yyjson_mut_obj_add_str(e->doc, event, "name", "Activate");
    yyjson_mut_obj_add_val(e->doc, handler, "event", event);
    yyjson_mut_obj_add_val(e->doc, handler, "body", statements);
    rtl_dependencies(e, env, statements, body);
    yyjson_mut_arr_append(body, handler);
    yyjson_mut_arr_append(output, declaration(e, "delete", symbol(e, syms, old)));
    yyjson_mut_arr_append(output, graph);
    const char *ports[] = {"in", "out"};
    for (size_t k = 0; k < 2; ++k) {
        yyjson_mut_val *bridge = yyjson_mut_obj(e->doc);
        yyjson_mut_obj_add_strcpy(e->doc, bridge, "name", region);
        yyjson_mut_obj_add_str(e->doc, bridge, "port", ports[k]);
        yyjson_mut_obj_add_uint(e->doc, bridge, "index", 0);
        yyjson_mut_val *wire = declaration(e, "connect", NULL);
        yyjson_mut_obj_add_val(e->doc, wire, "from", k ? bridge : from);
        yyjson_mut_obj_add_val(e->doc, wire, "to", k ? to : bridge);
        yyjson_mut_arr_append(output, wire);
    }
}
static nemoflow_status_t items(expansion_t *e, environment_t *parent, symbols_t *outer,
                          yyjson_mut_val *input, yyjson_mut_val *output, const char *prefix,
                          unsigned depth, bool regions)
{
    if (depth > STATIC_DEPTH) {
        error(e, "structural nesting limit exceeded");
        return e->status;
    }
    if (flow_rtl_items(input)) {
        if (regions)
            error(e, "synchronous RTL needs a private graph, not top-level Overlay statements");
        if (flow_rtl_effect_syntax(input) || flow_rtl_timed_items(input) ||
            flow_rtl_time_items(input) || flow_rtl_event_items(input) ||
            flow_rtl_fsm_items(input) || flow_rtl_edge_items(input) || flow_rtl_any_items(input))
            rtl_dependencies(e, parent, input, output);
        size_t i, n;
        yyjson_mut_val *v;
        yyjson_mut_arr_foreach(input, i, n, v)
        {
            if (!charge(e))
                break;
            if (is(v, "node") && !str(v, "qualifier") &&
                module_reference(e, parent, NULL, str(v, "prototype")) &&
                native_named(e, str(v, "prototype"))) {
                error(e, "ambiguous call instance prototype; use the virtools namespace for the native BB");
                break;
            }
            yyjson_mut_val *declaration = copy(e, v);
            if (!declaration || !yyjson_mut_arr_append(output, declaration))
                error(e, "failed to copy synchronous declaration");
        }
        return e->status;
    }
    environment_t env = {.parent = parent};
    symbols_t syms = {.parent = outer, .prefix = prefix};
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(input, i, n, v)
    {
        const char *name = str(v, "name");
        if (is(v, "connect") || is(v, "delete") || is(v, "delete_region"))
            continue;
        if (!name || syms.count == STATIC_BINDINGS) {
            error(e, "scope declaration limit exceeded");
            return e->status;
        }
        for (size_t j = 0; j < syms.count; ++j)
            if (eq(syms.names[j], name))
                error(e, "duplicate declaration in structural scope");
        /* Constants and loop/template parameters cannot be structural aliases. */
        for (size_t j = 0; j < parent->count; ++j)
            if (eq(parent->values[j].name, name))
                error(e, "declaration collides with a static parameter");
        syms.names[syms.count++] = name;
        if (is(v, "const"))
            declare_constant(e, &env, v);
    }
    yyjson_mut_arr_foreach(input, i, n, v)
    {
        if (!charge(e))
            break;
        const char *name = str(v, "name");
        if (is(v, "const")) {
            if (!resolve(e, &env, name, 0))
                break;
            continue;
        }
        if (is(v, "replace")) {
            if (!regions)
                error(e, "replace requires a managed overlay");
            else
                replacement(e, &env, &syms, v, input, output);
            continue;
        }
        if (is(v, "generate")) {
            if (regions) {
                yyjson_mut_val *marker = yyjson_mut_obj(e->doc);
                const char *path = join(e, prefix, name);
                yyjson_mut_obj_add_str(e->doc, marker, "kind", "generate_scope");
                yyjson_mut_obj_add_strcpy(e->doc, marker, "name", path);
                yyjson_mut_arr_append(output, marker);
            }
            int64_t start = 0, end = 0, step = 1;
            yyjson_mut_val *a = eval(e, &env, get(v, "start"), 0),
                           *b = eval(e, &env, get(v, "end"), 0);
            yyjson_mut_val *c = get(v, "step") ? eval(e, &env, get(v, "step"), 0) : NULL;
            if (!number(a, &start) || !number(b, &end) || (c && !number(c, &step)) || !step) {
                error(e, "generate requires int32 bounds and nonzero constant step");
                break;
            }
            bool inclusive = yyjson_mut_get_bool(get(v, "inclusive"));
            size_t count = 0;
            for (int64_t index = start; step > 0 ? (inclusive ? index <= end : index < end)
                                                 : (inclusive ? index >= end : index > end);
                 index += step) {
                if (++count > 1024 || !charge(e)) {
                    error(e, "generate iteration limit exceeded");
                    break;
                }
                environment_t loop = {.parent = &env};
                bind(e, &loop, str(v, "variable"), integer_value(e, index));
                flow_buffer_t label = {0};
                flow_printf(&label, "%s[%lld]", name, (long long)index);
                const char *scope = !label.failed ? join(e, prefix, label.data) : NULL;
                free(label.data);
                if (!scope || items(e, &loop, &syms, get(v, "items"), output, scope, depth + 1,
                                    regions) != NEMOFLOW_OK)
                    break;
            }
            continue;
        }
        yyjson_mut_val *o = copy(e, v);
        if (!o)
            break;
        if (is(v, "delete_region")) {
            /* Literal region paths are scoped by enclosing generate instances. */
            const char *bound = join(e, prefix, name);
            if (bound)
                yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "name"),
                                   yyjson_mut_strcpy(e->doc, bound));
        } else if (is(v, "delete")) {
            const char *bound = symbol(e, &syms, name);
            if (bound)
                yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "name"),
                                   yyjson_mut_strcpy(e->doc, bound));
        } else if (is(v, "connect")) {
            yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "from"),
                               endpoint(e, &env, &syms, get(v, "from")));
            yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "to"),
                               endpoint(e, &env, &syms, get(v, "to")));
        } else {
            const char *bound = join(e, prefix, name);
            if (bound)
                yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "name"),
                                   yyjson_mut_strcpy(e->doc, bound));
            if (is(v, "ref"))
                yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "value"),
                                   selector_value(e, &env, &syms, get(v, "value")));
            else if (is(v, "graph")) {
                yyjson_mut_val *body = yyjson_mut_arr(e->doc);
                items(e, &env, NULL, get(v, "items"), body, "", depth + 1, false);
                yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "items"), body);
            } else if (is(v, "node")) {
                const char *type = str(v, "prototype"), *qualifier = str(v, "qualifier");
                const module_definition_t *definition = module_reference(e, &env, qualifier, type);
                const void *native =
                    !qualifier || eq(qualifier, "virtools") ? native_named(e, type) : NULL;
                if (definition && native && !qualifier) {
                    error(
                        e,
                        "ambiguous module/native prototype; qualify with templates. or virtools.");
                    break;
                }
                if (definition) {
                    yyjson_mut_val *body = instance(e, &env, v, definition, depth);
                    if (!body)
                        break;
                    yyjson_mut_obj_remove_key(o, "prototype");
                    yyjson_mut_obj_remove_key(o, "qualifier");
                    yyjson_mut_obj_remove_key(o, "arguments");
                    yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "kind"),
                                       yyjson_mut_str(e->doc, "graph"));
                    if (body)
                        yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "items"), body);
                } else {
                    if (qualifier && !eq(qualifier, "virtools")) {
                        error(e, "unknown module or unbound template namespace");
                        break;
                    }
                    if (!native && e->catalog) {
                        error(e, "unknown or ambiguous native prototype");
                        break;
                    }
                    if (yyjson_mut_arr_size(get(v, "arguments"))) {
                        error(e, "native nodes use an exact body for parameter values");
                        break;
                    }
                    yyjson_mut_obj_remove_key(o, "arguments");
                    yyjson_mut_val *body = NULL;
                    if (get(v, "items")) {
                        body = yyjson_mut_arr(e->doc);
                        size_t j, m;
                        yyjson_mut_val *p;
                        yyjson_mut_arr_foreach(get(v, "items"), j, m, p)
                        {
                            if (!charge(e))
                                break;
                            yyjson_mut_val *q = copy(e, p);
                            if (get(p, "value"))
                                yyjson_mut_obj_put(q, yyjson_mut_str(e->doc, "value"),
                                                   eval(e, &env, get(p, "value"), 0));
                            yyjson_mut_arr_append(body, q);
                        }
                    } else if (native) {
                        body = e->catalog->body(e->catalog->user, e->doc, native, e->report);
                        if (!body) {
                            e->status = NEMOFLOW_INVALID_SOURCE;
                            break;
                        }
                    }
                    if (body)
                        yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "items"), body);
                }
            } else if (is(v, "in") || is(v, "out") || is(v, "local") || is(v, "setting") ||
                       is(v, "target")) {
                if (get(v, "value"))
                    yyjson_mut_obj_put(o, yyjson_mut_str(e->doc, "value"),
                                       eval(e, &env, get(v, "value"), 0));
            } else {
                error(e, "unsupported structural template statement");
                break;
            }
        }
        if (e->status != NEMOFLOW_OK)
            break;
        yyjson_mut_arr_append(output, o);
    }
    return e->status;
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
static void declare_unit(expansion_t *e, size_t unit)
{
    environment_t *globals = &e->globals[unit];
    globals->unit = unit;
    yyjson_mut_val *roots = yyjson_mut_doc_get_root(e->sources->units[unit].ast);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(roots, i, n, v) if (is(v, "module"))
    {
        if (yyjson_mut_obj_size(get(v, "attrs")) || module(e, unit, str(v, "name")) ||
            e->modules_count == MODULE_LIMIT) {
            error(e, "duplicate/excessive/annotated module definition");
            break;
        }
        e->modules[e->modules_count++] = (module_definition_t){v, unit};
        environment_t names = {0};
        size_t j, m;
        yyjson_mut_val *p;
        yyjson_mut_arr_foreach(get(v, "params"), j, m, p)
        {
            const char *type = str(p, "type");
            if (!eq(type, "int") && !eq(type, "bool") && !eq(type, "str") && !eq(type, "time") &&
                !(eq(type, "Entity3D") && flow_rtl_items(get(v, "items"))))
                error(e, "unsupported structural template parameter type");
            bind(e, &names, str(p, "name"), yyjson_mut_true(e->doc));
        }
    }
    yyjson_mut_arr_foreach(roots, i, n, v) if (is(v, "extern_object") && e->status == NEMOFLOW_OK)
    {
        yyjson_mut_val *value = eval(e, globals, get(v, "value"), 0);
        if (!eq(str(v, "type"), "Entity3D") || !entity_binding(value))
            error(e, "external Entity3D requires object(\"exact name\")");
        else
            bind(e, globals, str(v, "name"), value);
    }
    yyjson_mut_arr_foreach(roots, i, n, v) if (is(v, "const") && e->status == NEMOFLOW_OK)
    {
        if (yyjson_mut_obj_size(get(v, "attrs"))) {
            error(e, "annotated static constants are not enabled");
            break;
        }
        if (!declare_constant(e, globals, v))
            break;
    }
    for (size_t j = 0; j < globals->count && e->status == NEMOFLOW_OK; ++j)
        resolve(e, globals, globals->values[j].name, 0);
}
nemoflow_status_t flow_core_expand(const flow_frontend_catalog_t *catalog, const flow_sources_t *sources,
                                yyjson_mut_doc **out, nemoflow_diagnostic_t *r)
{
    *out = NULL;
    expansion_t *e = calloc(1, sizeof(*e));
    if (!e)
        return NEMOFLOW_OUT_OF_MEMORY;
    e->doc = yyjson_mut_doc_new(NULL);
    e->globals = calloc(sources->count, sizeof(*e->globals));
    e->sources = sources;
    e->report = r;
    e->catalog = catalog;
    if (!e->doc || !e->globals) {
        yyjson_mut_doc_free(e->doc);
        free(e->globals);
        free(e);
        return NEMOFLOW_OUT_OF_MEMORY;
    }
    yyjson_mut_val *roots = yyjson_mut_doc_get_root(sources->units[0].ast);
    yyjson_mut_val *result = yyjson_mut_arr(e->doc);
    yyjson_mut_doc_set_root(e->doc, result);
    for (size_t j = 0; j < sources->count && e->status == NEMOFLOW_OK; ++j)
        declare_unit(e, j);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(roots, i, n, v)
    {
        if (e->status != NEMOFLOW_OK)
            break;
        if (is(v, "module") || is(v, "const") || is(v, "import") || is(v, "extern_array") ||
            is(v, "extern_object"))
            continue;
        yyjson_mut_val *root = copy(e, v);
        if (!root)
            break;
        if (is(v, "overlay")) {
            yyjson_mut_val *body = yyjson_mut_arr(e->doc);
            items(e, &e->globals[0], NULL, get(v, "items"), body, "", 0, true);
            yyjson_mut_obj_put(root, yyjson_mut_str(e->doc, "items"), body);
            yyjson_mut_obj_put(root, yyjson_mut_str(e->doc, "selector"),
                               selector_value(e, &e->globals[0], NULL, get(v, "selector")));
        } else if (is(v, "complete")) {
            environment_t *env = &e->globals[0];
            yyjson_mut_val *body;
            const char *type = str(v, "prototype"), *qualifier = str(v, "qualifier");
            if (type) {
                const module_definition_t *definition = module_reference(e, env, qualifier, type);
                if (!definition || (!qualifier && native_named(e, type))) {
                    error(e, "complete script requires an unambiguous module template");
                    break;
                }
                body = instance(e, env, v, definition, 0);
                if (!body)
                    break;
                yyjson_mut_obj_remove_key(root, "prototype");
                yyjson_mut_obj_remove_key(root, "qualifier");
                yyjson_mut_obj_remove_key(root, "arguments");
            } else {
                body = yyjson_mut_arr(e->doc);
                if (items(e, env, NULL, get(v, "items"), body, "", 0, false) != NEMOFLOW_OK)
                    break;
            }
            yyjson_mut_obj_put(root, yyjson_mut_str(e->doc, "items"), body);
        }
        yyjson_mut_arr_append(result, root);
    }
    nemoflow_status_t status = e->status;
    if (status == NEMOFLOW_OK) {
        *out = e->doc;
        e->doc = NULL;
    }
    yyjson_mut_doc_free(e->doc);
    free(e->globals);
    free(e);
    return status;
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
