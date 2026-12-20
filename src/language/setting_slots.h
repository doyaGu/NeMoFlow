#ifndef NMF_LANGUAGE_SETTING_SLOTS_H
#define NMF_LANGUAGE_SETTING_SLOTS_H

#include <stdbool.h>
#include <stddef.h>

/* The slots a block adds when its settings are edited, which the original's
 * export does not list: its callback makes them after the slots it always
 * has. The libraries declare them with `when` (generate.c), and a lifted
 * node that has them names its block through its library (the lift). */
typedef struct nmf_setting_slot {
    const char *library, *block;
    bool output;
    /* With a count, one slot per value of a count setting, named the number
     * from 1 then `name`, up to `count`, the most the engine runs. */
    const char *name, *type, *setting;
    unsigned count;
} nmf_setting_slot_t;

extern const nmf_setting_slot_t nmf_setting_slots[];
extern const size_t nmf_setting_slot_count;

/* The library that declares the slots `block`'s settings add; NULL when its
 * settings add none. */
const char *nmf_setting_slots_library(const char *block);

#endif
