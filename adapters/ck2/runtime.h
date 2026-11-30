#ifndef NMF_CK2_RUNTIME_H
#define NMF_CK2_RUNTIME_H

#include <nmf/runtime.h>

#include <cstdint>
#include <memory>

class CKContext;
struct nmf_ck2_runtime_state;

/* RAII registration of compiled nmf::runtime blocks as native CK2
 * CKObjectDeclaration / CKBehaviorPrototype (USEFUNCTION) building blocks.
 *
 * The registered nmf_runtime_library_t / nmf_runtime_block_t objects must
 * outlive this runtime (or until unregister_all() is called). Destruction
 * detaches and removes every prototype declaration via
 * CKRemovePrototypeDeclaration() and frees all per-instance state. */
class nmf_ck2_runtime_t {
public:
    using wall_clock_fn = bool (*)(void *user, uint64_t *out_ns);

    nmf_ck2_runtime_t();
    ~nmf_ck2_runtime_t();

    nmf_ck2_runtime_t(const nmf_ck2_runtime_t &) = delete;
    nmf_ck2_runtime_t &operator=(const nmf_ck2_runtime_t &) = delete;
    nmf_ck2_runtime_t(nmf_ck2_runtime_t &&) noexcept;
    nmf_ck2_runtime_t &operator=(nmf_ck2_runtime_t &&) noexcept;

    /* Register one compiled block or an entire compiled runtime library on CK2
     * using `context` to resolve parameter types, classes and message names. */
    nmf_status_t register_block(CKContext &context, const nmf_runtime_block_t *block,
                                nmf_diagnostic_t *diagnostic = nullptr);
    nmf_status_t register_library(CKContext &context, const nmf_runtime_library_t *library,
                                  nmf_diagnostic_t *diagnostic = nullptr);

    /* Remove all prototypes registered through this runtime and release all
     * per-instance state. Idempotent. */
    void unregister_all();

    /* Optional monotonic wall-clock override (defaults to std::chrono::steady_clock). */
    void set_wall_clock(wall_clock_fn fn, void *user);

    /* Inspect the live nmf_runtime_instance_t for CKBehavior `behavior_id` in
     * `context`, or nullptr if not yet executed or already deleted. */
    const nmf_runtime_instance_t *find_instance(CKContext &context, uint32_t behavior_id) const;

private:
    std::unique_ptr<nmf_ck2_runtime_state> state_;
};

#endif
