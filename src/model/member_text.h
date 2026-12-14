#ifndef NMF_MODEL_MEMBER_TEXT_H
#define NMF_MODEL_MEMBER_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common.h"
#include "original_values.h"

/* A value of an enum or flags type written by its members' names: an enum's
 * as the one member it is, a flags type's as the members it sets joined by
 * " | ". Reading and writing are exact: a text reads back the value it was
 * written for. */

/* The value `text` names; false for a name no member has, an empty part, or
 * an enum value of more than one name. */
bool nmf_member_text_read(const char *text, size_t length, bool flags, nmf_original_member_fn member,
                          void *user, int32_t *out);

/* `value` by its members' names, appended to `b`; false, with `b` as it
 * was, when no names read back as exactly that value. */
bool nmf_member_text_write(nmf_buffer_t *b, int32_t value, bool flags, nmf_original_member_fn member,
                           void *user);

#endif
