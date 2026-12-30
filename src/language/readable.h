#ifndef NMF_LANGUAGE_READABLE_H
#define NMF_LANGUAGE_READABLE_H

#include "../model/set.h"
#include "ast.h"

/* Names live in the set's arena. The result is a plain NMF identifier. */
bool nmf_readable_reserve(nmf_set_t *, nmf_text_t);
nmf_text_t nmf_readable_name(nmf_set_t *, nmf_text_t display, const char *prefix, const char *suffix);
bool nmf_readable_generic_port(nmf_text_t);
bool nmf_restore_inputs(nmf_ast_items_t *, nmf_arena_t *);
void nmf_readable_standalone(nmf_buffer_t *, nmf_arena_t *, const nmf_ast_root_t *);
/* A lifted document notes, on the line before a slot it shows linked in a
 * node, the parameter at the link's other end, for the readable pass to
 * name a slot with a generic name after. Comments do not change the file. */
#define NMF_READABLE_NAME_HINT "// nmf name from: "
/* Before that, the saved name of a slot the lift left its name out of,
 * because the node's prototype gives it. */
#define NMF_READABLE_DISPLAY_HINT "// nmf display: "
/* Before both, a packed node's slot a readable source leaves out: its
 * binding names it, and its node and prototype say all it holds. */
#define NMF_READABLE_IMPLIED_HINT "// nmf implied"
/* Before an implied pin's constant: the pin it feeds, whose name, with
 * "#value" after it, names the constant too, so restoring finds it. */
#define NMF_READABLE_VALUE_HINT "// nmf value of: "

/* Names an earlier source gave saved objects, by file ID: each object
 * declaration with an id, and each behavior its document binds by path.
 * A decompile keeps them where they are plain names, and names the rest
 * around them. */
typedef struct {
    struct nmf_kept_name *entries;
    size_t count;
    nmf_set_t positions; /* Prior graph and parameter -> local declaration. */
} nmf_readable_kept_t;
typedef const nmf_ast_value_t *(*nmf_interface_fn)(void *, const nmf_ast_item_t *, const nmf_ast_value_t *);
bool nmf_readable_keep(const nmf_ast_t *source, nmf_arena_t *, nmf_readable_kept_t *, nmf_interface_fn, void *);
/* The plain name kept for a file ID, its last path part, or empty. */
nmf_text_t nmf_readable_kept(const nmf_readable_kept_t *, const nmf_ast_value_t *id);
/* The name kept for a packed node's pulse, by its node's file ID, its lane
 * (1 for outputs) and its place there. */
nmf_text_t nmf_readable_kept_pulse(const nmf_readable_kept_t *, const nmf_ast_value_t *node, int output,
                                   size_t place);
bool nmf_readable_document(nmf_ast_t *, nmf_buffer_t *, const nmf_readable_kept_t *, bool, bool);

void nmf_readable_value(nmf_buffer_t *, const char *, const nmf_ast_value_t *, int indent, bool inline_value);
#endif
