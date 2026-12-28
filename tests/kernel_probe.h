#ifndef NMF_TEST_KERNEL_PROBE_H
#define NMF_TEST_KERNEL_PROBE_H

#include "nmf/libnmo_engine.h"

void nmf_kernel_events(bool engine, const nmf_effect_t *, size_t);
bool nmf_kernel_probe(nmo_context_t *, const char *scratch, const char *stem, const nmf_runtime_library_t *);

#endif
