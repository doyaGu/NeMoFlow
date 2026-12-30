#ifndef NMF_HOST_MODULES_H
#define NMF_HOST_MODULES_H

#include <string.h>

/* Explicitly imported intrinsic modules have no source-file provider.
 * Version the interface bytes independently of generated BB libraries. */
static inline const char *nmf_host_module(const char *id)
{
    if (!strcmp(id, "Rows"))
        return "// Rows v1: count appendFlag drop removeEqual removeBelow removeAbove removeUnequal textAt\n";
    if (!strcmp(id, "Video"))
        return "// Video v1: listDrivers listModes\n";
    if (!strcmp(id, "Float32"))
        return "// Float32 v1: fromInt divide\n";
    if (!strcmp(id, "Log"))
        return "// Log v1: error\n";
    if (!strcmp(id, "Text"))
        return "// Text v1: draw\n";
    if (!strcmp(id, "Input"))
        return "// Input v1: isHeld\n";
    return NULL;
}

#endif
