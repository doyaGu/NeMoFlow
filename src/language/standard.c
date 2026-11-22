/* The standard declaration (§3.10.13): the original's parameter types the
 * language has words for. It is the outermost scope of every source, and a
 * declaration cannot hide its names. The language gives these types their
 * meaning by guid (model/parameter_types.h). */
#include "frontend.h"

#include <string.h>

static const char standard[] =
    "@[guid: guid\"5A5716FD-44E276D7\", size: 4] extern type int;\n"
    "@[guid: guid\"1AD52A8E-5E741920\", size: 4, derives: \"int\"] extern type bool;\n"
    "@[guid: guid\"47884C3F-432C2C20\", size: 4] extern type float;\n"
    "@[guid: guid\"6BD010E2-115617EA\", size: 64, variable_size: true,\n"
    "  no_endian_conversion: true] extern type str;\n"
    "@[guid: guid\"54B4422B-730F0F4F\", size: 4, derives: \"float\"] extern type time;\n"
    "@[guid: guid\"48824EAE-2FE47960\", size: 12] extern type vec3;\n";

nmf_status_t nmf_sources_standard(nmf_sources_t *sources, nmf_diagnostic_t *report)
{
    nmf_source_unit_t *unit = &sources->units[NMF_SOURCE_STANDARD];
    if (unit->tree)
        return NMF_OK;
    return nmf_ast_parse(standard, sizeof(standard) - 1, &unit->tree, report);
}
