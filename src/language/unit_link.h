#ifndef NMF_UNIT_LINK_H
#define NMF_UNIT_LINK_H
#include "frontend.h"
#include "nmf/unit.h"

typedef struct nmf_effects {
    nmf_unit_effect_t *data;
    size_t count, capacity;
} nmf_effects_t;

/* The input is a private load. Linking may resolve syntax in place. */
nmf_status_t nmf_link_modules(nmf_sources_t *, nmf_arena_t *, nmf_instance_view_t **, nmf_effects_t *,
                              nmf_diagnostic_t *);
nmf_status_t nmf_link_edit(nmf_sources_t *, nmf_diagnostic_t *);
bool nmf_plan_input(const nmf_unit_plan_t *, const char *);
const nmf_libraries_t *nmf_plan_libraries(const nmf_unit_plan_t *);
const nmf_sources_t *nmf_plan_sources(const nmf_unit_plan_t *);
#endif
