#ifndef NMF_CORPUS_PLUGINS_H
#define NMF_CORPUS_PLUGINS_H

#include "object/nmo_context.h"
#include "nmo_engine.h"

typedef struct corpus_samples {
    int32_t values[5];
    unsigned calls;
    bool failed;
} corpus_samples_t;

nmo_context_t *corpus_plugin_host(const char *data);
bool corpus_bind_samples(nmo_engine_t *engine, corpus_samples_t *samples);

#endif
