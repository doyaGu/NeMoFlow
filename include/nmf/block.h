#ifndef NMF_BLOCK_H
#define NMF_BLOCK_H

#include "behavior.h"
#include "host.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The blocks a program declares: an `extern block`, which a host implements,
 * and a `block`, which NeMoFlow implements, with or without an identity and
 * compile-time parameters, at a file's top level or in place. Each is
 * described the way a host's catalog describes a prototype (nmf/host.h): its
 * identity, the behavior flags its declaration determines and its slots in
 * the same kinds. A program can therefore stand in for a catalog of its
 * extern blocks (nmf_build_catalog_create in nmf/build.h). */
typedef struct nmf_block nmf_block_t;
/* The types a program declares with `extern type`: what the original's
 * parameter type of each guid is, described the way a host's catalog
 * describes a type (nmf/host.h). Where a declared type is used, the host's
 * type of its guid has to be the one declared. */
typedef struct nmf_extern_type nmf_extern_type_t;
/* The parameter operations a program declares with `extern operation`: the
 * functions the original registers for the operation of each guid, as a
 * host's catalog lists them (nmf/host.h). */
typedef struct nmf_extern_operation nmf_extern_operation_t;

/* The program's blocks, each declaration once however often it is expanded:
 * the entry's in source order, outer before inner, then those of the files
 * and libraries it imports, each in the order its first import was read.
 * NULL past the last. */
size_t nmf_program_block_count(const nmf_program_t *program);
const nmf_block_t *nmf_program_block(const nmf_program_t *program, size_t index);

typedef struct nmf_block_info {
    const char *name;
    const char *path; /* The source that declares it, by its canonical path. */
    nmf_guid_t guid;  /* Zero, with the version, for a block without identity. */
    uint32_t version;
    /* The behavior flags of the Virtools SDK that the declaration determines:
     * those its attributes write, the target's, and for a definition those
     * its body implies. */
    uint32_t flags;
    /* The class its owner has to be of, named as the parameter type that
     * refers to objects of that class: the target's type when it has one.
     * NULL for behavioral objects, the default. */
    const char *compatible_class;
    /* The target's name; NULL for a block without one. Its type, as written
     * and as declared, is the compatible class unless that is given by a
     * class's registered name (compatible_class_id). */
    const char *target;
    const char *target_type;
    const nmf_extern_type_t *target_declared;
    bool external; /* An extern block: the host implements it. */
    size_t slots[NMF_SLOT_KINDS];
    /* Where a block declared in place is, such as "Demo.inner"; NULL at a
     * file's top level. */
    const char *place;
    bool identity;     /* It has a guid and a version: it is a prototype. */
    size_t parameters; /* Compile-time parameters. */
    /* The declared type compatible_class names; NULL when it names the
     * host's. */
    const nmf_extern_type_t *compatible_declared;
    /* The host's name for an extern block when it is not `name` (the
     * attribute `name`, for prototypes of one name); NULL otherwise. */
    const char *host_name;
    /* When compatible_class is the name a class is registered under, which
     * no type refers to: the class; zero otherwise. */
    int compatible_class_id;
} nmf_block_info_t;

typedef struct nmf_block_slot {
    const char *name;
    const char *type; /* As written; NULL for a pulse. */
    /* The default as a NeMoFlow literal ("10", "false", "message(\"Hit\")");
     * for a block without identity, as it is written, before its parameters
     * are given. NULL for none. */
    const char *value;
    bool setting; /* NMF_SLOT_LOCAL: a setting rather than a local. */
    /* The declared type `type` names; NULL for a pulse, or when it names the
     * host's. */
    const nmf_extern_type_t *declared;
} nmf_block_slot_t;

void nmf_block_describe(const nmf_block_t *block, nmf_block_info_t *out);

/* The program's type declarations, ordered as its blocks are; NULL past
 * the last. */
size_t nmf_program_type_count(const nmf_program_t *program);
const nmf_extern_type_t *nmf_program_type(const nmf_program_t *program, size_t index);

typedef struct nmf_extern_type_info {
    const char *name;
    const char *path;  /* The source that declares it, by its canonical path. */
    const char *place; /* Where a type declared in place is; NULL at a file's top level. */
    nmf_guid_t guid;
    nmf_type_info_t type; /* What the host's type of `guid` has to be. */
    /* How many binary32 numbers a value is, written `Name(...)`; zero when
     * values are not written so. Not part of what the host is held to. */
    size_t components;
} nmf_extern_type_info_t;

void nmf_extern_type_describe(const nmf_extern_type_t *type, nmf_extern_type_info_t *out);
/* A member of an enum, flags or structure; false past the last. */
bool nmf_extern_type_member(const nmf_extern_type_t *type, size_t index, nmf_type_member_t *out);

/* The program's operation declarations, ordered as its types are; NULL past
 * the last. */
size_t nmf_program_operation_count(const nmf_program_t *program);
const nmf_extern_operation_t *nmf_program_operation(const nmf_program_t *program, size_t index);

typedef struct nmf_extern_operation_info {
    const char *name;
    const char *path;  /* The source that declares it, by its canonical path. */
    const char *place; /* Where one declared in place is; NULL at a file's top level. */
    nmf_guid_t guid;
    size_t functions;
} nmf_extern_operation_info_t;

void nmf_extern_operation_describe(const nmf_extern_operation_t *operation,
                                   nmf_extern_operation_info_t *out);
/* A function of the operation, in the order it is declared; false past the
 * last. */
bool nmf_extern_operation_function(const nmf_extern_operation_t *operation, size_t index,
                                   nmf_operation_function_t *out);
/* False past the last slot of that kind. */
bool nmf_block_slot(const nmf_block_t *block, nmf_slot_kind_t kind, size_t index,
                    nmf_block_slot_t *out);
/* A behavior's graph has an interface like a block's: its pulse ports and
 * the slots its handlers read, the input parameters, locals and settings of
 * type int, bool or time, with their defaults. False past the last slot of
 * that kind. */
bool nmf_behavior_slot(const nmf_behavior_t *behavior, nmf_slot_kind_t kind, size_t index,
                       nmf_block_slot_t *out);

#ifdef __cplusplus
}
#endif
#endif
