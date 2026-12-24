#ifndef NMF_MODEL_ORIGINAL_VALUES_H
#define NMF_MODEL_ORIGINAL_VALUES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common.h"
#include "nmf/host.h"

/* How the original writes a value of some parameter types as text: the way
 * its export and a host's catalog give a default. Each reads one whole text,
 * and is false for a text that is not of its form. */

/* TRUE or FALSE, in any of the spellings the original uses, or 1 or 0. */
bool nmf_original_read_bool(const char *text, bool *out);
/* A float as C writes it, with or without the `f` after it. */
bool nmf_original_read_float(const char *text, double *out);
/* A percentage: a number out of a hundred, with or without `%`, as the
 * fraction it is. */
bool nmf_original_read_percentage(const char *text, double *fraction);
/* A time, "0m 3s 0ms", in milliseconds. */
bool nmf_original_read_time(const char *text, double *milliseconds);
/* An angle as the original reads one, "0:90", in radians. It reads the two
 * numbers as sscanf does ("%d:%f": what the text leaves out is zero) and
 * adds them as degrees: the first is written as whole turns but read back
 * as degrees. Every text is some angle. */
bool nmf_original_read_angle(const char *text, double *radians);
/* The degrees the original reads as `radians`. Its factor is short of the
 * exact one, so half a turn is a little more than its 180. */
double nmf_original_degrees(double radians);
/* The parameter type the original gives a class that has none of its own,
 * another class's (CK2_3D.dll's Register: Grid takes 3D Entity's, Keyed
 * Animation Animation's); false for any other class. */
bool nmf_original_class_parameter(int class_id, nmf_guid_t *out);
/* Whether the original reads a text of a type by what the system it runs
 * on calls things, so that what a text means is not known here: a key's
 * name is what Windows gives it (InputManager matches GetKeyNameText's
 * names, "Up" on one system, "Up Arrow" on another, and takes 0 for
 * none). */
bool nmf_original_system_names(nmf_guid_t type);
/* Whether the original registers a type without a string function, so that
 * a default's text does not change what a new value is: zero. Pointer. */
bool nmf_original_reads_no_text(nmf_guid_t type);
/* Whether a value of a type is a parameter type: Registered Parameter.
 * The original keeps the type's index, which depends on what the running
 * engine has registered (CKParameterManager::RegisterParameterType takes
 * the first free place), and saves the type's guid (CKParameter::Save,
 * ParameterTypeToGuid); a new value is index 0, the type None. */
bool nmf_original_names_types(nmf_guid_t type);
/* An int as the original reads one (CK2.dll's CKIntStringFunc): what
 * sscanf "%d" makes of the text, zero when it begins with no number. Every
 * text is some int. */
int32_t nmf_original_read_int(const char *text);
/* A member of an enum or flags type by its position: its name (NULL for
 * none) and value; false past the last. */
typedef bool (*nmf_original_member_fn)(void *user, size_t index, const char **name,
                                       int32_t *value);
/* Whether the original fills the members of an enum type while it runs:
 * the classes every plug-in registers, the fonts of the system. What lists
 * them, an export or a catalog, has those of the moment it was made. (The
 * parameter types are such an enum too, but a value of one is the type
 * itself: nmf_original_names_types.) */
bool nmf_original_runtime_members(nmf_guid_t type);
/* A value of an enum or flags type `type` as the original reads one
 * (CK2.dll's CKEnumStringFunc and CKFlagsStringFunc). An enum's whole text
 * is a member's name, exactly, or else is read as an int. A flags type's
 * text is parts between commas, each a member's name in any case and with
 * its spaces kept, or'd together; a part that names none is left out, and
 * an empty part ends the text. False only for an enum whose members the
 * original fills while it runs, for a text that names none of those listed
 * and is not a whole number: what it means is not known here. */
bool nmf_original_read_members(const char *text, nmf_guid_t type, bool flags,
                               nmf_original_member_fn member, void *user, int32_t *out);

/* The original's types whose values are several binary32 numbers, and how
 * it reads them (CK2.dll's string functions):
 *
 *   Vector "x,y,z", Vector 2D "x,y", Quaternion "x,y,z,w" (w is 1 when the
 *   text leaves it out), Rectangle "(left,top),(right,bottom)", Box
 *   "(min),(max)" kept as max then min, Matrix "[..][..][..][..]" by rows,
 *   Color "r,g,b,a" in whole steps of 1/255, Euler Angles "t:d,t:d,t:d" as
 *   an angle each.
 *
 * The number of them a value of `type` is; zero for another type. */
size_t nmf_original_components(nmf_guid_t type);
/* A value of such a type from the original's text, in the order it is kept.
 * The original reads as sscanf does, so a text that stops early leaves the
 * rest as they start; false for a Matrix that does not give all sixteen,
 * since the original leaves those unset. */
bool nmf_original_read_components(nmf_guid_t type, const char *text, float *out);

/* Whether the original keeps a value of a type as numbers a default's text
 * gives: a bool, an int, an enum or flags, a float, a time, an angle, a
 * percentage, or a type of several floats. */
bool nmf_original_numbers(nmf_guid_t type, uint32_t flags);
/* The bytes the original gives a new value of such a type from its text of
 * the default, written to `out`, which has the type's size; false, with the
 * reason, when it reads no value from the text or the size is not the one
 * the numbers take. An empty text gives zeros. */
bool nmf_original_default_numbers(const nmf_catalog_t *c, nmf_guid_t type, const nmf_type_info_t *t,
                                  const char *text, uint8_t *out, const char **why);

#endif
