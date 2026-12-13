#ifndef NMF_SYNTHESIS_INBOX_H
#define NMF_SYNTHESIS_INBOX_H

/* One ticket per scope + delivery key. Each group has Arm/Stop pulses,
 * Message/Receiver/Self inputs and a 1-based ordinal (0 for no delivery).
 * The first data output holds the number of distinct deliveries.
 * The single pulse wakes the graph once for the entire batch. */
#define NMF_INBOX_NAME "NeMoFlow Message Inbox v1"
#define NMF_INBOX_GUID_HI 0x4e4d4603u
#define NMF_INBOX_GUID_LO 0x4d534701u
#define NMF_INBOX_VERSION 0x00010000u
#define NMF_INBOX_NODE "$flow.messages"
#define NMF_INBOX_GUID ((nmf_guid_t){NMF_INBOX_GUID_HI, NMF_INBOX_GUID_LO})
#define NMF_INBOX_RECEIVER ((nmf_guid_t){0x71d80779, 0x402f42f3})

#endif
