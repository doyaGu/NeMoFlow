#ifndef NMF_BLOCK_IDS_H
#define NMF_BLOCK_IDS_H

#include "common.h"

/* The blocks NeMoFlow knows by number. A host that runs or reads a graph
 * NeMoFlow made has to recognise them: the original's prototypes whose nodes
 * NeMoFlow gives a meaning to, and the helper blocks it writes into a graph
 * for what no original block does. The values are fixed by the saved files;
 * a guid macro expands to a C compound literal. */

/* ---- The original's blocks ---------------------------------------------- */

/* Prototypes whose nodes NeMoFlow gives a meaning to by their guid, as the
 * language gives parameter types theirs: what a Nop passes on, which slots
 * of Identity, Switch On Parameter, Mini Calculator and Test take a type
 * from their link, what Keep Active and Wait Message keep running. The
 * libraries declare the same guids (a test holds them to it). */
#define NMF_BLOCK_NOP NMF_GUID_C(0x302561c4, 0x0d282980)
#define NMF_BLOCK_DELAYER NMF_GUID_C(0x15d472a5, 0x3bea409f)
#define NMF_BLOCK_TIMER NMF_GUID_C(0xa2a5a63a, 0xe4e7e8e5)
#define NMF_BLOCK_COUNTER NMF_GUID_C(0x998f000f, 0xf000f899)
#define NMF_BLOCK_BINARY_SWITCH NMF_GUID_C(0xeb506901, 0x984afccc)
#define NMF_BLOCK_IDENTITY NMF_GUID_C(0x15151652, 0xaeefffd5)
#define NMF_BLOCK_SWITCH_ON_PARAMETER NMF_GUID_C(0x4c42aace, 0x1da45635)
#define NMF_BLOCK_KEEP_ACTIVE NMF_GUID_C(0x7160133a, 0x1f2532fe)
#define NMF_BLOCK_WAIT_MESSAGE NMF_GUID_C(0x4587ffee, 0x4587ffdd)
#define NMF_BLOCK_MINI_CALCULATOR NMF_GUID_C(0x55bc3115, 0x1dfe1e40)
#define NMF_BLOCK_TEST NMF_GUID_C(0x17d66d26, 0x726b7dec)
enum { NMF_BLOCK_NOP_VERSION = 65536 };
enum { NMF_BLOCK_DELAYER_VERSION = 131072 };
enum { NMF_BLOCK_TIMER_VERSION = 65541 };
enum { NMF_BLOCK_COUNTER_VERSION = 131072 };
enum { NMF_BLOCK_BINARY_SWITCH_VERSION = 65536 };
enum { NMF_BLOCK_TEST_VERSION = 65536 };
enum { NMF_BLOCK_IDENTITY_VERSION = 65536 };
enum { NMF_BLOCK_KEEP_ACTIVE_VERSION = 65536 };
enum { NMF_BLOCK_WAIT_MESSAGE_VERSION = 65536 };

/* Moving an entity, and the class of what is moved. */
#define NMF_BLOCK_TRANSLATE NMF_GUID_C(0x000d000d, 0x000d000d)
#define NMF_BLOCK_SET_POSITION NMF_GUID_C(0xe456e78a, 0x456789aa)
#define NMF_GUID_ENTITY_3D NMF_GUID_C(0x5b8a05d5, 0x31ea28d4)
#define NMF_CLASS_ENTITY_3D 33

/* ---- NeMoFlow's helper blocks ------------------------------------------- */

/* Calls into a defined block and integer checks. */
#define NMF_CHECK_INT_NAME "NeMoFlow Check Int v1"
#define NMF_CALL_NOP_NAME "NeMoFlow Call Nop v1"
#define NMF_CALL_CHECK_INT_NAME "NeMoFlow Call Check Int v1"
#define NMF_CALL_GUID_HI 0x4e4d4603u
#define NMF_CHECK_INT_GUID_LO 0x43414c01u
#define NMF_CALL_NOP_GUID_LO 0x43414c02u
#define NMF_CALL_CHECK_INT_GUID_LO 0x43414c03u
#define NMF_CALL_VERSION 0x00010000u

/* Entity handles: binding, reading and moving a 3D entity. */
#define NMF_ENTITY_BIND_NAME "NeMoFlow Bind Entity v1"
#define NMF_ENTITY_POSITION_NAME "NeMoFlow Read Position v1"
#define NMF_ENTITY_TRANSLATE_NAME "NeMoFlow Call Translate v1"
#define NMF_ENTITY_SET_POSITION_NAME "NeMoFlow Call Set Position v1"
#define NMF_ENTITY_GUARD_NAME "NeMoFlow Check Entity v1"
#define NMF_ENTITY_GUID_HI 0x4e4d4603u
#define NMF_ENTITY_BIND_LO 0x454e5401u
#define NMF_ENTITY_POSITION_LO 0x454e5402u
#define NMF_ENTITY_TRANSLATE_LO 0x454e5403u
#define NMF_ENTITY_SET_POSITION_LO 0x454e5404u
#define NMF_ENTITY_GUARD_LO 0x454e5405u
#define NMF_ENTITY_VERSION 0x00010000u
#define NMF_ENTITY_OBJECT_SLOT "Entity"
#define NMF_ENTITY_ID_SLOT "Identity"
#define NMF_ENTITY_LOW_SLOT "Instance Low"
#define NMF_ENTITY_HIGH_SLOT "Instance High"
enum { NMF_ENTITY_ID, NMF_ENTITY_INSTANCE_LOW, NMF_ENTITY_INSTANCE_HIGH, NMF_ENTITY_HANDLE_WORDS };

/* Wall-clock timers. */
#define NMF_WALL_GUID_HI 0x4e4d4603u
#define NMF_WALL_ARM_LO 0x57414c01u
#define NMF_WALL_SAMPLE_LO 0x57414c02u
#define NMF_WALL_DUE_LO 0x57414c03u
#define NMF_WALL_ARM_NAME "NeMoFlow Arm Wall v1"
#define NMF_WALL_SAMPLE_NAME "NeMoFlow Sample Wall v1"
#define NMF_WALL_DUE_NAME "NeMoFlow Wall Due v1"
#define NMF_WALL_VERSION 0x00010000u
#define NMF_WALL_DURATION "Duration"

/* Each timestamp or interval is carried as two int words, low first. */
#define NMF_WALL_SAMPLE_FIELDS(X) X("Now Low") X("Now High")
#define NMF_WALL_TICKET_FIELDS(X) \
    X("Start Low") X("Start High") X("Duration Low") X("Duration High")
enum { NMF_WALL_WORDS = 2, NMF_WALL_TICKET_WORDS = 2 * NMF_WALL_WORDS };

/* Int cells of a DataArray. Found, Not Found and Fault are distinct
 * control outputs. Row (and Value for writes) come from private snapshots.
 * Column Name and Column Index specify the signature to check at runtime. */
#define NMF_ARRAY_CELL_READ "NeMoFlow Read Int Cell v1"
#define NMF_ARRAY_CELL_WRITE "NeMoFlow Write Int Cell v1"
#define NMF_ARRAY_CELL_GUID_HI 0x4e4d4603u
#define NMF_ARRAY_CELL_READ_LO 0x41525201u
#define NMF_ARRAY_CELL_WRITE_LO 0x41525202u
#define NMF_VIEW_READ "NeMoFlow Read View v1"
#define NMF_VIEW_WRITE "NeMoFlow Write View v1"
#define NMF_VIEW_READ_LO 0x41525203u
#define NMF_VIEW_WRITE_LO 0x41525204u
#define NMF_HOST_WORD "NeMoFlow Host Word v1"
#define NMF_HOST_KEY "NeMoFlow Key Sample v1"
#define NMF_HOST_DRAW "NeMoFlow Draw Text v1"
#define NMF_HOST_WORD_LO 0x41525205u
#define NMF_HOST_KEY_LO 0x41525206u
#define NMF_HOST_DRAW_LO 0x41525207u
enum nmf_view_operation {
    NMF_VIEW_INT = 1, NMF_VIEW_PARAMETER_INT, NMF_VIEW_PARAMETER_BOOL,
    NMF_ROWS_COUNT, NMF_ROWS_APPEND_FLAG, NMF_ROWS_FLAG, NMF_ROWS_DROP,
    NMF_ROWS_EQUAL, NMF_ROWS_BELOW, NMF_ROWS_ABOVE, NMF_ROWS_UNEQUAL, NMF_ROWS_FLAG_EQUAL,
    NMF_ROWS_TEXT, NMF_VIDEO_DRIVERS, NMF_VIDEO_MODES, NMF_VIEW_STR, NMF_VIEW_FLOAT,
    NMF_HOST_LOG, NMF_HOST_HELD, NMF_HOST_TEXT, NMF_HOST_LITERAL,
    NMF_FLOAT_FROM_INT, NMF_FLOAT_DIVIDE, NMF_FLOAT_LT, NMF_FLOAT_LE, NMF_FLOAT_GT,
    NMF_FLOAT_GE, NMF_FLOAT_EQ, NMF_FLOAT_NE
};
/* Structural operations use a read-shaped result ABI. Their table
 * mutations must be visible to scheduling and independent effect checks. */
static inline int nmf_view_mutates_table(int op)
{
    return op == NMF_ROWS_APPEND_FLAG || op == NMF_ROWS_DROP ||
           (op >= NMF_ROWS_EQUAL && op <= NMF_ROWS_FLAG_EQUAL) ||
           op == NMF_VIDEO_DRIVERS || op == NMF_VIDEO_MODES;
}
#define NMF_ARRAY_CELL_VERSION 0x00010000u

/* The message inbox of a behavior: one ticket per scope + delivery key.
 * Each group has Arm/Stop pulses, Message/Receiver/Self inputs and a
 * 1-based ordinal (0 for no delivery).
 * The first data output holds the number of distinct deliveries.
 * The single pulse wakes the graph once for the entire batch. */
#define NMF_INBOX_NAME "NeMoFlow Message Inbox v1"
#define NMF_INBOX_GUID_HI 0x4e4d4603u
#define NMF_INBOX_GUID_LO 0x4d534701u
#define NMF_INBOX_VERSION 0x00010000u
#define NMF_INBOX_NODE "$flow.messages"
#define NMF_INBOX_GUID NMF_GUID_C(NMF_INBOX_GUID_HI, NMF_INBOX_GUID_LO)
#define NMF_INBOX_RECEIVER NMF_GUID_C(0x71d80779, 0x402f42f3)

#endif
