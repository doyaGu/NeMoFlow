#ifndef NMF_DOCUMENTS_OBJECTS_H
#define NMF_DOCUMENTS_OBJECTS_H

/* Documents: object declarations and indexed documents, checked and lowered
 * to the file writer's input, and the projection back to declarations. It
 * sits above the language, which reaches it through nmf_document_hooks. */
#include "../language/static.h"
#include "../language/frontend.h"
#include "../language/readable.h"

bool nmf_doc_alternative(nmf_text_t, nmf_text_t);
const char *nmf_doc_edit_error(const nmf_ast_t *, nmf_span_t *site);

/* IDs in the Virtools class registry. Never parameter or prototype GUIDs. */
typedef enum {
    NMF_DOC_OBJECT = 1, NMF_DOC_SCRIPT = 8, NMF_DOC_SCENE = 10, NMF_DOC_SCENE_OBJECT = 11,
    NMF_DOC_ANIMATION = 16, NMF_DOC_KEYED_ANIMATION = 18, NMF_DOC_BE = 19,
    NMF_DOC_LEVEL = 21, NMF_DOC_GROUP = 23, NMF_DOC_SOUND = 24, NMF_DOC_WAVE_SOUND = 25,
    NMF_DOC_ENTITY2D = 27, NMF_DOC_MATERIAL = 30,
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
unsigned nmf_doc_native_class(nmf_text_t name);
const char *nmf_doc_class_name(unsigned id);
bool nmf_doc_derives(unsigned id, unsigned base);
double nmf_doc_number(const nmf_ast_value_t *value);
const char *nmf_doc_word(const nmf_ast_value_t *value);
size_t nmf_doc_index(const nmf_ast_t *, nmf_text_t);
bool nmf_records_valid(const nmf_ast_value_t *);
bool nmf_doc_authored(const nmf_ast_t *);
void nmf_doc_check(nmf_static_t *, const nmf_sources_t *sources, nmf_ast_t *expanded);

/* `entry` is the entry source as written, with its imports. */
bool nmf_indexed_lower(nmf_static_t *, nmf_ast_t *, const nmf_sources_t *sources);
/* The sub-chunk bytes a parameter stores for a state record; false with
 * the reason in `why` for a record no state encoder takes. */
bool nmf_indexed_state_chunk(const nmf_ast_value_t *state, nmf_buffer_t *out, const char **why);
/* `geometry`: write each mesh's faces and vertices as one `geometry` byte field. */
bool nmf_indexed_project(const nmf_ast_value_t *, nmf_buffer_t *, bool geometry, char *, size_t);
bool nmf_has_indexed_document(const nmf_ast_t *);
/* Same-frame loops the saved document has and no proof bounds: the file IDs
 * of each loop's ports in order, each loop ended by 0. */
typedef struct nmf_loop_ports {
    const uint32_t *ids;
    size_t count;
} nmf_loop_ports_t;
/* kept: names an earlier source gave the saved objects, or NULL. loops: the
 * loops a lifted emit marks, or NULL. */
bool nmf_indexed_lift_scripts(nmf_ast_t *, bool, const struct nmf_catalog *, const nmf_readable_kept_t *kept,
                              const nmf_loop_ports_t *loops, nmf_buffer_t *, size_t *);
bool nmf_document_names(nmf_ast_t *, const struct nmf_catalog *, nmf_readable_kept_t *);
bool nmf_persistent_source(nmf_ast_t *, const struct nmf_catalog *, const uint32_t *, size_t, nmf_buffer_t *);
bool nmf_indexed_restore_scripts(nmf_static_t *, nmf_ast_t *, const nmf_sources_t *sources, nmf_ast_root_t *,
                                 nmf_ast_root_t ***, size_t *);

/* What elaboration calls of this layer. */
extern const nmf_document_hooks_t nmf_document_hooks;
#endif
