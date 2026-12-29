#ifndef NMF_UNIT_LINK_H
#define NMF_UNIT_LINK_H
#include "frontend.h"
#include "nmf/unit.h"

/* The input is a private load. Linking may resolve syntax in place. */
nmf_status_t nmf_link_modules(nmf_sources_t *, nmf_arena_t *, nmf_instance_view_t **,
                              nmf_diagnostic_t *);
const nmf_sources_t *nmf_plan_sources(const nmf_unit_plan_t *);
#endif
