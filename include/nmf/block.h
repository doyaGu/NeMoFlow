#ifndef NMF_BLOCK_H
#define NMF_BLOCK_H

#include "behavior.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The building blocks a program declares: an `extern block`, which a host
 * implements, and a `block`, which NeMoFlow implements. Each is described
 * the way a host's catalog describes a prototype (nmf/host.h): its identity,
 * the behavior flags its declaration determines and its slots. A program can
 * therefore stand in for a catalog (nmf_program_catalog_create in
 * nmf/build.h). */
typedef struct nmf_block nmf_block_t;

/* The program's blocks: the entry's in source order, then those of the files
 * it imports, each file in the order its first import was read. NULL past
 * the last. */
size_t nmf_program_block_count(const nmf_program_t *program);
const nmf_block_t *nmf_program_block(const nmf_program_t *program, size_t index);

/* What a block declares, each kind a list in declaration order. */
typedef enum nmf_lane {
    NMF_LANE_IN,     /* input pulses: `in` */
    NMF_LANE_OUT,    /* output pulses: `out` */
    NMF_LANE_PIN,    /* input parameters: `pin` */
    NMF_LANE_POUT,   /* output parameters: `pout` */
    NMF_LANE_LOCAL,  /* `local` and `setting`, as one list */
    NMF_LANE_TARGET, /* `target`: none or one */
    NMF_LANES
} nmf_lane_t;

typedef struct nmf_block_info {
    const char *name;
    const char *path; /* The source that declares it, by its canonical path. */
    nmf_guid_t guid;
    uint32_t version;
    /* The behavior flags of the Virtools SDK that the declaration determines:
     * those its attributes write, the target's, and for a definition those
     * its body implies. */
    uint32_t flags;
    /* The class its owner has to be of, named as the parameter type that
     * refers to objects of that class: the target's type when it has one.
     * NULL for behavioral objects, the default. */
    const char *compatible_class;
    bool external; /* An extern block: the host implements it. */
    size_t slots[NMF_LANES];
} nmf_block_info_t;

typedef struct nmf_block_slot {
    const char *name;
    const char *type; /* As written; NULL for a pulse. */
    /* The default as a NeMoFlow literal ("10", "false", "message(\"Hit\")");
     * NULL for none. */
    const char *value;
    bool setting; /* NMF_LANE_LOCAL: a setting rather than a local. */
} nmf_block_slot_t;

void nmf_block_describe(const nmf_block_t *block, nmf_block_info_t *out);
/* False past the last slot of that kind. */
bool nmf_block_slot(const nmf_block_t *block, nmf_lane_t lane, size_t index,
                    nmf_block_slot_t *out);

#ifdef __cplusplus
}
#endif
#endif
