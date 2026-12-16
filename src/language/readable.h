#ifndef NMF_LANGUAGE_READABLE_H
#define NMF_LANGUAGE_READABLE_H

#include "../model/set.h"
#include "ast.h"

/* Names live in the set's arena. The result is a plain NMF identifier. */
bool nmf_readable_reserve(nmf_set_t *, nmf_text_t);
nmf_text_t nmf_readable_name(nmf_set_t *, nmf_text_t display, const char *prefix, const char *suffix);
bool nmf_readable_generic_port(nmf_text_t);
/* A lifted document notes, on the line before a slot it shows linked in a
 * node, the parameter at the link's other end, for the readable pass to
 * name a slot with a generic name after. Comments do not change the file. */
#define NMF_READABLE_NAME_HINT "// nmf name from: "
bool nmf_readable_document(nmf_ast_t *, nmf_buffer_t *);

#endif
