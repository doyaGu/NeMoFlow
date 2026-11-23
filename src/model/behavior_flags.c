/* How the language writes behavior flags (behavior_flags.h). */
#include "behavior_flags.h"

#include <stddef.h>

const nmf_behavior_flag_word_t nmf_behavior_flag_words[] = {
    {"variable", "in", NMF_BEHAVIOR_VARIABLE_INPUTS},
    {"variable", "out", NMF_BEHAVIOR_VARIABLE_OUTPUTS},
    {"variable", "pin", NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS},
    {"variable", "pout", NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS},
    {"creates", "in", NMF_BEHAVIOR_CREATES_INPUTS},
    {"creates", "out", NMF_BEHAVIOR_CREATES_OUTPUTS},
    {"creates", "pin", NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS},
    {"creates", "pout", NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS},
    {"creates", "local", NMF_BEHAVIOR_CREATES_LOCALS},
    {"messages", "send", NMF_BEHAVIOR_MESSAGE_SENDER},
    {"messages", "receive", NMF_BEHAVIOR_MESSAGE_RECEIVER},
    {"editor", "settings", NMF_BEHAVIOR_CUSTOM_SETTINGS_DIALOG},
    {"editor", "parameters", NMF_BEHAVIOR_CUSTOM_EDIT_DIALOG},
    {NULL, NULL, 0},
};
