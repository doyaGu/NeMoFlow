/* The language's words for parameter types (parameter_types.h). */
#include "parameter_types.h"

#include <string.h>

#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
const nmf_word_t nmf_words[NMF_WORD_COUNT] = {
    {"int", NMF_GUID_INT},     {"bool", NMF_GUID_BOOL}, {"float", NMF_GUID_FLOAT},
    {"str", NMF_GUID_STRING},  {"time", NMF_GUID_TIME}, {"vec3", NMF_GUID_VECTOR},
};
#pragma pop_macro("NMF_GUID_C")

const nmf_word_t *nmf_word_of_guid(nmf_guid_t guid)
{
    for (size_t i = 0; i < NMF_WORD_COUNT; i++)
        if (nmf_guid_equal(nmf_words[i].guid, guid))
            return &nmf_words[i];
    return NULL;
}

const nmf_word_t *nmf_word_of_name(const char *name)
{
    for (size_t i = 0; i < NMF_WORD_COUNT; i++)
        if (!strcmp(nmf_words[i].word, name))
            return &nmf_words[i];
    return NULL;
}
