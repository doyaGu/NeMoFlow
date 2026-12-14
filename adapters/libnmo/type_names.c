#include "type_names.h"
#include "src/language/ast.h"
#include "src/language/literal.h"
#include "src/model/parameter_types.h"
#include "object/nmo_object_enum_defs.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char types_library[] = "types";

void nmf_type_names_open(nmf_type_names_t *names, const nmf_libraries_t *libraries,
                         const nmo_type_registry_t *registry)
{
    *names = (nmf_type_names_t){.registry = registry};
    const char *text = NULL;
    size_t size = 0;
    if (!libraries || !libraries->read || libraries->read(libraries->user, types_library, &text, &size) != NMF_OK)
        return;
    nmf_text_t copy = nmf_arena_text(&names->arena, text, size);
    if (!copy.data ||
        nmf_source_parse((nmf_source_t){types_library, copy.data, copy.size}, &names->library, NULL) != NMO_OK)
        names->library = NULL;
}

void nmf_type_names_close(nmf_type_names_t *names)
{
    nmf_ast_destroy(names->library);
    nmf_arena_release(&names->arena);
    *names = (nmf_type_names_t){0};
}

static bool declared_guid(const nmf_ast_root_t *root, nmo_guid_t *guid)
{
    for (size_t i = 0; i < root->attribute_count; ++i) {
        const nmf_ast_attribute_t *a = &root->attributes[i];
        uint32_t d1, d2;
        char end;
        if (nmf_text_is(a->name.text, "guid") && a->value && a->value->kind == NMF_VALUE_GUID &&
            a->value->as.text.size == 17 &&
            sscanf(a->value->as.text.data, "%8" SCNx32 "-%8" SCNx32 "%c", &d1, &d2, &end) == 2) {
            *guid = (nmo_guid_t){d1, d2};
            return true;
        }
    }
    return false;
}

/* The library's declaration of this name, the first of them. */
static bool library_guid(const nmf_type_names_t *names, nmf_text_t name, nmo_guid_t *guid)
{
    for (size_t i = 0; names->library && i < names->library->root_count; ++i) {
        const nmf_ast_root_t *root = names->library->roots[i];
        if (root->kind == NMF_ROOT_TYPE && nmf_text_equal(root->name.text, name) && declared_guid(root, guid))
            return true;
    }
    return false;
}

bool nmf_type_guid(const nmf_type_names_t *names, nmf_text_t name, nmo_guid_t *guid)
{
    if (!name.size || memchr(name.data, 0, name.size))
        return false;
    char *text = malloc(name.size + 1);
    if (!text)
        return false;
    memcpy(text, name.data, name.size);
    text[name.size] = 0;
    const nmf_word_t *word = nmf_word_of_name(text);
    bool found = true;
    if (word)
        *guid = (nmo_guid_t){word->guid.d1, word->guid.d2};
    else if (!library_guid(names, name, guid))
        found = names->registry && nmo_type_registry_name_to_guid(names->registry, text, guid) == NMO_OK;
    free(text);
    return found;
}

const char *nmf_type_name(nmf_type_names_t *names, nmo_guid_t guid)
{
    const nmf_word_t *word = nmf_word_of_guid((nmf_guid_t){guid.d1, guid.d2});
    if (word)
        return word->word;
    nmo_guid_t back;
    for (size_t i = 0; names->library && i < names->library->root_count; ++i) {
        const nmf_ast_root_t *root = names->library->roots[i];
        if (root->kind != NMF_ROOT_TYPE || !declared_guid(root, &back) || !nmo_guid_equals(back, guid) ||
            !root->name.text.size)
            continue;
        if (!nmf_type_guid(names, root->name.text, &back) || !nmo_guid_equals(back, guid))
            break;
        return nmf_arena_text(&names->arena, root->name.text.data, root->name.text.size).data;
    }
    const char *name = names->registry ? nmo_type_registry_guid_to_name(names->registry, guid) : NULL;
    if (!name || !*name || !nmf_literal_valid_utf8((nmf_text_t){name, strlen(name)}) ||
        !nmf_type_guid(names, (nmf_text_t){name, strlen(name)}, &back) || !nmo_guid_equals(back, guid))
        return NULL;
    return name;
}

const nmo_type_descriptor_t *nmf_named_values(const nmo_type_registry_t *registry, nmo_guid_t guid)
{
    const nmo_type_descriptor_t *t = registry ? nmo_type_registry_find_by_guid(registry, guid) : NULL;
    return t && t->engine.member_count &&
                   (t->engine.parameter_flags & (CKPARAMETERTYPE_ENUMS | CKPARAMETERTYPE_FLAGS)) &&
                   !(t->engine.parameter_flags & CKPARAMETERTYPE_STRUCT) && t->engine.default_size == 4
               ? t
               : NULL;
}

bool nmf_named_values_flags(const nmo_type_descriptor_t *t)
{
    return t->engine.parameter_flags & CKPARAMETERTYPE_FLAGS;
}

bool nmf_named_value_member(void *user, size_t index, const char **name, int32_t *value)
{
    const nmo_type_descriptor_t *t = user;
    if (index >= t->engine.member_count)
        return false;
    *name = t->engine.members[index].name;
    *value = t->engine.members[index].value;
    return true;
}
