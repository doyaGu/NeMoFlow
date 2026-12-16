#ifndef NMF_DECOMPILE_VALUE_NAMES_H
#define NMF_DECOMPILE_VALUE_NAMES_H

#include "../language/ast.h"

/* Name the records of an anchored tree. First the names `edited`
 * (optional), a source checked against an earlier decompile of the same
 * file, gives its saved objects (nmf_ast_rename_from); then the nodes still
 * called by their block's name after the constant value they are given,
 * `send` and MenuLoad for a Send Message given message("Menu_Load"), or else
 * what their target or first input reads; and operations still named by
 * file ID after what they compute, getName for Get Name. Two of one name in
 * a scope take numbers after it. A node whose symbol was its saved name
 * keeps that name as its raw_name. When the names of `edited` would make a
 * reference name something else nothing is renamed and the result is
 * NMF_INVALID_SOURCE, with `problems` (optional) saying why. */
nmf_status_t nmf_decompile_names(nmf_ast_t *tree, const nmf_ast_t *edited, nmf_buffer_t *problems);

#endif
