#ifndef NMF_MODEL_PARAMETER_TYPES_H
#define NMF_MODEL_PARAMETER_TYPES_H

#include "common.h"

/* Parameter types of the Virtools SDK by guid, and the managers that save
 * values of some of them: the SDK's own values, the same for every host. */

/* Parameter types. The first five are the ones the language has words for,
 * with NMF_GUID_VECTOR. */
#define NMF_GUID_INT ((nmf_guid_t){0x5a5716fd, 0x44e276d7})
#define NMF_GUID_BOOL ((nmf_guid_t){0x1ad52a8e, 0x5e741920})
#define NMF_GUID_FLOAT ((nmf_guid_t){0x47884c3f, 0x432c2c20})
#define NMF_GUID_STRING ((nmf_guid_t){0x6bd010e2, 0x115617ea})
#define NMF_GUID_TIME ((nmf_guid_t){0x54b4422b, 0x730f0f4f})
#define NMF_GUID_VECTOR ((nmf_guid_t){0x48824eae, 0x2fe47960})
#define NMF_GUID_ANGLE ((nmf_guid_t){0x11262cf5, 0x30b0233a})
#define NMF_GUID_PERCENTAGE ((nmf_guid_t){0xf3c84b4e, 0x0ffacc34})
#define NMF_GUID_MESSAGE ((nmf_guid_t){0x03881e12, 0x5ba34e2b})
#define NMF_GUID_ATTRIBUTE ((nmf_guid_t){0x3ea34ee9, 0x09fa5366})
#define NMF_GUID_WAVE_SOUND ((nmf_guid_t){0x4bf74e5e, 0x45f409ef})
#define NMF_GUID_BINARY_OPERATOR ((nmf_guid_t){0x2ce46c85, 0x4b791332})
#define NMF_GUID_COMPARISON_OPERATOR ((nmf_guid_t){0x79b90856, 0x75d070ff})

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
#define NMF_GUID_MESSAGE_MANAGER ((nmf_guid_t){0x466a0fac, 0x00000000})
#define NMF_GUID_ATTRIBUTE_MANAGER ((nmf_guid_t){0x3d242466, 0x00000000})

#endif
