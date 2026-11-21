#ifndef NMF_BUILD_SDK_H
#define NMF_BUILD_SDK_H

#include "nmf/host.h"

/* What NeMoFlow knows of the Virtools SDK by number: the identifiers and
 * flags it reads from a catalog or writes into a graph. They are the SDK's
 * own values, the same for every host. Classes are in the host interface. */

static inline bool nmf_guid_equal(nmf_guid_t a, nmf_guid_t b)
{
    return a.d1 == b.d1 && a.d2 == b.d2;
}

/* Behavior flags (CK_BEHAVIOR_FLAGS). */
enum {
    NMF_BEHAVIOR_VARIABLE_INPUTS = 0x00000080,
    NMF_BEHAVIOR_VARIABLE_OUTPUTS = 0x00000100,
    NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS = 0x00000200,
    NMF_BEHAVIOR_MESSAGE_RECEIVER = 0x00020000,
    NMF_BEHAVIOR_TARGETABLE = 0x00040000,
    NMF_BEHAVIOR_CREATES_OUTPUTS = 0x02000000,
    NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS = 0x04000000,
    NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS = 0x08000000
};

/* Parameter types. The first four are the ones the language has words for. */
#define NMF_GUID_INT ((nmf_guid_t){0x5a5716fd, 0x44e276d7})
#define NMF_GUID_BOOL ((nmf_guid_t){0x1ad52a8e, 0x5e741920})
#define NMF_GUID_FLOAT ((nmf_guid_t){0x47884c3f, 0x432c2c20})
#define NMF_GUID_STRING ((nmf_guid_t){0x6bd010e2, 0x115617ea})
#define NMF_GUID_TIME ((nmf_guid_t){0x54b4422b, 0x730f0f4f})
#define NMF_GUID_ANGLE ((nmf_guid_t){0x11262cf5, 0x30b0233a})
#define NMF_GUID_PERCENTAGE ((nmf_guid_t){0xf3c84b4e, 0x0ffacc34})
#define NMF_GUID_MESSAGE ((nmf_guid_t){0x03881e12, 0x5ba34e2b})
#define NMF_GUID_ATTRIBUTE ((nmf_guid_t){0x3ea34ee9, 0x09fa5366})
#define NMF_GUID_WAVE_SOUND ((nmf_guid_t){0x4bf74e5e, 0x45f409ef})
#define NMF_GUID_BINARY_OPERATOR ((nmf_guid_t){0x2ce46c85, 0x4b791332})
#define NMF_GUID_COMPARISON_OPERATOR ((nmf_guid_t){0x79b90856, 0x75d070ff})

/* Managers whose tables a parameter value can name an entry of. */
#define NMF_GUID_MESSAGE_MANAGER ((nmf_guid_t){0x466a0fac, 0x00000000})
#define NMF_GUID_ATTRIBUTE_MANAGER ((nmf_guid_t){0x3d242466, 0x00000000})

/* Prototypes of the building blocks library that graphs are made of. */
#define NMF_BLOCK_NOP ((nmf_guid_t){0x302561c4, 0x0d282980})
#define NMF_BLOCK_IDENTITY ((nmf_guid_t){0x15151652, 0xaeefffd5})
#define NMF_BLOCK_BINARY_SWITCH ((nmf_guid_t){0xeb506901, 0x984afccc})
#define NMF_BLOCK_SWITCH_ON_PARAMETER ((nmf_guid_t){0x4c42aace, 0x1da45635})
#define NMF_BLOCK_KEEP_ACTIVE ((nmf_guid_t){0x7160133a, 0x1f2532fe})
#define NMF_BLOCK_WAIT_MESSAGE ((nmf_guid_t){0x4587ffee, 0x4587ffdd})
#define NMF_BLOCK_GET_SOUND_SPECTRUM ((nmf_guid_t){0x47082a75, 0x112b7c1b})
#define NMF_BLOCK_COUNTER ((nmf_guid_t){0x998f000f, 0xf000f899})
#define NMF_BLOCK_MINI_CALCULATOR ((nmf_guid_t){0x55bc3115, 0x1dfe1e40})
#define NMF_BLOCK_TEST ((nmf_guid_t){0x17d66d26, 0x726b7dec})
#define NMF_BLOCK_GET_DELTA_TIME ((nmf_guid_t){0x47dc3232, 0x64bf203a})
enum { NMF_BLOCK_NOP_VERSION = 65536 };

#endif
