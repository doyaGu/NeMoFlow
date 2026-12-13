#ifndef NMF_LANGUAGE_READABLE_H
#define NMF_LANGUAGE_READABLE_H

#include "../model/set.h"
#include "ast.h"

/* Names live in the set's arena. The result is a plain NMF identifier. */
bool nmf_readable_reserve(nmf_set_t *, nmf_text_t);
nmf_text_t nmf_readable_name(nmf_set_t *, nmf_text_t display, const char *prefix, const char *suffix);
bool nmf_readable_generic_port(nmf_text_t);
bool nmf_readable_document(nmf_ast_t *, nmf_buffer_t *);

#endif
