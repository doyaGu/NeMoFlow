/* The JSON tree shared by expansion, checking and the file adapter: its
 * construction from source text and its canonical printing. Source text is
 * parsed into the syntax tree of ast.h first; see ast_tree.c for the mapping. */
#include "ast.h"
#include "frontend.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Parse into a syntax tree and report the first diagnostic on failure. */
static flow_ast_t *parse(const char *source, size_t size, nemoflow_diagnostic_t *report)
{
    if (!source) {
        flow_core_error(report, NEMOFLOW_INVALID_ARGUMENT, "E_FLOW_SOURCE: expected source text");
        return NULL;
    }
    flow_diagnostics_t diagnostics = {0};
    flow_source_t text = {NULL, source, size};
    const char *nul = memchr(source, 0, size);
    flow_ast_t *ast = NULL;
    if (nul) {
        size_t at = (size_t)(nul - source);
        flow_diagnostics_add(&diagnostics, FLOW_DIAGNOSTIC_SYNTAX, NULL, (flow_span_t){at, at + 1},
                             "The source contains a NUL byte");
    } else
        ast = flow_ast_parse(text, &diagnostics);
    if (!ast)
        flow_diagnostics_report(&diagnostics, &text, report);
    flow_diagnostics_release(&diagnostics);
    return ast;
}
flow_ast_t *flow_core_parse_tree(const char *source, size_t size, nemoflow_diagnostic_t *report)
{
    return parse(source, size, report);
}
yyjson_mut_doc *flow_core_parse(const char *source, size_t size, nemoflow_diagnostic_t *report)
{
    flow_ast_t *ast = parse(source, size, report);
    if (!ast)
        return NULL;
    yyjson_mut_doc *tree = flow_ast_to_tree(ast);
    flow_ast_destroy(ast);
    if (!tree)
        flow_core_error(report, NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_MEMORY: allocation failed");
    return tree;
}
nemoflow_status_t flow_core_parse_entry(flow_sources_t *sources, const char *source, size_t size,
                                        nemoflow_diagnostic_t *report)
{
    flow_source_unit_t *entry = &sources->units[0];
    sources->count = 1;
    entry->tree = parse(source, size, report);
    if (!entry->tree)
        return report ? report->status : NEMOFLOW_INVALID_SOURCE;
    entry->ast = flow_ast_to_tree(entry->tree);
    return entry->ast ? NEMOFLOW_OK
                      : flow_core_error(report, NEMOFLOW_OUT_OF_MEMORY,
                                        "E_FLOW_MEMORY: allocation failed");
}
static void print_value(flow_buffer_t *b, yyjson_mut_val *v, unsigned depth)
{
    yyjson_mut_val *bytes = yyjson_mut_obj_get(v, "$bytes"), *guid = yyjson_mut_obj_get(v, "$guid");
    if (bytes || guid) {
        flow_printf(b, "%s\"%s\"", bytes ? "bytes" : "guid",
                    yyjson_mut_get_str(bytes ? bytes : guid));
        return;
    }
    if (yyjson_mut_is_obj(v)) {
        flow_append(b, "{", 1);
        size_t i, n;
        yyjson_mut_val *key, *item;
        yyjson_mut_obj_foreach(v, i, n, key, item)
        {
            flow_printf(b, "\n%*s", (int)(depth * 4), "");
            size_t key_size = 0;
            char *key_text = yyjson_mut_val_write(key, 0, &key_size);
            if (!key_text)
                b->failed = true;
            else
                flow_append(b, key_text, key_size);
            free(key_text);
            flow_append(b, ": ", 2);
            print_value(b, item, depth + 1);
            flow_append(b, ",", 1);
        }
        flow_printf(b, "\n%*s}", (int)((depth - 1) * 4), "");
    } else if (yyjson_mut_is_arr(v)) {
        flow_append(b, "[", 1);
        size_t i, n;
        yyjson_mut_val *item;
        yyjson_mut_arr_foreach(v, i, n, item)
        {
            if (i)
                flow_append(b, ", ", 2);
            print_value(b, item, depth + 1);
        }
        flow_append(b, "]", 1);
    } else if (yyjson_mut_is_null(v))
        flow_append(b, "none", 4);
    else {
        size_t size = 0;
        char *s = yyjson_mut_val_write(v, 0, &size);
        if (!s)
            b->failed = true;
        else
            flow_append(b, s, size);
        free(s);
    }
}
static void print_selector(flow_buffer_t *b, yyjson_mut_val *v);
static void print_name(flow_buffer_t *b, yyjson_mut_val *v)
{
    const char *s = yyjson_mut_get_str(v);
    bool simple = s && (isalpha((unsigned char)*s) || *s == '_');
    for (const char *p = s; p && *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_')
            simple = false;
    if (simple && flow_reserved_word(s, strlen(s)))
        simple = false;
    if (simple)
        flow_printf(b, "%s", s);
    else
        print_value(b, v, 1);
}
static void print_arguments(flow_buffer_t *b, yyjson_mut_val *args)
{
    flow_append(b, "(", 1);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(args, i, n, v)
    {
        if (i)
            flow_append(b, ", ", 2);
        yyjson_mut_val *argument = v, *key = yyjson_mut_obj_get(v, "key");
        if (key) {
            print_selector(b, key);
            flow_append(b, ": ", 2);
            argument = yyjson_mut_obj_get(v, "value");
        }
        print_selector(b, argument);
    }
    flow_append(b, ")", 1);
}
static void print_selector(flow_buffer_t *b, yyjson_mut_val *v)
{
    yyjson_mut_val *duration = yyjson_mut_obj_get(v, "$time");
    if (yyjson_mut_obj_size(v) == 1 && yyjson_mut_is_real(duration)) {
        flow_printf(b, "%.17gms", yyjson_mut_get_real(duration));
        return;
    }
    const char *expr = yyjson_mut_get_str(yyjson_mut_obj_get(v, "expr"));
    if (expr) {
        flow_append(b, "(", 1);
        if (!strcmp(expr, "binary")) {
            print_selector(b, yyjson_mut_obj_get(v, "left"));
            flow_printf(b, " %s ", yyjson_mut_get_str(yyjson_mut_obj_get(v, "op")));
            print_selector(b, yyjson_mut_obj_get(v, "right"));
        } else if (!strcmp(expr, "unary")) {
            flow_printf(b, "%s", yyjson_mut_get_str(yyjson_mut_obj_get(v, "op")));
            print_selector(b, yyjson_mut_obj_get(v, "value"));
        } else {
            print_selector(b, yyjson_mut_obj_get(v, "condition"));
            flow_append(b, " ? ", 3);
            print_selector(b, yyjson_mut_obj_get(v, "then"));
            flow_append(b, " : ", 3);
            print_selector(b, yyjson_mut_obj_get(v, "else"));
        }
        flow_append(b, ")", 1);
        return;
    }
    if (yyjson_mut_is_arr(v)) {
        flow_append(b, "[", 1);
        size_t i, n;
        yyjson_mut_val *a;
        yyjson_mut_arr_foreach(v, i, n, a)
        {
            if (i)
                flow_append(b, ", ", 2);
            print_selector(b, a);
        }
        flow_append(b, "]", 1);
        return;
    }
    yyjson_mut_val *name = yyjson_mut_obj_get(v, "name");
    if (!name) {
        print_value(b, v, 1);
        return;
    }
    if (yyjson_mut_obj_get(v, "args"))
        flow_printf(b, "%s", yyjson_mut_get_str(name));
    else
        print_name(b, name);
    if (yyjson_mut_obj_get(v, "args"))
        print_arguments(b, yyjson_mut_obj_get(v, "args"));
    size_t i, n;
    yyjson_mut_val *a;
    yyjson_mut_arr_foreach(yyjson_mut_obj_get(v, "access"), i, n, a)
    {
        if (yyjson_mut_obj_get(a, "member")) {
            flow_append(b, ".", 1);
            print_name(b, yyjson_mut_obj_get(a, "member"));
        } else {
            flow_append(b, "[", 1);
            print_selector(b, yyjson_mut_obj_get(a, "index"));
            flow_append(b, "]", 1);
        }
    }
    if (yyjson_mut_obj_get(v, "port")) {
        flow_printf(b, ".%s[", yyjson_mut_get_str(yyjson_mut_obj_get(v, "port")));
        print_selector(b, yyjson_mut_obj_get(v, "index"));
        flow_append(b, "]", 1);
    }
}
static void print_type(flow_buffer_t *b, yyjson_mut_val *v)
{
    const char *qualifier = yyjson_mut_get_str(yyjson_mut_obj_get(v, "qualifier"));
    const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(v, "prototype"));
    if (qualifier)
        flow_printf(b, "%s.", qualifier);
    bool simple = name && (isalpha((unsigned char)*name) || *name == '_');
    for (const char *p = name; p && *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_')
            simple = false;
    /* Quoting every leaf is valid and avoids turning a catalog name into a keyword. */
    if (simple)
        flow_printf(b, "%s", name);
    else
        print_value(b, yyjson_mut_obj_get(v, "prototype"), 1);
}
static void print_rtl_body(flow_buffer_t *b, yyjson_mut_val *body, unsigned depth)
{
    flow_append(b, " {\n", 3);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(body, i, n, v)
    {
        const char *kind = yyjson_mut_get_str(yyjson_mut_obj_get(v, "kind"));
        const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(v, "name"));
        yyjson_mut_val *value = yyjson_mut_obj_get(v, "value");
        flow_printf(b, "%*s", (int)(depth * 4), "");
        if (!strcmp(kind, "after")) {
            flow_printf(b, "after %s(", name);
            print_selector(b, value);
            flow_append(b, ")", 1);
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(kind, "for")) {
            flow_printf(b, "for %s in ", name);
            print_selector(b, yyjson_mut_obj_get(v, "start"));
            flow_printf(b, " %s ",
                        yyjson_mut_get_bool(yyjson_mut_obj_get(v, "inclusive")) ? "..=" : "..");
            print_selector(b, yyjson_mut_obj_get(v, "end"));
            yyjson_mut_val *step = yyjson_mut_obj_get(v, "step");
            if (step) {
                flow_append(b, " step ", 6);
                print_selector(b, step);
            }
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(kind, "case")) {
            flow_append(b, "case (", 6);
            print_selector(b, value);
            flow_append(b, ") {\n", 4);
            size_t j, m;
            yyjson_mut_val *arm;
            yyjson_mut_arr_foreach(yyjson_mut_obj_get(v, "arms"), j, m, arm)
            {
                flow_printf(b, "%*s", (int)((depth + 1) * 4), "");
                size_t k, count;
                yyjson_mut_val *label;
                yyjson_mut_arr_foreach(yyjson_mut_obj_get(arm, "labels"), k, count, label)
                {
                    if (k)
                        flow_append(b, ", ", 2);
                    print_selector(b, label);
                }
                flow_append(b, ":", 1);
                print_rtl_body(b, yyjson_mut_obj_get(arm, "body"), depth + 2);
                flow_append(b, "\n", 1);
            }
            yyjson_mut_val *fallback = yyjson_mut_obj_get(v, "else");
            if (fallback) {
                flow_printf(b, "%*sdefault:", (int)((depth + 1) * 4), "");
                print_rtl_body(b, fallback, depth + 2);
                flow_append(b, "\n", 1);
            }
            flow_printf(b, "%*s}\n", (int)(depth * 4), "");
            continue;
        }
        if (!strcmp(kind, "if") || !strcmp(kind, "if_let") || !strcmp(kind, "update")) {
            if (!strcmp(kind, "if_let")) {
                flow_printf(b, "if let %s(%s) = ",
                            yyjson_mut_get_str(yyjson_mut_obj_get(v, "pattern")), name);
                print_selector(b, value);
            } else
                flow_printf(b, "%s", kind);
            if (value && strcmp(kind, "if_let")) {
                flow_append(b, " (", 2);
                print_selector(b, value);
                flow_append(b, ")", 1);
            }
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            yyjson_mut_val *alternative = yyjson_mut_obj_get(v, "else");
            if (alternative) {
                flow_append(b, " else", 5);
                print_rtl_body(b, alternative, depth + 1);
            }
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(kind, "cancel") || !strcmp(kind, "goto"))
            flow_printf(b, "%s %s", kind, name);
        else if (!strcmp(kind, "return"))
            flow_append(b, "return", 6);
        else if (!strcmp(kind, "emit")) {
            if (name)
                flow_printf(b, "emit %s", name);
            else {
                flow_append(b, "emit ", 5);
                print_selector(b, yyjson_mut_obj_get(v, "target"));
            }
        } else if (!strcmp(kind, "call")) {
            flow_append(b, "call ", 5);
            print_selector(b, value);
        } else {
            flow_printf(b, "%s%s", !strcmp(kind, "let") ? "let " : "", name);
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(v, "type"));
            if (type)
                flow_printf(b, ": %s", type);
            const char *op = yyjson_mut_get_str(yyjson_mut_obj_get(v, "compound"));
            flow_printf(b, " %s= ", op ? op : "");
            print_selector(b, value);
        }
        flow_append(b, ";\n", 2);
    }
    flow_printf(b, "%*s}", (int)((depth - 1) * 4), "");
}
static void print_extern_object(flow_buffer_t *b, yyjson_mut_val *v, unsigned depth)
{
    flow_printf(b, "%*sextern object ", (int)(depth * 4), "");
    print_name(b, yyjson_mut_obj_get(v, "name"));
    flow_printf(b, ": %s = ", yyjson_mut_get_str(yyjson_mut_obj_get(v, "type")));
    print_selector(b, yyjson_mut_obj_get(v, "value"));
    flow_printf(b, ";\n");
}
static void print_extern_array(flow_buffer_t *b, yyjson_mut_val *v, unsigned depth)
{
    flow_printf(b, "%*sextern array ", (int)(depth * 4), "");
    print_name(b, yyjson_mut_obj_get(v, "name"));
    flow_append(b, " {\n", 3);
    size_t i, n;
    yyjson_mut_val *column;
    yyjson_mut_arr_foreach(yyjson_mut_obj_get(v, "columns"), i, n, column)
    {
        flow_printf(b, "%*scolumn ", (int)((depth + 1) * 4), "");
        print_name(b, yyjson_mut_obj_get(column, "name"));
        flow_printf(b, ": %s;\n", yyjson_mut_get_str(yyjson_mut_obj_get(column, "type")));
    }
    flow_printf(b, "%*s}\n", (int)(depth * 4), "");
}
static void print_items(flow_buffer_t *b, yyjson_mut_val *items, unsigned depth)
{
    flow_append(b, " {\n", 3);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        const char *k = yyjson_mut_get_str(yyjson_mut_obj_get(v, "kind"));
        const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(v, "name"));
        const char *proto = yyjson_mut_get_str(yyjson_mut_obj_get(v, "prototype"));
        if (!strcmp(k, "extern_object")) {
            print_extern_object(b, v, depth);
            continue;
        }
        if (!strcmp(k, "extern_array")) {
            print_extern_array(b, v, depth);
            continue;
        }
        flow_printf(b, "%*s%s%s", (int)(depth * 4), "",
                    !strcmp(k, "delete_region") ? "delete region" : k,
                    !strcmp(k, "enter") || !strcmp(k, "exit") ? "" : " ");
        if (!strcmp(k, "replace")) {
            flow_printf(b, "%s with %s", yyjson_mut_get_str(yyjson_mut_obj_get(v, "old")), name);
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(k, "fsm") || !strcmp(k, "state")) {
            flow_printf(b, "%s", name);
            if (!strcmp(k, "fsm"))
                flow_printf(b, "(initial: %s)",
                            yyjson_mut_get_str(yyjson_mut_obj_get(v, "initial")));
            print_items(b, yyjson_mut_obj_get(v, "items"), depth + 1);
            continue;
        }
        if (!strcmp(k, "enter") || !strcmp(k, "exit")) {
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(k, "on")) {
            flow_printf(b, "%s(", name);
            print_selector(b, yyjson_mut_obj_get(v, "event"));
            flow_append(b, ")", 1);
            print_rtl_body(b, yyjson_mut_obj_get(v, "body"), depth + 1);
            flow_append(b, "\n", 1);
            continue;
        }
        if (!strcmp(k, "lifecycle")) {
            flow_printf(b, "{ start: %s; stop: %s; }\n",
                        yyjson_mut_get_str(yyjson_mut_obj_get(v, "start")),
                        yyjson_mut_get_str(yyjson_mut_obj_get(v, "stop")));
            continue;
        }
        if (!strcmp(k, "const") || !strcmp(k, "reg")) {
            print_name(b, yyjson_mut_obj_get(v, "name"));
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(v, "type"));
            if (type)
                flow_printf(b, ": %s", type);
            if (yyjson_mut_obj_get(v, "value")) {
                flow_append(b, " = ", 3);
                print_selector(b, yyjson_mut_obj_get(v, "value"));
            }
            flow_append(b, ";\n", 2);
            continue;
        }
        if (!strcmp(k, "generate")) {
            flow_printf(b, "%s for %s in ", name,
                        yyjson_mut_get_str(yyjson_mut_obj_get(v, "variable")));
            print_selector(b, yyjson_mut_obj_get(v, "start"));
            flow_printf(b, " %s ",
                        yyjson_mut_get_bool(yyjson_mut_obj_get(v, "inclusive")) ? "..=" : "..");
            print_selector(b, yyjson_mut_obj_get(v, "end"));
            if (yyjson_mut_obj_get(v, "step")) {
                flow_append(b, " step ", 6);
                print_selector(b, yyjson_mut_obj_get(v, "step"));
            }
            print_items(b, yyjson_mut_obj_get(v, "items"), depth + 1);
            continue;
        }
        if (!strcmp(k, "ref")) {
            print_name(b, yyjson_mut_obj_get(v, "name"));
            flow_printf(b, ": %s", yyjson_mut_get_str(yyjson_mut_obj_get(v, "type")));
            if (proto) {
                flow_append(b, "<", 1);
                print_type(b, v);
                flow_append(b, ">", 1);
            }
            flow_append(b, " = ", 3);
            print_selector(b, yyjson_mut_obj_get(v, "value"));
        } else if (!strcmp(k, "delete_region")) {
            /* 'delete_region' is the AST tag, never source spelling. */
            print_value(b, yyjson_mut_obj_get(v, "name"), 1);
        } else if (!strcmp(k, "connect")) {
            print_selector(b, yyjson_mut_obj_get(v, "from"));
            flow_append(b, " -> ", 4);
            print_selector(b, yyjson_mut_obj_get(v, "to"));
        } else {
            print_name(b, yyjson_mut_obj_get(v, "name"));
            if (!strcmp(k, "node")) {
                flow_append(b, ": ", 2);
                print_type(b, v);
                if (yyjson_mut_obj_get(v, "arguments"))
                    print_arguments(b, yyjson_mut_obj_get(v, "arguments"));
            }
        }
        if (!strcmp(k, "in") || !strcmp(k, "out") || !strcmp(k, "local") || !strcmp(k, "setting") ||
            !strcmp(k, "target")) {
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(v, "type"));
            flow_append(b, ": ", 2);
            if (type)
                print_name(b, yyjson_mut_obj_get(v, "type"));
            else
                flow_append(b, "pulse", 5);
            if (yyjson_mut_obj_get(v, "value")) {
                flow_append(b, " = ", 3);
                print_selector(b, yyjson_mut_obj_get(v, "value"));
            }
        }
        yyjson_mut_val *children = yyjson_mut_obj_get(v, "items");
        if (children) {
            if (!strcmp(k, "node"))
                flow_append(b, " exact", 6);
            print_items(b, children, depth + 1);
        } else
            flow_append(b, ";\n", 2);
    }
    flow_printf(b, "%*s}\n", (int)((depth - 1) * 4), "");
}
nemoflow_status_t flow_core_print(yyjson_mut_doc *d, char **out, size_t *size)
{
    flow_buffer_t b = {0};
    size_t i, n;
    yyjson_mut_val *root;
    flow_printf(&b, "// NeMoFlow schema 1; base assertions and bounded structural overlays.\n");
    yyjson_mut_arr_foreach(yyjson_mut_doc_get_root(d), i, n, root)
    {
        yyjson_mut_val *a = yyjson_mut_obj_get(root, "attrs");
        const char *root_kind = yyjson_mut_get_str(yyjson_mut_obj_get(root, "kind"));
        if (root_kind && !strcmp(root_kind, "import")) {
            flow_append(&b, "import ", 7);
            print_value(&b, yyjson_mut_obj_get(root, "path"), 0);
            flow_printf(&b, " as %s;\n", yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
            continue;
        }
        if (root_kind && !strcmp(root_kind, "extern_object")) {
            print_extern_object(&b, root, 0);
            continue;
        }
        if (root_kind && !strcmp(root_kind, "extern_array")) {
            print_extern_array(&b, root, 0);
            continue;
        }
        if (root_kind && !strcmp(root_kind, "const")) {
            flow_printf(&b, "const %s", yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
            const char *type = yyjson_mut_get_str(yyjson_mut_obj_get(root, "type"));
            if (type)
                flow_printf(&b, ": %s", type);
            flow_append(&b, " = ", 3);
            print_selector(&b, yyjson_mut_obj_get(root, "value"));
            flow_append(&b, ";\n", 2);
            continue;
        }
        if (root_kind && !strcmp(root_kind, "module")) {
            flow_printf(&b, "module %s(", yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
            size_t j, count;
            yyjson_mut_val *param;
            yyjson_mut_arr_foreach(yyjson_mut_obj_get(root, "params"), j, count, param)
            {
                if (j)
                    flow_append(&b, ", ", 2);
                flow_printf(&b, "%s: %s", yyjson_mut_get_str(yyjson_mut_obj_get(param, "name")),
                            yyjson_mut_get_str(yyjson_mut_obj_get(param, "type")));
                if (yyjson_mut_obj_get(param, "default")) {
                    flow_append(&b, " = ", 3);
                    print_selector(&b, yyjson_mut_obj_get(param, "default"));
                }
            }
            flow_append(&b, ")", 1);
            print_items(&b, yyjson_mut_obj_get(root, "items"), 1);
            continue;
        }
        if (yyjson_mut_obj_get(root, "kind")) {
            if (yyjson_mut_obj_size(a)) {
                flow_append(&b, "@[", 2);
                size_t j, count;
                yyjson_mut_val *key, *v;
                yyjson_mut_obj_foreach(a, j, count, key, v)
                {
                    if (j)
                        flow_append(&b, ", ", 2);
                    flow_printf(&b, "%s = ", yyjson_mut_get_str(key));
                    print_value(&b, v, 1);
                }
                flow_append(&b, "]\n", 2);
            }
            const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(root, "name"));
            if (!strcmp(root_kind, "complete")) {
                flow_printf(&b, "complete script %s on ", name);
                uint64_t owner = yyjson_mut_get_uint(yyjson_mut_obj_get(root, "owner"));
                if (owner)
                    flow_printf(&b, "object(file_id(%llu))", (unsigned long long)owner);
                else
                    flow_append(&b, "none", 4);
                if (yyjson_mut_obj_get(root, "prototype")) {
                    flow_append(&b, " = ", 3);
                    print_type(&b, root);
                    print_arguments(&b, yyjson_mut_obj_get(root, "arguments"));
                    flow_append(&b, ";\n", 2);
                    continue;
                }
            } else {
                flow_printf(&b, "overlay %s on ", name);
                print_selector(&b, yyjson_mut_obj_get(root, "selector"));
            }
            print_items(&b, yyjson_mut_obj_get(root, "items"), 1);
            continue;
        }
        flow_printf(&b, "@[file_id = %llu, base_sha256 = \"%s\"]\ncomplete script %s on ",
                    (unsigned long long)yyjson_mut_get_uint(yyjson_mut_obj_get(a, "file_id")),
                    yyjson_mut_get_str(yyjson_mut_obj_get(a, "base_sha256")),
                    yyjson_mut_get_str(yyjson_mut_obj_get(root, "name")));
        uint64_t owner = yyjson_mut_get_uint(yyjson_mut_obj_get(root, "owner"));
        if (owner)
            flow_printf(&b, "object(file_id(%llu))", (unsigned long long)owner);
        else
            flow_append(&b, "none", 4);
        flow_append(&b, " {\n", 3);
        size_t j, count;
        yyjson_mut_val *decl;
        yyjson_mut_arr_foreach(yyjson_mut_obj_get(root, "records"), j, count, decl)
        {
            const char *kind = yyjson_mut_get_str(yyjson_mut_obj_get(decl, "kind"));
            flow_printf(&b, "    raw %s", kind);
            if (strcmp(kind, "self"))
                flow_printf(&b, " %s", yyjson_mut_get_str(yyjson_mut_obj_get(decl, "symbol")));
            flow_append(&b, " = ", 3);
            print_value(&b, yyjson_mut_obj_get(decl, "data"), 2);
            flow_append(&b, ";\n", 2);
        }
        flow_append(&b, "}\n\n", 3);
    }
    if (b.failed) {
        free(b.data);
        return NEMOFLOW_OUT_OF_MEMORY;
    }
    *out = b.data;
    if (size)
        *size = b.size;
    return NEMOFLOW_OK;
}
nemoflow_status_t nemoflow_format(const char *source, size_t size, char **out, size_t *out_size,
                                  nemoflow_diagnostic_t *report)
{
    nemoflow_diagnostic_t local = {0};
    nemoflow_diagnostic_t *diagnostic = report ? report : &local;
    *diagnostic = (nemoflow_diagnostic_t){0};
    if (out_size)
        *out_size = 0;
    if (!out)
        return flow_core_error(diagnostic, NEMOFLOW_INVALID_ARGUMENT,
                               "E_FLOW_SYNTAX: expected formatted text output");
    *out = NULL;
    flow_ast_t *ast = parse(source, size, diagnostic);
    if (!ast)
        return diagnostic->status;
    nemoflow_status_t status = flow_ast_print(ast, out, out_size);
    flow_ast_destroy(ast);
    if (status != NEMOFLOW_OK)
        return flow_core_error(diagnostic, status, "E_FLOW_SYNTAX: formatting allocation failed");
    return NEMOFLOW_OK;
}
