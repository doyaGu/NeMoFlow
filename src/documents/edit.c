/* Static write sets are expressed in the original document's namespace.
 * Different selectors can still alias after binding. The adapter repeats
 * overlap and deletion checks on the resolved slots and saved identities. */
#include "objects.h"
#include "../language/selector.h"

typedef nmf_ast_expr_t expr_t;
typedef nmf_ast_root_t root_t;

bool nmf_doc_alternative(nmf_text_t a, nmf_text_t b)
{
    static const char *const pairs[][2] = {{"texture", "textures"}, {"local_position", "world_matrix"},
                                           {"primitive", "obj"},    {"initial_position", "initial_condition"},
                                           {"data", "value"},       {"data", "reference"},
                                           {"reference", "value"},  {"chunk", "sections"}};
    for (size_t i = 0; i < sizeof(pairs) / sizeof(*pairs); ++i)
        if ((nmf_text_is(a, pairs[i][0]) && nmf_text_is(b, pairs[i][1])) ||
            (nmf_text_is(b, pairs[i][0]) && nmf_text_is(a, pairs[i][1])))
            return true;
    return false;
}

static bool same_prefix(const expr_t *a, const expr_t *b)
{
    nmf_ast_expr_t x = *a, y = *b;
    size_t n = x.as.path.count < y.as.path.count ? x.as.path.count : y.as.path.count;
    x.as.path.count = y.as.path.count = n;
    if (nmf_ast_expr_equal(&x, &y))
        return true;
    if (nmf_doc_alternative(x.as.path.name.text, y.as.path.name.text))
        return true;
    if (n < 2 || !nmf_text_is(x.as.path.name.text, "member") ||
        x.as.path.postfix[0].kind != NMF_POSTFIX_CALL || y.as.path.postfix[0].kind != NMF_POSTFIX_CALL)
        return false;
    x.as.path.count = y.as.path.count = 1;
    return nmf_ast_expr_equal(&x, &y) &&
           nmf_doc_alternative(x.as.path.postfix[1].as.member.text, y.as.path.postfix[1].as.member.text);
}

static bool needs_id(const nmf_ast_value_t *v)
{
    if (v->kind == NMF_VALUE_EXPRESSION)
        return nmf_selector_stored_id(nmf_selector_argument(v->as.expression, "object")) != 0;
    if (v->kind == NMF_VALUE_RECORD)
        for (size_t i = 0; i < v->as.record.count; i++)
            if (needs_id(v->as.record.fields[i].value))
                return true;
    if (v->kind == NMF_VALUE_ARRAY)
        for (size_t i = 0; i < v->as.array.count; i++)
            if (needs_id(v->as.array.items[i]))
                return true;
    return false;
}

const char *nmf_doc_edit_error(const nmf_ast_t *tree, nmf_span_t *site)
{
    const nmf_ast_value_t *base = NULL;
    bool managers = false, replacement = false;
    for (size_t i = 0; i < tree->root_count; ++i) {
        const root_t *r = tree->roots[i];
        if (r->kind != NMF_ROOT_OBJECT_OVERLAY)
            continue;
        const expr_t *selector = r->as.object_overlay.selector;
        const nmf_ast_attribute_t *digest = nmf_ast_attribute(r, "base_sha256");
        bool document = nmf_text_is(selector->as.path.name.text, "document");
        bool manager = nmf_text_is(selector->as.path.name.text, "manager");
        *site = selector->span;
        if (digest) {
            if (base && !nmf_ast_value_equal(base, digest->value))
                return "E_FLOW_PRECONDITION: conflicting base_sha256 in document batch";
            base = digest->value;
        } else if (document || manager || nmf_selector_stored_id(nmf_selector_argument(selector, "object")))
            return "E_FLOW_PRECONDITION: document edit requires base_sha256";
        replacement |= manager;
        const nmf_ast_arguments_t updates = r->as.object_overlay.updates;
        for (size_t j = 0; j < updates.count; ++j) {
            const expr_t *key = updates.items[j].key, *value = updates.items[j].value;
            *site = key->span;
            nmf_text_t name = key->as.path.name.text;
            if (nmf_text_is(name, "id"))
                return "E_FLOW_OBJECT: file identity is immutable";
            if (document) {
                if (!nmf_text_is(name, "files") && !nmf_text_is(name, "plugins") && !nmf_text_is(name, "managers"))
                    return "E_FLOW_OBJECT: only files, plugins and managers are writable document fields";
                managers |= nmf_text_is(name, "managers");
            }
            if (!digest && nmf_text_is(name, "member") && key->as.path.count &&
                key->as.path.postfix[0].kind == NMF_POSTFIX_CALL &&
                nmf_selector_stored_id(&key->as.path.postfix[0].as.call.items[0]))
                return "E_FLOW_PRECONDITION: member file_id requires base_sha256";
            if (!digest && value->kind == NMF_EXPR_VALUE && needs_id(value->as.value)) {
                *site = value->span;
                return "E_FLOW_PRECONDITION: object file_id requires base_sha256";
            }
        }
        if (managers && replacement)
            return "E_FLOW_RECORDS: overlapping manager assignments";
        for (size_t k = 0; k <= i; ++k) {
            const root_t *prior = tree->roots[k];
            if (prior->kind != NMF_ROOT_OBJECT_OVERLAY ||
                !nmf_ast_expr_equal(selector, prior->as.object_overlay.selector))
                continue;
            if (k != i && manager)
                return "E_FLOW_RECORDS: duplicate manager replacement";
            if (k != i && (r->as.object_overlay.remove || prior->as.object_overlay.remove))
                return r->as.object_overlay.remove && prior->as.object_overlay.remove
                         ? "E_FLOW_DELETE: duplicate deletion"
                         : "E_FLOW_DELETE: cannot edit and delete the same object";
            const nmf_ast_arguments_t before = prior->as.object_overlay.updates;
            for (size_t j = 0; j < updates.count; ++j)
                for (size_t h = 0; h < (k == i ? j : before.count); ++h)
                    if (same_prefix(before.items[h].key, updates.items[j].key)) {
                        *site = updates.items[j].key->span;
                        return "E_FLOW_OBJECT: overlapping field assignments";
                    }
        }
    }
    return NULL;
}
