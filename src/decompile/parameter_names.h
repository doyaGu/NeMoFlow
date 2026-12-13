#ifndef NMF_DECOMPILE_PARAMETER_NAMES_H
#define NMF_DECOMPILE_PARAMETER_NAMES_H

#include "../language/ast.h"

/* The saved name of the parameter with this file ID; NULL when there is
 * none. */
typedef const char *(*nmf_saved_name_fn)(void *user, uint32_t file_id);

/* Give each saved parameter that the links of an anchored script write as
 * file_id(N) a ref at the top of that script, so the links can use a name:
 * its saved name, followed by _N when that is taken or no name can be
 * written, unique in the script and never the name of a declaration there.
 * Each ref also names the parameter's saved type, from `saved_type`.
 * Refs follow the order the links first use them. */
nmf_status_t nmf_decompile_parameter_names(nmf_ast_t *tree, nmf_saved_name_fn saved_name,
                                           nmf_saved_name_fn saved_type, void *user);

#endif
