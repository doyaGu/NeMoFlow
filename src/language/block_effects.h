#ifndef NMF_LANGUAGE_BLOCK_EFFECTS_H
#define NMF_LANGUAGE_BLOCK_EFFECTS_H

#include "../model/common.h"
#include "ast.h"

/* Host side-effect contracts of native building blocks (`extern block`).
 * A block with `host_effects: []` has only per-instance private state and
 * its declared parameter/pulse slots. Leaving `host_effects` out means the
 * host implementation is unclassified (`NMF_DOMAIN_UNKNOWN`). */

typedef enum nmf_effect_domain {
    NMF_DOMAIN_UNKNOWN = 0,
    NMF_DOMAIN_RANDOM,
    NMF_DOMAIN_MESSAGE,
    NMF_DOMAIN_TRANSFORM,
    NMF_DOMAIN_VISIBILITY,
    NMF_DOMAIN_MATERIAL,
    NMF_DOMAIN_UI,
    NMF_DOMAIN_SCRIPT,
    NMF_DOMAIN_ARRAY,
    NMF_DOMAIN_GROUP,
    NMF_DOMAIN_AUDIO,
    NMF_DOMAIN_PHYSICS,
    NMF_DOMAIN_SCENE,
    NMF_DOMAIN_RENDER,
    NMF_DOMAIN_DATABASE,
    NMF_DOMAIN_CONSOLE,
    NMF_DOMAIN_INPUT,
    NMF_DOMAIN_COUNT
} nmf_effect_domain_t;

typedef enum nmf_effect_access {
    NMF_EFFECT_READ = 1,
    NMF_EFFECT_WRITE,
    NMF_EFFECT_STRUCTURE
} nmf_effect_access_t;

typedef struct nmf_host_effect {
    nmf_effect_domain_t domain;
    nmf_effect_access_t access;
    bool on_target;        /* Scoped to the block's `target` slot when fixed. */
    const char *pin;       /* Scoped to this `pin` slot when fixed; mutually exclusive with on_target. */
    const char *hierarchy; /* Bool `pin` that escalates object scope to the whole domain unless false. */
    bool hierarchy_false_default; /* True when an un-overridden hierarchy pin defaults to false. */
} nmf_host_effect_t;

typedef struct nmf_block_effect_spec {
    nmf_guid_t guid;
    uint32_t version;
    const char *name;
    nmf_host_effect_t effects[2];
    size_t effect_count;
    const char *cancel_input; /* Optional input pulse that stops sampling without side effects. */
} nmf_block_effect_spec_t;

/* Attribute spelling ("transform") and human diagnostic label ("entity transform"). */
const char *nmf_effect_domain_word(nmf_effect_domain_t);
const char *nmf_effect_domain_label(nmf_effect_domain_t);
bool nmf_effect_domain_parse(nmf_text_t, nmf_effect_domain_t *);

/* Attribute spelling ("read", "write", "structure") and unit-effects access tag. */
const char *nmf_effect_access_word(nmf_effect_access_t);
const char *nmf_effect_access_summary(nmf_effect_access_t);
bool nmf_effect_access_parse(nmf_text_t, nmf_effect_access_t *);

bool nmf_host_effect_equal(const nmf_host_effect_t *, const nmf_host_effect_t *);

/* Audited catalog lookup: exact `(guid, version)` when `check_version` is true,
 * by `guid` when nonzero and `!check_version`, or by unique host display name
 * only when `guid` is zero (catalog-free fallback). */
const nmf_block_effect_spec_t *nmf_block_effect_find(nmf_guid_t guid, uint32_t version,
                                                     bool check_version, nmf_text_t fallback_name);

#endif
