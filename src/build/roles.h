#ifndef NMF_BUILD_ROLES_H
#define NMF_BUILD_ROLES_H

#include "prototypes.h"
#include "../language/ast.h"
#include "../model/common.h"
#include "../model/diagnostic.h"

#include <string.h>

/* Graph and parameter keys also name the private local holding a pin default. */
static inline void nmf_named_role_key(nmf_buffer_t *out, const char *owner, const char *kind,
                                      const char *name)
{
    nmf_printf(out, "%s/%s:%zu:%s", owner, kind, strlen(name), name);
}

static inline void nmf_typed_role_key(nmf_buffer_t *out, const char *owner, const char *kind,
                                      const char *name, nmf_guid_t type)
{
    nmf_named_role_key(out, owner, kind, name);
    nmf_printf(out, "/%08x-%08x", type.d1, type.d2);
}

/* A role is one thing a structure consists of: a graph, a node, a port, a
 * parameter, a link. Roles are what declarations are turned into before
 * anything is asked of a host, and what a host's objects are matched with
 * afterwards. */

typedef enum nmf_role_kind {
    NMF_ROLE_GRAPH,
    NMF_ROLE_NOP,
    NMF_ROLE_IN,
    NMF_ROLE_OUT,
    NMF_ROLE_LINK,
    NMF_ROLE_NATIVE,
    NMF_ROLE_PIN,
    NMF_ROLE_POUT,
    NMF_ROLE_LOCAL,
    NMF_ROLE_SETTING,
    NMF_ROLE_TARGET,
    NMF_ROLE_CLOCK_WAVE,
    /* A parameter operation, whose three parameters are roles under it
     * that the host makes with it (`owned`). */
    NMF_ROLE_OPERATION
} nmf_role_kind_t;

/* How a parameter's value is kept when it is not plain bytes of its type.
 * The numbers are those a Virtools file saves. */
typedef enum nmf_storage {
    NMF_STORAGE_SUBCHUNK = 0, /* a state chunk */
    NMF_STORAGE_BUFFER = 1,   /* bytes of a length of their own */
    NMF_STORAGE_OBJECT = 2,   /* a reference to an object */
    NMF_STORAGE_NONE = 3,     /* decided by the saved value it copies */
    NMF_STORAGE_MANAGER = 4   /* an entry of a manager's table */
} nmf_storage_t;

/* A one-based source ID in the structure's location table; zero is unknown. */
typedef struct nmf_build_site {
    size_t source;
    nmf_span_t span;
} nmf_build_site_t;

typedef struct nmf_role {
    char *key, *name;
    nmf_role_kind_t kind;
    uint32_t file_id; /* What the document saved it under. */
    nmf_object_t id;  /* What the host made for it. */
    int parent, from, to;
    int16_t current_delay, initial_delay; /* Pulse links. */
    bool loops; /* A link that closes a loop on purpose. */
    /* The back edge of a lowered loop: the most times one entry to the loop
     * takes it. Zero for any other link. */
    unsigned loop_trips;
    size_t order;
    nmf_build_site_t site;
    bool present;
    bool bound_interface; /* Existing graph or pulse port in a document edit. */
    bool native_rtl;
    bool internal_pulse; /* A relay selected by its bare name on either side of a link. */
    bool wire_internal;  /* A private operation or literal of a wire expression. */
    bool wire_read;      /* The result of a wire, checked for lazy source dependencies. */
    /* A node that lowering made for a behavior, beside which the graph may
     * hold the structure its source wrote (§3.16, U2). */
    bool synthesized;
    bool pulse_summary;  /* Synchronous handlers have been checked from their trigger inputs. */
    bool frame_entry;    /* An output reached only by a later frame of a verified native pump. */
    unsigned transition_limit;
    int priority;
    /* What the source says it was saved with: a behavior's
     * `@[behavior_state]` record, a pulse's saved_active, a pin's
     * disabled. */
    const nmf_ast_value_t *saved_state;
    const char *public_name, *inline_name;
    bool saved_active, disabled;
    nmf_layout_rect_t layout;
    /* Defaults assigned at birth by the file editor. The owner ID also
     * reserves the position while the role is absent from its graph. */
    struct {
        uint32_t owner_file_id;
        float x, y;
    } editor_position;
    const nmf_prototype_t *prototype; /* Borrowed from the structure's prototypes. */
    /* An operation's guid and the types of its function. */
    nmf_guid_t operation;
    nmf_operation_function_t function;
    int wire_quotient; /* A remainder's private quotient result, or -1. */
    bool owned;  /* A parameter its owner, an operation, is made with. */
    bool unused; /* Such an input of None's type, which no link selects. */
    /* A parameter's type and value. */
    nmf_guid_t type;
    uint8_t *bytes;
    size_t byte_count;
    bool object_value; /* It holds a reference to an object. */
    bool self_ref;     /* A local holding its script's host, `= self`: CK gives it the value. */
    bool overridden; /* An explicit with value; only consulted during declaration. */
    bool extended;     /* It is kept as `storage_mode` says, not as plain bytes. */
    /* A structure's value: the bytes are the values of its plain members one
     * after another; an object member is none and has none. */
    bool members;
    /* A Collection's objects: the bytes are the numbers the document saves
     * them under, four bytes each. */
    bool object_list;
    int storage_mode;  /* nmf_storage_t */
    char *symbol;      /* The name of a manager entry. */
    /* An object value that is a script of the document, by its name: its
     * behavior, given once every script is made. */
    char *script;
    uint32_t reference_file_id, copy_file_id, manager_index;
    nmf_guid_t manager_guid;
    void *host_value; /* What a binding keeps for the value; owned by the binding. */
    /* Kept by the structure while declarations are read; -1 for none. */
    uint32_t key_hash;
    int key_next;                    /* The next role whose key hashes alike. */
    int first_child, last_child;     /* The present roles under this one, in their order, */
    int next_sibling;                /* each followed by this. */
    int name_next;                   /* The next role whose parent and name hash alike. */
    int source;                      /* The role a data link gives this one its value from. */
} nmf_role_t;

static inline const char *nmf_role_label(const nmf_role_t *role)
{
    return role->inline_name ? role->inline_name : role->name;
}

/* How many objects a Collection role holds, and the number the document
 * saves the `i`th under. */
static inline size_t nmf_role_object_count(const nmf_role_t *v)
{
    return v->object_list ? v->byte_count / 4 : 0;
}
static inline uint32_t nmf_role_object(const nmf_role_t *v, size_t i)
{
    uint32_t id;
    memcpy(&id, v->bytes + i * 4, 4);
    return id;
}

#endif
