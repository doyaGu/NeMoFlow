/* Exact int32 operations and their control-flow guards. The operands are
 * snapshots or literals. Lazy arithmetic is reachable only from a consumer
 * dominated by the tests that make it safe to pull. */
#include "graph.h"
#include "../model/parameter_types.h"

static nmf_pin_t scalar_operation(nmf_graph_t *g, nmf_guid_t input, nmf_compute_t compute, nmf_pin_t a,
                                    nmf_pin_t b, nmf_guid_t result)
{
    static const struct {
        const char *name;
        nmf_guid_t guid;
    } ops[] = {
        [NMF_COMPUTE_ADD] = {"Addition", {0x33cc6b49, 0x3589282b}},
        [NMF_COMPUTE_SUB] = {"Subtraction", {0x67641171, 0x6499077a}},
        [NMF_COMPUTE_MUL] = {"Multiplication", {0x38996b85, 0x334e35c2}},
        [NMF_COMPUTE_DIV] = {"Division", {0x748c3502, 0x0fea0cf1}},
        [NMF_COMPUTE_NEGATE] = {"Opposite", {0x599c2cb6, 0x3e7d4de8}},
        [NMF_COMPUTE_EQ] = {"Equal", {0x6c62476b, 0x7a922973}},
        [NMF_COMPUTE_NE] = {"Not Equal", {0xcf50abbb, 0x0b50a0c8}},
        [NMF_COMPUTE_LT] = {"Inferior", {0x74a36ef4, 0x61262b24}},
        [NMF_COMPUTE_LE] = {"Inferior or Equal", {0x287f6201, 0x7fc624ca}},
        [NMF_COMPUTE_GT] = {"Superior", {0x05b92e50, 0x5fc91d82}},
        [NMF_COMPUTE_GE] = {"Superior or Equal", {0x16581103, 0x0a1977bb}},
    };
    nmf_operation_function_t types = {.input1 = input,
                                      .input2 = b.name ? input : NMF_GUID_NONE,
                                      .result = result};
    return nmf_graph_operation(g, ops[compute].name, ops[compute].guid, types, a, b);
}

nmf_pin_t nmf_native_compare(nmf_graph_t *g, nmf_type_t type, nmf_compute_t compute, nmf_pin_t a, nmf_pin_t b)
{
    return scalar_operation(g, type == NMF_TYPE_OBJECT ? NMF_GUID_BASIC_OBJECT : NMF_GUID_INT,
                            compute, a, b, NMF_GUID_BOOL);
}

static nmf_pin_t math(nmf_graph_t *g, nmf_compute_t compute, nmf_pin_t a, nmf_pin_t b)
{
    return scalar_operation(g, NMF_GUID_INT, compute, a, b, NMF_GUID_INT);
}

static nmf_pin_t constant(nmf_graph_t *g, int32_t value)
{
    return nmf_named(nmf_graph_literal(g, NMF_TYPE_INT, value));
}

static nmf_pin_t test(nmf_graph_t *g, nmf_compute_t compute, nmf_pin_t a, nmf_pin_t b,
                       nmf_pin_t yes, nmf_pin_t no)
{
    nmf_pin_t value = nmf_native_compare(g, NMF_TYPE_INT, compute, a, b);
    return nmf_block_branch_pin(g, nmf_graph_name(g, "int_guard", 0), value, yes, no, false);
}

/* On each side of zero only one bound can be violated. Compute its
 * threshold on that side, where even the threshold itself fits in int32. */
static nmf_pin_t sum_guard(nmf_graph_t *g, nmf_compute_t op, nmf_pin_t a, nmf_pin_t b,
                            nmf_pin_t ok, nmf_pin_t fail)
{
    bool add = op == NMF_COMPUTE_ADD;
    nmf_compute_t threshold = add ? NMF_COMPUTE_SUB : NMF_COMPUTE_ADD;
    nmf_pin_t hi = constant(g, INT32_MAX), lo = constant(g, INT32_MIN), zero = constant(g, 0);
    nmf_pin_t positive = math(g, threshold, add ? hi : lo, b);
    nmf_pin_t negative = math(g, threshold, add ? lo : hi, b);
    positive = test(g, add ? NMF_COMPUTE_LE : NMF_COMPUTE_GE, a, positive, ok, fail);
    negative = test(g, add ? NMF_COMPUTE_GE : NMF_COMPUTE_LE, a, negative, ok, fail);
    return test(g, NMF_COMPUTE_GE, b, zero, positive, negative);
}

/* A nonzero factor of known sign bounds the other factor by a truncating
 * quotient. Every division of MIN has a positive divisor; every division
 * with a negative divisor uses MAX. No guard itself can trap. */
static nmf_pin_t product_guard(nmf_graph_t *g, nmf_pin_t a, nmf_pin_t b, nmf_pin_t ok, nmf_pin_t fail)
{
    nmf_pin_t hi = constant(g, INT32_MAX), lo = constant(g, INT32_MIN), zero = constant(g, 0);
    nmf_pin_t hi_a = math(g, NMF_COMPUTE_DIV, hi, a);
    nmf_pin_t lo_a = math(g, NMF_COMPUTE_DIV, lo, a);
    nmf_pin_t pp = test(g, NMF_COMPUTE_LE, b, hi_a, ok, fail);
    nmf_pin_t pn = test(g, NMF_COMPUTE_GE, b, lo_a, ok, fail);
    nmf_pin_t positive = test(g, NMF_COMPUTE_GE, b, zero, pp, pn);

    nmf_pin_t lo_b = math(g, NMF_COMPUTE_DIV, lo, b);
    nmf_pin_t nn = test(g, NMF_COMPUTE_GE, b, hi_a, ok, fail);
    nmf_pin_t np = test(g, NMF_COMPUTE_GE, a, lo_b, ok, fail);
    nmf_pin_t negative = test(g, NMF_COMPUTE_GT, b, zero, np, nn);
    nmf_pin_t nonpositive = test(g, NMF_COMPUTE_EQ, a, zero, ok, negative);
    return test(g, NMF_COMPUTE_GT, a, zero, positive, nonpositive);
}

static nmf_pin_t quotient_guard(nmf_graph_t *g, nmf_pin_t a, nmf_pin_t b,
                                 nmf_pin_t ok, nmf_pin_t fail)
{
    nmf_pin_t lo = constant(g, INT32_MIN), minus_one = constant(g, -1), zero = constant(g, 0);
    nmf_pin_t check_min = test(g, NMF_COMPUTE_EQ, a, lo, fail, ok);
    nmf_pin_t nonzero = test(g, NMF_COMPUTE_EQ, b, minus_one, check_min, ok);
    return test(g, NMF_COMPUTE_EQ, b, zero, fail, nonzero);
}

nmf_pin_t nmf_native_int_math(nmf_graph_t *g, nmf_compute_t op, nmf_pin_t a, nmf_pin_t b,
                              nmf_pin_t dst, nmf_pin_t next, nmf_pin_t fail)
{
    nmf_pin_t value;
    if (op == NMF_COMPUTE_MOD) {
        /* CK Modulo has a different sign rule. Once the quotient fits, q*b
         * lies between 0 and a, and a - q*b is itself representable. */
        nmf_pin_t q = math(g, NMF_COMPUTE_DIV, a, b);
        nmf_pin_t product = math(g, NMF_COMPUTE_MUL, q, b);
        value = math(g, NMF_COMPUTE_SUB, a, product);
    } else {
        value = math(g, op, a, b);
    }
    nmf_pin_t publish = nmf_block_copy(g, NMF_TYPE_INT, value, dst, "int_value", 0, next, false);
    switch (op) {
    case NMF_COMPUTE_NEGATE:
        return test(g, NMF_COMPUTE_EQ, a, constant(g, INT32_MIN), fail, publish);
    case NMF_COMPUTE_ADD:
    case NMF_COMPUTE_SUB:
        return sum_guard(g, op, a, b, publish, fail);
    case NMF_COMPUTE_MUL:
        return product_guard(g, a, b, publish, fail);
    default: /* division and remainder */
        return quotient_guard(g, a, b, publish, fail);
    }
}
