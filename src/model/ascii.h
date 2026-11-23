#ifndef NMF_MODEL_ASCII_H
#define NMF_MODEL_ASCII_H

#include <stdbool.h>

static inline bool nmf_ascii_digit(unsigned char c) { return c >= '0' && c <= '9'; }
static inline bool nmf_ascii_alpha(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static inline bool nmf_ascii_alnum(unsigned char c)
{
    return nmf_ascii_alpha(c) || nmf_ascii_digit(c);
}
static inline bool nmf_ascii_space(unsigned char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}
static inline unsigned char nmf_ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c - 'A' + 'a') : c;
}
static inline bool nmf_ascii_hex(unsigned char c)
{
    unsigned char lower = nmf_ascii_lower(c);
    return nmf_ascii_digit(c) || (lower >= 'a' && lower <= 'f');
}

#endif
