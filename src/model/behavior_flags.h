#ifndef NMF_MODEL_BEHAVIOR_FLAGS_H
#define NMF_MODEL_BEHAVIOR_FLAGS_H

/* The behavior flags of the Virtools SDK (CK_BEHAVIOR_FLAGS) that a
 * prototype declares, by the SDK's own values. The others are the state of
 * a behavior while it runs and are set by the engine. */
enum {
    NMF_BEHAVIOR_ACTIVE = 0x00000001, /* A behavior made from it starts active. */
    NMF_BEHAVIOR_CUSTOM_SETTINGS_DIALOG = 0x00000020,
    NMF_BEHAVIOR_VARIABLE_INPUTS = 0x00000080,
    NMF_BEHAVIOR_VARIABLE_OUTPUTS = 0x00000100,
    NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS = 0x00000200,
    NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS = 0x00000400,
    NMF_BEHAVIOR_MESSAGE_SENDER = 0x00010000,
    NMF_BEHAVIOR_MESSAGE_RECEIVER = 0x00020000,
    NMF_BEHAVIOR_TARGETABLE = 0x00040000,
    NMF_BEHAVIOR_CUSTOM_EDIT_DIALOG = 0x00080000,
    NMF_BEHAVIOR_CREATES_INPUTS = 0x01000000,
    NMF_BEHAVIOR_CREATES_OUTPUTS = 0x02000000,
    NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS = 0x04000000,
    NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS = 0x08000000,
    NMF_BEHAVIOR_CREATES_LOCALS = 0x40000000,
    /* Of a behavior, not a prototype: the bits CK keeps only while it runs
     * (active, executed last frame, deactivate, reset and activate next
     * frame). A saved file joins them with the rest; libnmo keeps them as
     * runtime flags. */
    NMF_BEHAVIOR_RUNTIME_STATE = 0x10E00001,
    /* Of a saved behavior: a priority, and a class, follow its flags. */
    NMF_BEHAVIOR_SAVED_PRIORITY = 0x00000004,
    NMF_BEHAVIOR_SAVED_CLASS = 0x00000010
};

/* How the language writes them: each flag is a word in the list of one
 * attribute, `variable: ["pin"]`. The last entry has no key. */
typedef struct nmf_behavior_flag_word {
    const char *key, *word;
    unsigned flag;
} nmf_behavior_flag_word_t;
extern const nmf_behavior_flag_word_t nmf_behavior_flag_words[];

#endif
