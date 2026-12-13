#ifndef NMF_BUILD_LAYOUT_H
#define NMF_BUILD_LAYOUT_H

#include "structure.h"
#include "../regions/layout.h"

/* Where the editor shows the roles of a structure. */

/* Defaults for the visible behavior roles in each graph, indexed by role. */
nmf_status_t nmf_layout_positions(const nmf_structure_t *, nmf_layout_position_t *);
/* Retain saved positions and place newly visible roles in unoccupied rows.
 * NMF_INVALID_ARGUMENT when a role's saved position belongs to another
 * graph. */
nmf_status_t nmf_layout_remember_positions(nmf_structure_t *);
nmf_layout_position_t nmf_layout_region_position(const nmf_structure_t *, size_t);

#endif
