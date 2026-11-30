#ifndef NMF_CK2_HOST_H
#define NMF_CK2_HOST_H

#include "catalog.h"
#include <nmf/host.h>

#include <cstddef>
#include <memory>

class CKContext;
struct nmf_ck2_builder_state;

/* Live objects in `context`, addressed by their CK_ID. The context must
 * outlive use of the returned table. */
nmf_objects_t nmf_ck2_objects(CKContext &context);

/* A build transaction on a CKContext. Records every created CKObject and every
 * mutation made to pre-existing links, parameter connections and graph metadata
 * so that rollback() — or destruction without commit() — restores the context
 * to its prior state. Message type registrations in CKMessageManager are
 * append-only in CK2 and remain registered after rollback. */
class nmf_ck2_builder_t {
public:
    explicit nmf_ck2_builder_t(CKContext &context);
    ~nmf_ck2_builder_t();

    nmf_ck2_builder_t(const nmf_ck2_builder_t &) = delete;
    nmf_ck2_builder_t &operator=(const nmf_ck2_builder_t &) = delete;
    nmf_ck2_builder_t(nmf_ck2_builder_t &&) noexcept;
    nmf_ck2_builder_t &operator=(nmf_ck2_builder_t &&) noexcept;

    nmf_catalog_t catalog() const;
    /* Excludes uncommitted objects created through this builder. */
    nmf_objects_t objects() const;
    nmf_builder_t builder();

    size_t created_count() const;

    /* Finalizes deferred unlinks and releases rollback ownership. */
    void commit();

    /* Restores pre-existing mutations and destroys every object created
     * through this builder. Idempotent; no-op after commit(). */
    void rollback();

private:
    std::unique_ptr<nmf_ck2_builder_state> state_;
};

#endif
