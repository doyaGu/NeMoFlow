#ifndef NMF_DOCUMENT_ROUTE_HOST_H
#define NMF_DOCUMENT_ROUTE_HOST_H

#include "nmo_engine.h"
#include "object/nmo_object_repository.h"

nmo_object_id_t route_item_table(nmo_engine_t *engine, nmo_object_id_t owner);
bool prepare_route_host(nmo_engine_t *engine, const nmo_object_repository_t *repo,
                        const char *profile, unsigned edge, int side);

#endif
