#define _XOPEN_SOURCE 700
#include "../../src/model/unit_path.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

bool nmf_path_exact_child(const char *parent, const char *name)
{
    DIR *dir = opendir(parent);
    if (!dir)
        return false;
    struct dirent *entry;
    while ((entry = readdir(dir)) && strcmp(entry->d_name, name))
        ;
    bool found = entry != NULL;
    closedir(dir);
    return found;
}

bool nmf_path_canonical(const char *path, char result[NMF_PATH_CAPACITY])
{
    char *actual = realpath(path, NULL);
    bool ok = actual && strlen(actual) < NMF_PATH_CAPACITY;
    if (ok)
        strcpy(result, actual);
    free(actual);
    return ok;
}

bool nmf_path_identity(const char *path, bool directory, nmf_physical_file_t *identity)
{
    struct stat st;
    if (stat(path, &st) || !(directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)))
        return false;
    *identity = (nmf_physical_file_t){st.st_dev, st.st_ino};
    return true;
}
