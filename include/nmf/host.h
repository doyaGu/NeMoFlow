#ifndef NMF_HOST_H
#define NMF_HOST_H

#include "core.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What NeMoFlow asks of a host: the library that holds Virtools objects and
 * knows how to make and change them. NeMoFlow decides what a graph consists
 * of; the host makes it. Nothing here names a type of any host.
 *
 * Every table starts with its own size, so that a host built against an
 * older header stays usable, and carries a `user` pointer that is handed back
 * to each callback. A callback returns zero for success; any other value is
 * the host's own status, which NeMoFlow passes on unchanged. Strings and
 * buffers are borrowed for the duration of the call. */

/* An identifier the Virtools SDK defines: a prototype, a parameter type or a
 * manager. */
typedef struct nmf_guid {
    uint32_t d1, d2;
} nmf_guid_t;

/* An object as the host names it: a graph, a node, a port, a parameter, a
 * link or anything else it holds. Zero is no object. */
typedef uint64_t nmf_object_t;

/* Classes of the Virtools SDK that NeMoFlow asks a host to create objects
 * of, by their class identifier. */
enum { NMF_CLASS_WAVE_SOUND = 25 };

typedef enum nmf_parameter_kind {
    NMF_PARAMETER_IN,
    NMF_PARAMETER_OUT,
    NMF_PARAMETER_LOCAL,
    NMF_PARAMETER_SETTING,
    NMF_PARAMETER_TARGET
} nmf_parameter_kind_t;

/* How the value of a parameter is given. */
typedef enum nmf_store_form {
    NMF_STORE_BYTES,   /* `bytes`: the value in the type's own layout and size */
    NMF_STORE_SIZED,   /* `bytes`: a value whose size the parameter takes on */
    NMF_STORE_TEXT,    /* `bytes`: a string with its terminator */
    NMF_STORE_CHUNK,   /* `bytes`: a state chunk the parameter keeps as its value */
    NMF_STORE_OBJECT,  /* `object`: a reference to that object */
    NMF_STORE_COPY,    /* `object`: a parameter whose value is copied */
    NMF_STORE_MANAGER  /* `manager` and `index`: an entry of a manager's table */
} nmf_store_form_t;

typedef struct nmf_store {
    nmf_store_form_t form;
    const void *bytes;
    size_t size;
    nmf_object_t object;
    nmf_guid_t manager;
    uint32_t index;
} nmf_store_t;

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
    /* The object a document saved under this number; zero for none. */
    nmf_object_t (*saved)(void *user, uint32_t file_id);
} nmf_builder_t;

#ifdef __cplusplus
}
#endif
#endif
