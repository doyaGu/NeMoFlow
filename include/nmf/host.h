#ifndef NMF_HOST_H
#define NMF_HOST_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What NeMoFlow asks of a host: the library that holds Virtools objects and
 * knows how to make and change them. NeMoFlow decides what a graph consists
 * of; the host makes it. Nothing here names a type of any host.
 *
 * Set each table's size to sizeof the declared type. Optional callbacks
 * may be NULL. Each table carries a user pointer that is handed back
 * to each callback. A callback returns zero for success; any other value is
 * the host's own status, which NeMoFlow passes on unchanged. Strings and
 * buffers are borrowed for the duration of the call. */

/* An object as the host names it: a graph, a node, a port, a parameter, a
 * link or anything else it holds. Zero is no object. */
typedef uint64_t nmf_object_t;

/* Classes of the Virtools SDK that NeMoFlow names, by their class identifier. */
enum { NMF_CLASS_BEHAVIORAL_OBJECT = 19, NMF_CLASS_WAVE_SOUND = 25, NMF_CLASS_DATA_ARRAY = 52 };

typedef enum nmf_parameter_kind {
    NMF_PARAMETER_IN,
    NMF_PARAMETER_OUT,
    NMF_PARAMETER_LOCAL,
    NMF_PARAMETER_SETTING,
    NMF_PARAMETER_TARGET,
    NMF_PARAMETER_THIS /* A local whose value and type are always its script's host. */
} nmf_parameter_kind_t;

/* How the value of a parameter is given. */
typedef enum nmf_store_form {
    NMF_STORE_BYTES,   /* `bytes`: the value in the type's own layout and size */
    NMF_STORE_SIZED,   /* `bytes`: a value whose size the parameter takes on */
    NMF_STORE_TEXT,    /* `bytes`: a string with its terminator */
    NMF_STORE_CHUNK,   /* `bytes`: a state chunk the parameter keeps as its value */
    NMF_STORE_OBJECT,  /* `object`: a reference to that object */
    NMF_STORE_COPY,    /* `object`: a parameter whose value is copied */
    NMF_STORE_MANAGER, /* `manager` and `index`: an entry of a manager's table */
    NMF_STORE_MEMBERS, /* `members`: a structure's value, a parameter for each member */
    NMF_STORE_TYPE,    /* `type`: a parameter type, which the original saves by its guid */
    NMF_STORE_OBJECTS  /* `objects` and `object_count`: the objects a Collection holds, at
                        * least one, in order, duplicates kept */
} nmf_store_form_t;

typedef struct nmf_store_member nmf_store_member_t;

typedef struct nmf_store {
    nmf_store_form_t form;
    const void *bytes;
    size_t size;
    nmf_object_t object;
    nmf_guid_t manager;
    uint32_t index;
    const nmf_store_member_t *members;
    size_t member_count;
    nmf_guid_t type;
    const nmf_object_t *objects; /* Zero for an object the document does not have. */
    size_t object_count;
} nmf_store_t;

/* A member of a structure, in the order of its type's members: the member's
 * type and its value, NMF_STORE_BYTES, NMF_STORE_TYPE or NMF_STORE_OBJECT,
 * whose object is zero for none. */
struct nmf_store_member {
    nmf_guid_t type;
    nmf_store_t value;
};

/* ---- The catalog ---------------------------------------------------------
 *
 * The prototypes a node can be made from and the parameter types the host
 * knows. NeMoFlow reads a prototype through these calls and keeps its own
 * copy, so a host hands out nothing it has to keep alive: a string is
 * borrowed until the catalog is asked again. */

/* A prototype as the host names it. Zero is none. */
typedef uint64_t nmf_entry_t;

typedef struct nmf_prototype_info {
    nmf_guid_t guid;
    const char *name;
    uint32_t version;
    uint32_t flags;       /* The behavior flags of the Virtools SDK. */
    int compatible_class; /* The class its owner has to be of; zero for none given. */
    size_t slots[NMF_SLOT_KINDS];
} nmf_prototype_info_t;

typedef struct nmf_slot_info {
    const char *name;
    nmf_guid_t type;   /* Of a parameter. */
    const char *value; /* Its default as the catalog writes it; NULL for none. */
    bool setting;      /* NMF_SLOT_LOCAL: a setting rather than a local. */
    /* `value` is written as a NeMoFlow literal, the way a block declaration
     * writes a default ("10", "false", "message(\"Hit\")"), rather than in
     * the host's own form. */
    bool literal;
} nmf_slot_info_t;

/* How the original keeps the values of a parameter type: the flags of its
 * type description, with the Virtools SDK's values (CKPARAMETERTYPE_*). */
enum {
    NMF_TYPE_VARIABLE_SIZE = 0x01,        /* values vary in size */
    NMF_TYPE_HIDDEN = 0x04,               /* not offered in the editor */
    NMF_TYPE_FLAGS = 0x08,                /* a set of named bits */
    NMF_TYPE_STRUCT = 0x10,               /* member parameters, one per member */
    NMF_TYPE_ENUM = 0x20,                 /* one of a list of named ints */
    NMF_TYPE_USER = 0x40,                 /* made in the editor */
    NMF_TYPE_NO_ENDIAN_CONVERSION = 0x80  /* saved as it is, without swapping bytes */
};

/* A parameter type as the original describes it (CKParameterTypeDesc). */
typedef struct nmf_type_info {
    size_t size;             /* The bytes a value is created with (DefaultSize). */
    unsigned flags;          /* NMF_TYPE_* */
    int object_class;        /* The class its values refer to; zero for none (Cid). */
    nmf_guid_t derived_from; /* The type it derives from; zero for none. */
    nmf_guid_t saved_by;     /* The manager that saves its values; zero for none. */
    size_t members;          /* An enum's, flags' or structure's: see `member`. */
} nmf_type_info_t;

/* A member of an enum or flags (its name and value) or of a structure (its
 * name and type). */
typedef struct nmf_type_member {
    const char *name;
    int32_t value;   /* NMF_TYPE_ENUM, NMF_TYPE_FLAGS */
    nmf_guid_t type; /* NMF_TYPE_STRUCT */
} nmf_type_member_t;

/* A function of a parameter operation, as the original registers one
 * (CKParameterManager::RegisterOperationFunction): the types of its result
 * and of its two inputs, an input it does not take being the None type's
 * guid, 1CB10760-419F50C5. */
typedef struct nmf_operation_function {
    nmf_guid_t result, input1, input2;
} nmf_operation_function_t;

typedef struct nmf_catalog {
    size_t size;
    void *user;
    /* The prototype of this name; zero when there is none or more than one. */
    nmf_entry_t (*find)(void *user, const char *name);
    int (*describe)(void *user, nmf_entry_t entry, nmf_prototype_info_t *out);
    int (*slot)(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                nmf_slot_info_t *out);
    /* The parameter type of this name; false for none. */
    bool (*type)(void *user, const char *name, nmf_guid_t *out);
    /* The name a parameter type is written with; NULL for a type without one. */
    const char *(*type_name)(void *user, nmf_guid_t type);
    /* The parameter type that refers to objects of a class; false for none. */
    bool (*class_type)(void *user, int class_id, nmf_guid_t *out);
    /* How a parameter type is described; false for a type the host does not
     * know. */
    bool (*type_info)(void *user, nmf_guid_t type, nmf_type_info_t *out);
    /* Whether parameters of two types may be connected: the same type, or
     * one derived from the other. */
    bool (*compatible)(void *user, nmf_guid_t a, nmf_guid_t b);
    /* The prototype of this guid; zero for none. An `extern block` names the
     * prototype it declares by its guid. */
    nmf_entry_t (*lookup)(void *user, nmf_guid_t guid);
    /* A member of an enum, flags or structure, in the type's order; false
     * past the last. An `extern type` names its members, and a catalog may
     * write an enum's default by name. */
    bool (*member)(void *user, nmf_guid_t type, size_t index, nmf_type_member_t *out);
    /* The parameter operation of a guid: its name, and in `functions` how
     * many functions are registered for it; NULL for none. An `extern
     * operation` names the operation it declares by its guid. */
    const char *(*operation)(void *user, nmf_guid_t guid, size_t *functions);
    /* A function of an operation, in the host's order; false past the last. */
    bool (*operation_function)(void *user, nmf_guid_t guid, size_t index,
                               nmf_operation_function_t *out);
    /* The scan code of a key by the name the original gives it; 0 for a
     * name that is no key. NULL when the host has no key names. */
    uint32_t (*key)(void *user, const char *name);
    /* The guid of the parameter operation `operation` gives this name; false
     * for none. NULL when the host cannot look an operation up by name. */
    bool (*operation_named)(void *user, const char *name, nmf_guid_t *out);
    /* The name the original gives a key's scan code, which `key` reads
     * back; NULL for a code that is no key, or when the host has no names. */
    const char *(*key_name)(void *user, uint32_t code);
    /* Optional directional proof for connecting different object classes.
     * compatible() alone does not distinguish a base from a derived class. */
    bool (*class_derives)(void *user, int child, int parent);
} nmf_catalog_t;

/* ---- Objects ------------------------------------------------------------- */

/* Objects that exist before anything is built: those of the document a graph
 * is added to. A host without one answers that there are none. */
typedef struct nmf_objects {
    size_t size;
    void *user;
    /* How many saved objects have this name and are of this class or one
     * derived from it. The number the document saved the last of them under
     * goes to `saved`. */
    size_t (*named)(void *user, const char *name, int class_id, uint32_t *saved);
    /* The object a document saved under this number; zero for none. */
    nmf_object_t (*saved)(void *user, uint32_t file_id);
    /* Resolve an exact, unique int column on the saved DataArray. On success
     * report its zero-based ordinal. An absent callback offers no typed array
     * bindings. */
    bool (*array_int_column)(void *user, uint32_t file_id, const char *name, int32_t *ordinal);
} nmf_objects_t;

/* ---- The builder --------------------------------------------------------- */

/* What a behavior, pulse or pin was saved with, where the source gives it.
 * `present` holds the NMF_SAVED_* bits of the fields given; a field left
 * out keeps what the host made. Behavior fields take the Virtools SDK's
 * values: CKBEHAVIOR_* flags, and the scene activity flags of a script. */
enum {
    NMF_SAVED_FLAGS = 0x01, NMF_SAVED_PRIORITY = 0x02, NMF_SAVED_CLASS = 0x04,
    NMF_SAVED_VERSION = 0x08, NMF_SAVED_RUNTIME_FLAGS = 0x10, NMF_SAVED_ACTIVITY = 0x20,
    NMF_SAVED_ACTIVE = 0x40,  /* A pulse: active when saved. */
    NMF_SAVED_DISABLED = 0x80 /* A pin or target: off. */
};
typedef struct nmf_saved_state {
    unsigned present;
    uint32_t flags, version, runtime_flags, activity;
    int32_t priority, compatible_class;
} nmf_saved_state_t;

/* Making graphs. The host creates what it is asked for and nothing else: a
 * node gets no ports beyond those NeMoFlow adds to it. */
typedef struct nmf_builder {
    size_t size;
    void *user;
    /* A graph inside `parent`, or a script of its own for no parent. */
    int (*graph)(void *user, nmf_object_t parent, const char *name, nmf_object_t *out);
    /* A node of a prototype inside a graph. A priority of zero is the
     * host's default. */
    int (*node)(void *user, nmf_object_t graph, nmf_guid_t prototype, const char *name,
                int priority, nmf_object_t *out);
    /* A pulse port of a graph or node, after those it already has. */
    int (*pulse)(void *user, nmf_object_t owner, bool output, const char *name, nmf_object_t *out);
    /* A parameter of a graph or node, after those of its kind. */
    int (*parameter)(void *user, nmf_object_t owner, nmf_parameter_kind_t kind, nmf_guid_t type,
                     const char *name, nmf_object_t *out);
    int (*store)(void *user, nmf_object_t parameter, const nmf_store_t *value);
    /* A pulse link of `graph` between two ports, without delay. */
    int (*link)(void *user, nmf_object_t graph, nmf_object_t from, nmf_object_t to,
                nmf_object_t *out);
    int (*unlink)(void *user, nmf_object_t graph, nmf_object_t link);
    /* A data link: `to` reads, or is written from, `from`. */
    int (*connect)(void *user, nmf_object_t from, nmf_object_t to);
    /* An object that is not part of a graph but belongs to what is built. */
    int (*object)(void *user, int class_id, const char *name, nmf_object_t *out);
    /* The index of a message type, which the host adds when it has none of
     * that name. */
    int (*message)(void *user, const char *name, uint32_t *index);
    /* A parameter operation inside a graph, and the three parameters the
     * original makes with it (CKBehavior::CreateParameterOperation), which
     * go to `parameters`: its first input, its second input and its output,
     * of the types of `function`. An input the function does not take is
     * of the None type, and nothing is linked to it. The original names the
     * operation after its declaration and the parameters "Pin 0", "Pin 1"
     * and "Pout 0". */
    int (*operation)(void *user, nmf_object_t graph, nmf_guid_t operation,
                     const nmf_operation_function_t *function, nmf_object_t *out,
                     nmf_object_t parameters[3]);
    /* Optional. A pulse link with explicit saved current and initial delays. */
    int (*link_delayed)(void *user, nmf_object_t graph, nmf_object_t from, nmf_object_t to,
                        int16_t current_delay, int16_t initial_delay, nmf_object_t *out);
    /* Optional. Append an existing pin or pout to this graph's interface
     * without transferring ownership or renaming the object. */
    int (*expose_parameter)(void *user, nmf_object_t graph, nmf_object_t parameter);
    /* Optional for a CK2-compatible scheduler. Read its current maximum
     * iteration setting without changing the host. Return zero on success.
     * The compiler uses the value to check supported paths before emission. */
    int (*iteration_budget)(void *user, int32_t *out);
    /* Optional. Give an object the state its source says it was saved
     * with, once everything of it is made. */
    int (*saved)(void *user, nmf_object_t object, const nmf_saved_state_t *state);
    /* Optional. The index of an attribute type the document declares;
     * nonzero when it declares none of that name. */
    int (*attribute)(void *user, const char *name, uint32_t *index);
} nmf_builder_t;

/* ---- A host as a whole --------------------------------------------------- */

typedef struct nmf_host {
    size_t size;
    const nmf_catalog_t *catalog;
    const nmf_objects_t *objects; /* NULL for a host with no objects of its own. */
    const nmf_builder_t *builder;
} nmf_host_t;

#ifdef __cplusplus
}
#endif
#endif
