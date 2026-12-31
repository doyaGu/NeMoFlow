#ifndef NMF_CLI_OUTPUT_H
#define NMF_CLI_OUTPUT_H

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <stdio.h>

/* Text written to standard output has the bytes `-o` writes to a file:
 * Windows would otherwise end each line with CR LF. */
static inline void plain_output(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

#endif
