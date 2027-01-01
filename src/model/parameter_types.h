#ifndef NMF_MODEL_PARAMETER_TYPES_H
#define NMF_MODEL_PARAMETER_TYPES_H

#include "common.h"

enum { NMF_PLAIN_VALUE_LIMIT = 4096 };

/* Parameter types of the Virtools SDK by guid, and the managers that save
 * values of some of them: the SDK's own values, the same for every host. */

/* Parameter types. The first five are the ones the language has words for,
 * with NMF_GUID_VECTOR. */
#define NMF_GUID_INT NMF_GUID_C(0x5a5716fd, 0x44e276d7)
#define NMF_GUID_BASIC_OBJECT NMF_GUID_C(0x30ec20ab, 0x6df6517d)
#define NMF_GUID_BOOL NMF_GUID_C(0x1ad52a8e, 0x5e741920)
#define NMF_GUID_FLOAT NMF_GUID_C(0x47884c3f, 0x432c2c20)
#define NMF_GUID_STRING NMF_GUID_C(0x6bd010e2, 0x115617ea)
#define NMF_GUID_TIME NMF_GUID_C(0x54b4422b, 0x730f0f4f)
#define NMF_GUID_VECTOR NMF_GUID_C(0x48824eae, 0x2fe47960)
#define NMF_GUID_ANGLE NMF_GUID_C(0x11262cf5, 0x30b0233a)
/* Values of several binary32 numbers (nmf_original_components). */
#define NMF_GUID_EULER_ANGLES NMF_GUID_C(0x13b01b3c, 0x1942583e)
#define NMF_GUID_QUATERNION NMF_GUID_C(0x06c439ee, 0x45b50fc2)
#define NMF_GUID_RECTANGLE NMF_GUID_C(0x7ab20d20, 0x693044a9)
#define NMF_GUID_VECTOR_2D NMF_GUID_C(0x4efcb34a, 0x6079e42f)
#define NMF_GUID_MATRIX NMF_GUID_C(0x643f046e, 0x65211b71)
#define NMF_GUID_COLOR NMF_GUID_C(0x57d42fee, 0x7cbb3b91)
#define NMF_GUID_BOX NMF_GUID_C(0x668649c8, 0x283e2ee1)
/* A type whose text names something by what the system calls it. */
#define NMF_GUID_KEYBOARD_KEY NMF_GUID_C(0xfa6e1bdd, 0x62d2abd7)
/* A type whose text the original does not read. */
#define NMF_GUID_POINTER NMF_GUID_C(0x50766059, 0x159d4bde)
/* Enums whose members the original fills while it runs. */
#define NMF_GUID_REGISTERED_CLASS NMF_GUID_C(0x19644e43, 0x4d6f6123)
#define NMF_GUID_FONT_NAME NMF_GUID_C(0x7167091a, 0x7f482632)
/* A type whose values are parameter types (nmf_original_names_types). */
#define NMF_GUID_REGISTERED_PARAMETER NMF_GUID_C(0x34517df5, 0x045e4965)
#define NMF_GUID_COLLECTION NMF_GUID_C(0x71df7142, 0xc437133a)
#define NMF_GUID_2D_CURVE NMF_GUID_C(0x20ad345d, 0x1afb25b1)
/* The type the first registered parameter type is: what a value of
 * Registered Parameter starts as (index 0). */
#define NMF_GUID_NONE NMF_GUID_C(0x1cb10760, 0x419f50c5)
#define NMF_GUID_PERCENTAGE NMF_GUID_C(0xf3c84b4e, 0x0ffacc34)
#define NMF_GUID_MESSAGE NMF_GUID_C(0x03881e12, 0x5ba34e2b)
#define NMF_GUID_ATTRIBUTE NMF_GUID_C(0x3ea34ee9, 0x09fa5366)
#define NMF_GUID_WAVE_SOUND NMF_GUID_C(0x4bf74e5e, 0x45f409ef)
#define NMF_GUID_BINARY_OPERATOR NMF_GUID_C(0x2ce46c85, 0x4b791332)
#define NMF_GUID_COMPARISON_OPERATOR NMF_GUID_C(0x79b90856, 0x75d070ff)

/* The language's words for parameter types: the names the standard
 * declaration gives the types of these guids, and only them. */
typedef struct nmf_word {
    const char *word;
    nmf_guid_t guid;
} nmf_word_t;
enum { NMF_WORD_COUNT = 6 };
extern const nmf_word_t nmf_words[NMF_WORD_COUNT];
/* The word of a guid, or of a name; NULL for none. */
const nmf_word_t *nmf_word_of_guid(nmf_guid_t);
const nmf_word_t *nmf_word_of_name(const char *);

/* Managers whose tables a parameter value can name an entry of. */
#define NMF_GUID_MESSAGE_MANAGER NMF_GUID_C(0x466a0fac, 0x00000000)
#define NMF_GUID_ATTRIBUTE_MANAGER NMF_GUID_C(0x3d242466, 0x00000000)

#endif
