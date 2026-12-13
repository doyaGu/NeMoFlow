#ifndef NMF_LANGUAGE_OBJECTS_H
#define NMF_LANGUAGE_OBJECTS_H

#include "static.h"
#include "frontend.h"

/* IDs in the Virtools class registry. Never parameter or prototype GUIDs. */
typedef enum {
    NMF_DOC_OBJECT = 1, NMF_DOC_SCRIPT = 8, NMF_DOC_SCENE = 10, NMF_DOC_SCENE_OBJECT = 11,
    NMF_DOC_BE = 19, NMF_DOC_LEVEL = 21, NMF_DOC_GROUP = 23, NMF_DOC_MATERIAL = 30,
    NMF_DOC_TEXTURE = 31, NMF_DOC_MESH = 32, NMF_DOC_ENTITY = 33, NMF_DOC_CAMERA = 34,
    NMF_DOC_TARGET_CAMERA = 35, NMF_DOC_LIGHT = 38, NMF_DOC_TARGET_LIGHT = 39, NMF_DOC_3DOBJECT = 41, NMF_DOC_PARAMETER = 46, NMF_DOC_ARRAY = 52
} nmf_doc_class_t;

/* The native class table reserves the first range, including managers. */
static inline bool nmf_plugin_class(unsigned id) { return id >= 94 && id <= INT32_MAX; }
/* Non-file chunks store saved object IDs, never table positions. */
typedef uint32_t (*nmf_plugin_id_fn)(const void *, nmf_text_t);
typedef bool (*nmf_plugin_symbol_fn)(const void *, uint32_t, nmf_buffer_t *);
bool nmf_plugin_child_write(const nmf_ast_value_t *, nmf_buffer_t *, nmf_plugin_id_fn, const void *);
bool nmf_plugin_child_read(const void *, size_t, nmf_buffer_t *, nmf_plugin_symbol_fn, const void *);
bool nmf_plugin_sections(unsigned id, const nmf_ast_value_t *sections, nmf_buffer_t *binary,
                         nmf_plugin_id_fn resolve, const void *context);
/* A projected document borrows its class declaration until it is printed. */
bool nmf_plugin_lift_class(nmf_ast_t *tree, nmf_ast_root_t *schema, bool *changed);
bool nmf_plugin_project(unsigned id, const void *bytes, size_t size, nmf_buffer_t *text,
                        nmf_plugin_symbol_fn symbol, const void *context);
const char *nmf_doc_class_name(unsigned id);
bool nmf_doc_derives(unsigned id, unsigned base);
double nmf_doc_number(const nmf_ast_value_t *value);
const char *nmf_doc_word(const nmf_ast_value_t *value);
size_t nmf_doc_index(const nmf_ast_t *, nmf_text_t);
bool nmf_records_valid(const nmf_ast_value_t *);
bool nmf_doc_authored(const nmf_ast_t *);
void nmf_doc_check(nmf_static_t *, const nmf_sources_t *sources, nmf_ast_t *expanded);
/* Supported versions share the indexed object table and section codec.
 * A version number alone says nothing about individual class layouts. */
static inline bool nmf_indexed_document(const nmf_ast_value_t *body)
{
    const nmf_ast_value_t *v = nmf_ast_record_field(body, "format");
    return v && v->kind == NMF_VALUE_UNSIGNED &&
           (v->as.unsigned_integer == 8 || v->as.unsigned_integer == 9) &&
           !nmf_ast_record_field(body, "records");
}
bool nmf_v8_lower(nmf_static_t *, nmf_ast_t *);
bool nmf_v8_project(const nmf_ast_value_t *, nmf_buffer_t *, char *, size_t);
bool nmf_v8_script_document(const nmf_ast_t *);
bool nmf_v8_lift_scripts(nmf_ast_t *, bool, const struct nmf_catalog *, nmf_buffer_t *, size_t *);
bool nmf_v8_restore_scripts(nmf_static_t *, nmf_ast_t *, nmf_ast_root_t *, nmf_ast_root_t ***, size_t *);
#endif
