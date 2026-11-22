#ifndef NMF_BUILD_SDK_H
#define NMF_BUILD_SDK_H

#include "nmf/host.h"
#include "../model/behavior_flags.h"
#include "../model/common.h"
#include "../model/parameter_types.h"

/* What NeMoFlow knows of the Virtools SDK by number: the identifiers and
 * flags it reads from a catalog or writes into a graph. They are the SDK's
 * own values, the same for every host. Classes are in the host interface,
 * behavior flags and parameter types in the model. */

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
