#ifndef NMF_LANGUAGE_NATIVE_EFFECTS_H
#define NMF_LANGUAGE_NATIVE_EFFECTS_H

typedef enum {
    PRIVATE, RANDOM_SOURCE, MESSAGE_QUEUE, POSITION, SCRIPT_STATE, COLUMN,
    AUDIO_PLAYBACK, PHYSICS_CONSTRAINT, UNKNOWN_HOST
} shared_kind_t;

/* Both the interface pass and the physical pulse walk use this catalog.
 * A known GUID always overrides an untrusted display name. */
typedef struct native_effect {
    const char *name;
    nmf_guid_t guid;
    shared_kind_t kind;
    bool read_only;
} native_effect_t;

static const native_effect_t *native_effect(nmf_guid_t guid, nmf_text_t spelling)
{
    static const native_effect_t effects[] = {
        {"Get Cell", {0x33b99f51, 0x07d95c45}, COLUMN, true},
        {"Iterator If", {0x6bec4be6, 0x12d64c7c}, COLUMN, true},
        {"Set Cell", {0x30ed1c6d, 0x4a3b7067}, COLUMN, false},
        {"Wave Player", {0x5bde0e45, 0x2e2107d5}, AUDIO_PLAYBACK, false},
        {"Set Physics Hinge", {0x41cd3653, 0x0de60c1d}, PHYSICS_CONSTRAINT, false},
        {"Set Position", {0xe456e78a, 0x456789aa}, POSITION, false},
        {"Set World Matrix", {0xaa4aa6f0, 0xddefdef4}, POSITION, false},
        {"Translate", {0x000d000d, 0x000d000d}, POSITION, false},
        {"Scale", {0x41236987, 0xa54a87a6}, POSITION, false},
        {"Activate Script", {0x4c7e7bc3, 0x0b693155}, SCRIPT_STATE, false},
        {"Deactivate Script", {0x14367c05, 0x635b24f9}, SCRIPT_STATE, false},
        {"Bezier Progression", {0x6bb8699a, 0x29fb6a4b}, PRIVATE, false},
        {"Interpolator", {0x35503950, 0x2dde7a65}, PRIVATE, false},
        /* Key Event reads the input snapshot. Its state is its own pout. */
        {"Key Event", {0x1af2274b, 0x6b8c1524}, PRIVATE, true},
        {"Wait Message", {0x4587ffee, 0x4587ffdd}, PRIVATE, false}, /* per-instance subscription */
        {"Timer", {0xa2a5a63a, 0xe4e7e8e5}, PRIVATE, false},
        {"Op", {0x2d5d6d01, 0x6a353eb0}, PRIVATE, false},
        {"Nop", {0x302561c4, 0x0d282980}, PRIVATE, false},
        {"Identity", {0x15151652, 0xaeefffd5}, PRIVATE, false},
        {"Binary Switch", {0xeb506901, 0x984afccc}, PRIVATE, false},
        {"Parameter Selector", {0x63eb2b0c, 0x27e2767e}, PRIVATE, false},
        {"Switch On Parameter", {0x4c42aace, 0x1da45635}, PRIVATE, false},
        {"Test", {0x17d66d26, 0x726b7dec}, PRIVATE, false},
        {"Counter", {0x998f000f, 0xf000f899}, PRIVATE, false},
        {"Sequencer", {0x42530844, 0x257b6053}, PRIVATE, false},
        {"Delayer", {0x15d472a5, 0x3bea409f}, PRIVATE, false},
        {"Iterator", {0x198f0af9, 0x0268249f}, PRIVATE, false},
        {"Calculator", {0x4bc209b8, 0x5b3679b0}, PRIVATE, false},
        {"Mini Calculator", {0x55bc3115, 0x1dfe1e40}, PRIVATE, false},
        {"Get Delta Time", {0x47dc3232, 0x64bf203a}, PRIVATE, false},
        {"Random", {0x0c622386, 0x1c3054f7}, RANDOM_SOURCE, false},
        {"Random Switch", {0x79d72fde, 0x2e9d0912}, RANDOM_SOURCE, false},
        {"Send Message", {0xa20e8d5b, 0xdf002150}, MESSAGE_QUEUE, false},
        {"Broadcast Message", {0x3d6c4ae1, 0x72ae2cd6}, MESSAGE_QUEUE, false},
        {"Check For Message", {0x61226639, 0x6d390cb7}, MESSAGE_QUEUE, false},
        {"Switch On Message", {0x1bb23f1d, 0x17ff14b9}, MESSAGE_QUEUE, false},
    };
    for (size_t i = 0; i < sizeof(effects) / sizeof(*effects); ++i)
        if (guid.d1 || guid.d2 ? nmf_guid_equal(effects[i].guid, guid)
                              : nmf_text_is(spelling, effects[i].name))
            return effects + i;
    return NULL;
}

#endif
