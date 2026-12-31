/* Document values have their own reference namespace. Do not interpret
 * '&' as an operator in behavior expressions or anchored raw records. */
typedef enum { OBJECT_BODY, OBJECT_SCHEMA, OBJECT_EDIT, OBJECT_LITERAL } object_context_t;
static nmf_ast_value_t *object_fields(parser_t *, unsigned, object_context_t);

static bool object_number(const nmf_ast_value_t *v)
{
    return v->kind == NMF_VALUE_REAL || v->kind == NMF_VALUE_UNSIGNED || v->kind == NMF_VALUE_SIGNED;
}

static void object_unit(parser_t *p, nmf_text_t key, nmf_ast_value_t *v)
{
    if (nmf_text_is(key, "fov") && v->kind == NMF_VALUE_ANGLE) {
        /* Degrees, as the file keeps a camera's; a whole number stays one. */
        const double degrees = v->as.real;
        bool whole = degrees <= INT32_MAX;
        for (size_t i = v->span.begin; i + strlen("deg") < v->span.end; i++)
            whole = whole && nmf_ascii_digit(p->lex.source.text[i]);
        v->kind = whole ? NMF_VALUE_UNSIGNED : NMF_VALUE_REAL;
        if (whole)
            v->as.unsigned_integer = (uint64_t)degrees;
        v->degree_suffix = true;
    } else if (nmf_text_is(key, "fov") && object_number(v) && word(p, "deg")) {
        v->degree_suffix = true;
        v->span = span_from(p, v->span.begin);
    }
}

/* Constructor names are also valid bare words in object data. */
static bool object_constructor(parser_t *p, const char *name)
{
    if (!at_word(p, name))
        return false;
    nmf_lexer_t ahead = p->lex;
    nmf_lexer_next(&ahead);
    return ahead.kind == '(';
}

static nmf_ast_value_t *object_value(parser_t *p, unsigned depth, object_context_t context)
{
    if (depth > VALUE_DEPTH) {
        fail(p, "Object fields are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    if (object_constructor(p, "bytes_file")) {
        advance(p);
        nmf_resource_t *resource = allocate(p, sizeof(*resource));
        if (!resource || !need(p, '(') || !string(p, &resource->path) || !need(p, ')'))
            return NULL;
        nmf_text_t file = resource->path.text;
        if (!file.size || has_nul(file) || *file.data == '/' || strpbrk(file.data, "\\:")) {
            fail_at(p, resource->path.span, "Expected a relative resource path");
            return NULL;
        }
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_BYTES, begin);
        if (v) {
            v->resource = resource;
            resource->literal = v;
            *p->resource_tail = resource;
            p->resource_tail = &resource->next;
        }
        return v;
    }
    if ((context == OBJECT_EDIT || context == OBJECT_LITERAL) && object_constructor(p, "object")) {
        nmf_ast_name_t name = word_name(p);
        nmf_ast_expr_t *ref = path(p, 0, name, NULL, false);
        if (p->failed || !ref)
            return NULL;
        const nmf_ast_argument_t *arg = nmf_selector_argument(ref, "object");
        if (!nmf_selector_name(arg) && !nmf_selector_stored_id(arg)) {
            fail_at(p, ref->span, "Expected object(\"name\") or object(file_id: N)");
            return NULL;
        }
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_EXPRESSION, begin);
        if (v)
            v->as.expression = ref;
        return v;
    }
    if (take(p, '&')) {
        if (context == OBJECT_EDIT) {
            fail(p, "Use object(name) or object(file_id: N) for a document reference");
            return NULL;
        }
        nmf_ast_name_t name;
        if (!structural_name(p, &name))
            return NULL;
        /* A path into a script: its names, then perhaps one of its pulses. */
        nmf_buffer_t path = {0};
        nmf_ast_ref_port_t *port = NULL;
        while (!p->failed && !port && take(p, '.')) {
            bool output = at_word(p, "out");
            if (output || at_word(p, "in")) {
                advance(p);
                nmf_ast_name_t pulse;
                port = allocate(p, sizeof(*port));
                if (port && need(p, '[') && p->lex.kind == NMF_TOKEN_STRING && string(p, &pulse) &&
                    need(p, ']')) {
                    if (has_nul(pulse.text))
                        fail_at(p, pulse.span, "A port name cannot contain NUL");
                    else
                        *port = (nmf_ast_ref_port_t){pulse.text, output};
                } else if (!p->failed)
                    fail(p, "Expected a pulse name in quotes, as in &node.in[\"In\"]");
                break;
            }
            nmf_ast_name_t next;
            if (!path.size)
                nmf_append(&path, name.text.data, name.text.size);
            if (!structural_name(p, &next))
                break;
            nmf_append(&path, "\0", 1);
            nmf_append(&path, next.text.data, next.text.size);
        }
        if (path.size && !p->failed)
            name.text = nmf_arena_text(p->arena, path.data, path.size);
        bool failed = path.failed || !name.text.data;
        free(path.data);
        if (failed)
            fail(p, "out of memory");
        if (p->failed)
            return NULL;
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_REF, begin);
        if (v) {
            v->as.text = name.text;
            v->port = port;
        }
        return v;
    }
    if (p->lex.kind == '{')
        return object_fields(p, depth, context);
    bool vector = object_constructor(p, "vec3");
    if (vector)
        advance(p);
    if (vector || p->lex.kind == '[') {
        int end = vector ? ')' : ']';
        if (!need(p, vector ? '(' : '['))
            return NULL;
        struct { nmf_ast_value_t **items; size_t count, capacity; } list = {0};
        while (!p->failed && p->lex.kind != end) {
            if (vector && (list.count == 3 || (p->lex.kind != '-' && p->lex.kind != NMF_TOKEN_INTEGER &&
                                               p->lex.kind != NMF_TOKEN_REAL))) {
                fail(p, "vec3 needs three numeric components");
                return NULL;
            }
            nmf_ast_value_t *item = vector ? signed_number(p) : object_value(p, depth + 1, context);
            if (!item)
                return NULL;
            if (vector && !object_number(item)) {
                fail_at(p, item->span, "Expected a numeric vec3 component");
                return NULL;
            }
            PUSH(p, list, item);
            if (!take(p, ','))
                break;
        }
        if (!need(p, end))
            return NULL;
        if (vector && list.count != 3) {
            fail(p, "vec3 needs three components");
            return NULL;
        }
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_ARRAY, begin);
        if (v) {
            v->vector_literal = vector;
            v->as.array.items = list.items;
            v->as.array.count = list.count;
        }
        return v;
    }
    if (p->lex.kind == NMF_TOKEN_IDENTIFIER && !at_word(p, "true") && !at_word(p, "false") &&
        !at_word(p, "none") && !tagged_prefix(p)) {
        nmf_ast_name_t symbol = word_name(p);
        nmf_ast_value_t *v = new_value(p, NMF_VALUE_TYPE, begin);
        if (v)
            v->as.type.name = symbol;
        return v;
    }
    return value(p, depth);
}

static nmf_ast_value_t *object_fields(parser_t *p, unsigned depth, object_context_t context)
{
    bool body = depth == 0 && context != OBJECT_EDIT;
    bool schema = context == OBJECT_SCHEMA;
    size_t begin = p->lex.span.begin;
    if (!need(p, '{'))
        return NULL;
    nmf_set_t keys = {.arena = p->arena, .same = nmf_set_same_text};
    struct { nmf_ast_field_t *items; size_t count, capacity; } fields = {0};
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_name_t key = {0};
        if (p->lex.kind == NMF_TOKEN_IDENTIFIER)
            key = word_name(p);
        else if (body || p->lex.kind != NMF_TOKEN_STRING || !string(p, &key)) {
            fail(p, "Expected an object field");
            return NULL;
        }
        if (!unique_field(p, &keys, key, true))
            return NULL;
        if (!need(p, ':'))
            return NULL;
        nmf_ast_value_t *item = schema ? type_value(p) : object_value(p, depth + 1, context);
        if (!item)
            return NULL;
        if (!schema && body)
            object_unit(p, key.text, item);
        nmf_ast_field_t field = {key.text, item};
        PUSH(p, fields, field);
        /* A declaration's own body ends every field with ';'. A record in a
         * value position separates fields with ',', as other lists do. */
        if (depth == 0 && context != OBJECT_EDIT) {
            if (p->lex.kind == ',')
                fail(p, "A field of an object body ends with ';'");
            else if (p->lex.kind == '}')
                fail(p, "The last field of an object body also ends with ';'");
            else
                need(p, ';');
        } else if (p->lex.kind == ';') {
            fail(p, "The fields of a record value are separated by ','");
        } else if (!take(p, ','))
            break;
    }
    if (!need(p, '}'))
        return NULL;
    nmf_ast_value_t *v = new_value(p, NMF_VALUE_RECORD, begin);
    if (v) {
        v->as.record.fields = fields.items;
        v->as.record.count = fields.count;
    }
    return v;
}

/* Recognize definitions only in the schema positions that can supply
 * them. Deciding whether a particular slot exists needs the linked graph. */
typedef enum { OTHER, DOC, SCRIPTS, SETTINGS, INPUTS, SLOTS, STORAGE } storage_site_t;

static bool identity_value(const nmf_ast_value_t *v)
{
    if (!v || v->kind != NMF_VALUE_REF || v->port)
        return false;
    const char *sep = memchr(v->as.text.data, 0, v->as.text.size);
    return !sep || !memchr(sep + 1, 0, v->as.text.size - (size_t)(sep + 1 - v->as.text.data));
}

static void storage_syntax(parser_t *p, const nmf_ast_value_t *v, storage_site_t site)
{
    if (v->kind != NMF_VALUE_RECORD)
        return;
    const nmf_ast_value_t *packed = nmf_ast_record_field(v, "packed");
    if (packed || site == INPUTS || site == SLOTS) {
        const nmf_ast_value_t *constant = nmf_ast_record_field(v, "constant");
        if ((site != INPUTS && site != SLOTS) || !identity_value(packed) ||
            (constant && (site != INPUTS || !identity_value(constant))) ||
            v->as.record.count != 1 + (size_t)!!constant)
            fail_at(p, v->span, "Expected a packed slot, with optional constant only for an input");
        return;
    }
    if (site == STORAGE) {
        static const char *const roles[] = {"local", "pin", "pout", "setting", "target", "wire", "expose"};
        const nmf_ast_value_t *position = NULL;
        for (size_t i = 0; !position && i < sizeof roles / sizeof *roles; ++i)
            position = nmf_ast_record_field(v, roles[i]);
        if (!position || position->kind != NMF_VALUE_REF || position->port ||
            !identity_value(nmf_ast_record_field(v, "parameter")) || v->as.record.count != 2)
            fail_at(p, v->span, "Expected one storage role and one parameter reference");
        return;
    }
    for (size_t i = 0; i < v->as.record.count && !p->failed; ++i) {
        const nmf_ast_field_t *field = v->as.record.fields + i;
        const nmf_ast_value_t *child = field->value;
        nmf_text_t key = field->key;
        storage_site_t next = OTHER;
        if (nmf_text_is(key, "storage")) {
            if (site != DOC || child->kind != NMF_VALUE_ARRAY || !child->as.array.count) {
                fail_at(p, child->span, "storage requires a nonempty list in document");
                return;
            }
            next = STORAGE;
        } else if (site == DOC && nmf_text_is(key, "script_bindings"))
            next = SCRIPTS;
        else if (site == SCRIPTS && nmf_text_is(key, "settings"))
            next = SETTINGS;
        else if (site == SETTINGS && nmf_text_is(key, "pins"))
            next = INPUTS;
        else if (site == SETTINGS && (nmf_text_is(key, "locals") || nmf_text_is(key, "pouts")))
            next = SLOTS;
        if (child->kind == NMF_VALUE_ARRAY) {
            for (size_t j = 0; j < child->as.array.count && !p->failed; ++j) {
                const nmf_ast_value_t *row = child->as.array.items[j];
                if (next == STORAGE && row->kind != NMF_VALUE_RECORD)
                    fail_at(p, row->span, "Expected a storage row");
                storage_syntax(p, row, next);
            }
        } else
            storage_syntax(p, child, next == SETTINGS ? SETTINGS : OTHER);
    }
}

static bool authored_object(parser_t *p, nmf_ast_root_t *root, nmf_root_kind_t kind)
{
    root->kind = kind;
    bool schema = kind == NMF_ROOT_CLASS;
    if (schema && root->attribute_count &&
        (!attribute(root, "class") ||
         root->attribute_count != 1u + !!attribute(root, "section") + !!attribute(root, "format") ||
         (attribute(root, "format") && !attribute(root, "section")))) {
        fail(p, "An extern class expects a class ID and optionally a section and format");
        return false;
    }
    if (kind != NMF_ROOT_DOCUMENT) {
        /* An object may be named by a string, as references to it can be:
         * a lifted document names a graph's parameter "graph.path.name". */
        if (!(schema ? identifier(p, &root->name) : structural_name(p, &root->name)))
            return false;
        if (!schema || p->lex.kind == ':')
            if (!need(p, ':') || !qualified_type(p, &root->as.object.type))
                return false;
    }
    root->as.object.fields = object_fields(p, 0, schema ? OBJECT_SCHEMA : OBJECT_BODY);
    if (root->as.object.fields)
        storage_syntax(p, root->as.object.fields, kind == NMF_ROOT_DOCUMENT ? DOC : OTHER);
    return root->as.object.fields != NULL && !p->failed;
}

static bool object_assignment(parser_t *p, nmf_ast_argument_t *update)
{
    if (p->lex.kind != NMF_TOKEN_IDENTIFIER) {
        fail_found(p, "Expected an object field path but found %s");
        return false;
    }
    nmf_ast_name_t key = word_name(p);
    /* In object data, target[0] is an indexed field, never a behavior port. */
    update->key = path(p, 0, key, NULL, false);
    if (!update->key || p->failed)
        return false;
    const nmf_ast_expr_t *target = update->key;
    for (size_t i = 0; i < target->as.path.count; ++i) {
        const nmf_ast_postfix_t *step = target->as.path.postfix + i;
        if (step->kind == NMF_POSTFIX_CALL) {
            nmf_ast_expr_t call = *target;
            call.as.path.count = 1;
            const nmf_ast_argument_t *arg = nmf_selector_argument(&call, "member");
            if (i || target->as.path.count < 2 || target->as.path.postfix[1].kind != NMF_POSTFIX_MEMBER ||
                (!nmf_selector_name(arg) && !nmf_selector_stored_id(arg))) {
                fail_at(p, target->span, "Expected member(\"name\").field or member(file_id: N).field");
                return false;
            }
        } else if (step->kind == NMF_POSTFIX_INDEX) {
            const nmf_ast_expr_t *index = step->as.index;
            if (index->kind != NMF_EXPR_VALUE || index->as.value->kind != NMF_VALUE_UNSIGNED ||
                index->as.value->as.unsigned_integer > UINT32_MAX) {
                fail_at(p, index->span, "Expected a nonnegative integer field index");
                return false;
            }
        }
    }
    if (!need(p, '='))
        return false;
    nmf_ast_value_t *v = object_value(p, 0, OBJECT_EDIT);
    if (!v)
        return false;
    if (!target->as.path.count)
        object_unit(p, key.text, v);
    /* Preserve the existing enum expression shape used by scene edits. */
    if (v->kind == NMF_VALUE_TYPE) {
        update->value = new_expr(p, NMF_EXPR_PATH, v->span.begin);
        if (update->value)
            update->value->as.path.name = v->as.type.name;
    } else {
        update->value = value_expr(p, v);
    }
    return update->value && need(p, ';');
}

/* The argument shapes are syntax. Binding against a particular source
 * document and checking its digest stay in the file adapter. */
static bool object_overlay(parser_t *p, nmf_ast_root_t *out, nmf_ast_expr_t *subject)
{
    if (p->failed)
        return false;
    bool manager = nmf_text_is(subject->as.path.name.text, "manager");
    const nmf_ast_argument_t *object = nmf_selector_argument(subject, "object");
    if (manager) {
        const nmf_ast_argument_t *arg = nmf_selector_argument(subject, "manager");
        if (!arg || arg->key || arg->value->kind != NMF_EXPR_VALUE ||
            arg->value->as.value->kind != NMF_VALUE_GUID) {
            fail_at(p, subject->span, "Expected manager(guid\"...\")");
            return false;
        }
    } else if (nmf_text_is(subject->as.path.name.text, "document")) {
        if (subject->as.path.count != 1 || subject->as.path.postfix->kind != NMF_POSTFIX_CALL ||
            subject->as.path.postfix->as.call.count) {
            fail_at(p, subject->span, "Expected document() without arguments");
            return false;
        }
    } else if (!nmf_selector_name(object) && !nmf_selector_stored_id(object)) {
        fail_at(p, subject->span, "Expected object(\"name\") or object(file_id: N)");
        return false;
    }
    out->kind = NMF_ROOT_OBJECT_OVERLAY;
    out->as.object_overlay.selector = subject;
    if (!need(p, '{'))
        return false;
    if (word(p, "delete")) {
        if (!nmf_selector_stored_id(object)) {
            fail_at(p, subject->span, "Deletion requires object(file_id: N)");
            return false;
        }
        out->as.object_overlay.remove = true;
        return need(p, ';') && need(p, '}');
    }
    struct {
        nmf_ast_argument_t *items;
        size_t count, capacity;
    } updates = {0};
    do {
        nmf_ast_argument_t update = {0};
        if (!need_word(p, "set") || !object_assignment(p, &update))
            return false;
        if (manager && (updates.count || update.key->as.path.count ||
                        !nmf_text_is(update.key->as.path.name.text, "chunk") ||
                        update.value->kind != NMF_EXPR_VALUE || update.value->as.value->kind != NMF_VALUE_BYTES)) {
            fail_at(p, update.key->span, "A manager edit requires one set chunk = bytes\"...\";");
            return false;
        }
        PUSH(p, updates, update);
    } while (!p->failed && p->lex.kind != '}');
    out->as.object_overlay.updates = (nmf_ast_arguments_t){updates.items, updates.count};
    return need(p, '}');
}
