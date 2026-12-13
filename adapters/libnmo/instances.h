#ifndef NMF_INSTANCES_H
#define NMF_INSTANCES_H
#include "internal.h"
#include "nmf/behavior.h"

/* Library declarations used by a Level 0 export. Inline blocks and
 * operations reproduce their saved objects when built afresh. Native nodes
 * assert the prototype and interface of an existing object in the base.
 *
 * An inline instance of a block with identity (§3.10.14 B4) is a graph that
 * keeps its block's identity in a local (NMF_BLOCK_IDENTITY_LOCAL), written
 * as one node, `node name: Alias.Block;`, only if rebuilding from the
 * imported definition reproduces the document snapshot and its original
 * chunks at their file positions. Values alone do not imply `with`.
 * A parameter operation (§3.10.18)
 * is written `operation o_7: Alias.Op(Type, Type) -> Type;`, named by the
 * record its object's file id would have, with a connection for each input
 * that reads something, `link o_5 -> o_7.pin[0];`, and for each
 * parameter its output writes, `link o_7.pout[0] -> o_9;`. */

/* A library a source imports by name. */
typedef struct nmf_library_import {
    const char *name, *alias;
} nmf_library_import_t;

typedef struct nmf_block_instance {
    uint32_t graph;      /* Its graph's file id. */
    uint32_t *members;   /* The file ids of its objects, its graph's among them, ascending. */
    size_t member_count;
    char *name;          /* Its graph's name. */
    char *library, *alias, *block; /* Where its block is declared, and the block's name. */
} nmf_block_instance_t;

enum {
    NMF_NATIVE_PROJECT = 1 << 0,
    NMF_NATIVE_OP = 1 << 1,
    NMF_NATIVE_CELL = 1 << 2,
    NMF_NATIVE_OWNER_TARGET = 1 << 3,
    NMF_NATIVE_ACTIVATE_SCRIPT = 1 << 4,
    NMF_NATIVE_IDENTITY = 1 << 5,
    NMF_NATIVE_WAIT_MESSAGE = 1 << 6,
    NMF_NATIVE_TEST = 1 << 7,
    NMF_NATIVE_EXECUTE_SCRIPT = 1 << 8,
    NMF_NATIVE_ITERATOR = 1 << 9,
    NMF_NATIVE_SEQUENCER = 1 << 10,
    NMF_NATIVE_PARAMETER_SELECTOR = 1 << 11,
    NMF_NATIVE_TEXT_DISPLAY = 1 << 12,
    NMF_NATIVE_REMOVE_ROW_IF = 1 << 13,
    NMF_NATIVE_ROW_SEARCH = 1 << 14,
};

/* An anchored native node asserts a saved prototype and its interface. */
typedef struct nmf_native_node {
    uint32_t file_id;
    unsigned projection;
    const char *library, *alias, *block;
    nmf_guid_t operation; /* Nonzero for a specialized Op node. */
    nmf_operation_function_t signature;
    uint32_t operation_locals[2]; /* Saved integer slots holding the GUID halves. */
    nmf_guid_t cell_type; /* The saved Get Cell result or Set Cell value type. */
} nmf_native_node_t;

/* A type as a Level 0 export writes it: a word of the language, or the name
 * of a type an imported library declares, after its alias. */
typedef struct nmf_written_type {
    char *library, *qualifier; /* The import's name and alias; NULL for a word of the language. */
    char *name;
} nmf_written_type_t;

typedef struct nmf_operation_instance {
    /* The file ids of the operation and of its parameters, as the original
     * makes them: its first input, its second input and its output. */
    uint32_t members[4];
    char *library, *alias, *name; /* The import that declares it and its name there. */
    nmf_written_type_t types[3];  /* Its function's: the result's, then each input's. */
    size_t input_count;           /* The inputs the function takes. */
    uint32_t sources[2];          /* What each input reads, by file id; zero for nothing. */
    uint32_t *destinations;       /* What its output writes, by file id, in its order. */
    size_t destination_count;
} nmf_operation_instance_t;

typedef struct nmf_instances {
    const struct nmf_region_views *regions; /* Borrowed during managed assertion replay. */
    const nmf_libraries_t *libraries; /* Borrowed provider for replaying lifted assertions. */
    nmf_block_instance_t *blocks;
    size_t block_count;
    nmf_operation_instance_t *operations; /* In the order of their objects. */
    size_t operation_count;
    nmf_arena_t native_arena;
    nmf_native_node_t *native_nodes; /* Ascending by file ID. */
    size_t native_count;
    /* Every member of an operation by its file id, ascending: the
     * operation's index and which member it is. */
    struct nmf_operation_member {
        uint32_t file_id;
        uint32_t operation, member;
    } *members;
} nmf_instances_t;

/* What a source that imports these libraries, read through `libraries`,
 * writes as items in a workspace: the instances of the blocks they declare,
 * each graph below another whose identity local names a block with identity
 * of one of them, when substituting that block's fresh objects at the
 * original indices leaves the complete snapshot equal; and the parameter
 * operations nmf_operation_instances_find finds.
 * The workspace is left as it was and must not be in an edit. */
nmo_status_t nmf_instances_find(nmo_document_t *, const nmf_libraries_t *,
                                const nmf_library_import_t *imports, size_t import_count,
                                nmf_instances_t *out, nmf_report_t *);
/* The same, for the libraries an anchored source imports by name: what it
 * may write as items. */
nmo_status_t nmf_instances_of_source(nmo_document_t *, const nmf_libraries_t *,
                                     const nmf_ast_t *source, nmf_instances_t *out,
                                     nmf_report_t *);
/* The same, for a base file loaded afresh, so that the document a caller
 * holds is not touched. */
nmo_status_t nmf_instances_of_file(nmo_context_t *, const char *path,
                                   const nmf_libraries_t *, const nmf_ast_t *source,
                                   nmf_instances_t *out, nmf_report_t *);
/* The instance an object belongs to; NULL for none. */
const nmf_block_instance_t *nmf_instances_owner(const nmf_instances_t *, uint32_t file_id);
const nmf_native_node_t *nmf_instances_native(const nmf_instances_t *, uint32_t file_id);
/* The operation an object is the operation or a parameter of, and in
 * `member` which (0 the operation, 1 and 2 its inputs, 3 its output); NULL
 * for none. */
const nmf_operation_instance_t *nmf_instances_operation(const nmf_instances_t *, uint32_t file_id,
                                                        size_t *member);

/* For instances.c: add the parameter operations of the workspace to what
 * was found, for the imports' declarations in `program`: each whose
 * operation an import declares, whose function's types are declared types
 * the source can name and the operation has a function for, and whose
 * parameters read and write only objects that have records, when building
 * it afresh in its graph, linked as it is, makes the same objects. */
nmo_status_t nmf_operation_instances_find(nmo_document_t *, const nmf_program_t *program,
                                          const nmf_library_import_t *imports, size_t import_count,
                                          nmf_instances_t *);
nmo_status_t nmf_native_nodes_find(nmo_document_t *, const nmf_program_t *,
                                   const nmf_library_import_t *, size_t, nmf_instances_t *);
void nmf_operation_instance_dispose(nmf_operation_instance_t *);
void nmf_instances_dispose(nmf_instances_t *);

#endif
