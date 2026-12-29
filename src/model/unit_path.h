#ifndef NMF_UNIT_PATH_H
#define NMF_UNIT_PATH_H

#include <stdbool.h>
#include <stdint.h>

enum { NMF_PATH_CAPACITY = 4096 };
typedef struct {
    uintmax_t device, inode;
} nmf_physical_file_t;

/* The host must test directory spelling even on a case-insensitive disk. */
bool nmf_path_exact_child(const char *parent, const char *name);
bool nmf_path_canonical(const char *path, char result[NMF_PATH_CAPACITY]);
bool nmf_path_identity(const char *path, bool directory, nmf_physical_file_t *identity);

#endif
