#ifndef NMF_SYNTHESIS_WALL_H
#define NMF_SYNTHESIS_WALL_H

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

#endif
