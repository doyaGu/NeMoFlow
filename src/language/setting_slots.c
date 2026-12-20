/* The slots blocks add for their settings (setting_slots.h). */
#include "setting_slots.h"

#include <string.h>

const nmf_setting_slot_t nmf_setting_slots[] = {
    {"TT_Gravity_RT", "TT SpeedOMeter", false, "Minimum Speed", "Float", "Calculate relative speed?", 0},
    {"TT_Gravity_RT", "TT SpeedOMeter", false, "Maximum Speed", "Float", "Calculate relative speed?", 0},
    {"TT_Gravity_RT", "TT SpeedOMeter", true, "Relative Speed", "Float", "Calculate relative speed?", 0},
    {"TT_Gravity_RT", "TT Sky", false, ".Side-Mat", "Material", "Side Materials", 32},
    {"TT_Gravity_RT", "TT Sky", false, "Top Mat", "Material", "Top Material", 0},
    {"TT_Gravity_RT", "TT Sky", false, "Bottom Mat", "Material", "Bottom Material", 0},
};
const size_t nmf_setting_slot_count = sizeof(nmf_setting_slots) / sizeof(*nmf_setting_slots);

const char *nmf_setting_slots_library(const char *block)
{
    for (size_t i = 0; block && i < nmf_setting_slot_count; i++)
        if (!strcmp(nmf_setting_slots[i].block, block))
            return nmf_setting_slots[i].library;
    return NULL;
}
