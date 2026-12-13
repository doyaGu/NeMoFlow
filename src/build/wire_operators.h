#ifndef NMF_BUILD_WIRE_OPERATORS_H
#define NMF_BUILD_WIRE_OPERATORS_H

#include "../behavior/model.h"

#define NMF_WIRE_LITERAL_NAME "$wire.literal"
#define NMF_WIRE_CHOICES ((nmf_guid_t){0x6fed1c04, 0x00000001})
#define NMF_WIRE_SELECT ((nmf_guid_t){0x6fed1c04, 0x00000002})

typedef struct nmf_wire_operator {
    const char *symbol;
    nmf_guid_t guid;
    bool unary;
} nmf_wire_operator_t;

/* Exact operation GUIDs used by the scalar wire lowerer. Always check the
 * function's full signature in addition to matching this table. The Boolean
 * And/Or parameter operations pull their first pin before deciding whether
 * to pull their second. This contract applies to lazy ParameterOperations. */
static const nmf_wire_operator_t nmf_wire_operators[] = {
    [NMF_OP_NOT]    = {"!",  {0x0e5c02e8, 0x3aad7bb8}, true},
    [NMF_OP_EQ]     = {"==", {0x6c62476b, 0x7a922973}, false},
    [NMF_OP_NE]     = {"!=", {0xcf50abbb, 0x0b50a0c8}, false},
    [NMF_OP_LT]     = {"<",  {0x74a36ef4, 0x61262b24}, false},
    [NMF_OP_LE]     = {"<=", {0x287f6201, 0x7fc624ca}, false},
    [NMF_OP_GT]     = {">",  {0x05b92e50, 0x5fc91d82}, false},
    [NMF_OP_GE]     = {">=", {0x16581103, 0x0a1977bb}, false},
    [NMF_OP_AND]    = {"&&", {0x4a450980, 0x6b230426}, false},
    [NMF_OP_OR]     = {"||", {0x26d81cc1, 0x340273b0}, false},
    [NMF_OP_ADD]    = {"+",  {0x33cc6b49, 0x3589282b}, false},
    [NMF_OP_SUB]    = {"-",  {0x67641171, 0x6499077a}, false},
    [NMF_OP_MUL]    = {"*",  {0x38996b85, 0x334e35c2}, false},
    [NMF_OP_DIV]    = {"/",  {0x748c3502, 0x0fea0cf1}, false},
    [NMF_OP_NEGATE] = {"-",  {0x599c2cb6, 0x3e7d4de8}, true},
    [NMF_OP_MOD]    = {"%",  {0, 0}, false}, /* Lowered through the truncating quotient. */
};

#endif
