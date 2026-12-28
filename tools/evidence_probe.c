/* Read-only probe for the external evidence verifier. Resolve imports and
 * saved companions through the same file interface as the compiler. */
#define _GNU_SOURCE
#include "nmf/core.h"
#include "nmf/library.h"
#include "../adapters/libnmo/fs.h"
#include "../adapters/libnmo/structure.h"
#include "../src/build/script.h"
#include "../src/files/import.h"
#include "../src/behavior/model.h"
#include "object/nmo_object_enum_defs.h"
#include "type/nmo_type_system.h"
#ifdef NMF_EVIDENCE_ENGINE
#include "nmf/libnmo_engine.h"
#include "document/nmo_document_load.h"
#include "object/nmo_class_ids.h"
#include "bb/nmo_bb_virtools.h"
#endif
#include <stdlib.h>
#include <string.h>
#include "object/nmo_context.h"

#include <inttypes.h>
#include <stdio.h>
#if defined(__unix__) || defined(__APPLE__)
#include <dlfcn.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

static void signature(nmf_operation_function_t sig)
{
    printf(" %08x%08x %08x%08x %08x%08x", sig.result.d1, sig.result.d2,
           sig.input1.d1, sig.input1.d2, sig.input2.d1, sig.input2.d2);
}

#include "evidence_host.inc"

static int inspect(nmo_context_t *ctx, const char *file, const nmf_libraries_t *libraries, nmf_diagnostic_t *d, const char *graph)
{
    char *text = NULL, hash[65], rules[65], structure[65];
    size_t size;
    nmf_program_t *program = NULL;
    const nmf_fs_t *fs = nmf_libnmo_fs();
    if (nmf_file_source_sha256(fs, file, hash, d) != NMF_OK ||
        nmf_file_source_read(fs, file, NULL, &text, &size, d) != NMF_OK)
        return 1;
    nmf_sources_t loaded = {0};
    nmf_source_t sources[NMF_SOURCE_LIMIT];
    char *virtual_paths[NMF_SOURCE_LIMIT] = {0};
    char *entry_path = fs->canonical_path(fs->user, file);
    size_t root_length = 0;
    if (entry_path)
        for (size_t i = 0; entry_path[i]; ++i)
            if (entry_path[i] == '/' || entry_path[i] == '\\')
                root_length = i + 1;
    nmf_file_group_t group = {0};
    nmf_buffer_t bytes = {.data = text, .size = size};
    int result = 1;
    if (nmf_file_sources_open(fs, &loaded, file, &bytes, &group, &group, libraries, d) != NMF_OK)
        goto done;
    size_t count = 0;
    for (size_t i = 0; i < loaded.count; ++i) {
        if (loaded.units[i].library)
            continue;
        sources[count] = *nmf_sources_text(&loaded, i);
        const char *path = loaded.units[i].path ? loaded.units[i].path : entry_path;
        if (!path || !entry_path || strncmp(path, entry_path, root_length))
            goto done;
        size_t length = strlen(path + root_length);
        virtual_paths[count] = malloc(length + 1);
        if (!virtual_paths[count])
            goto done;
        memcpy(virtual_paths[count], path + root_length, length + 1);
        for (size_t j = 0; j < length; ++j)
            if (virtual_paths[count][j] == '\\')
                virtual_paths[count][j] = '/';
        sources[count].path = virtual_paths[count];
        ++count;
    }
    nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    if (nmf_analyze_expansion(sources, count, libraries, nmf_build_expand_facts, &catalog, &program, d) != NMF_OK)
        goto done;
    nmf_file_protocol_hashes(rules, structure);
    const char *host = NULL;
#if defined(__unix__) || defined(__APPLE__)
    Dl_info module;
    if (dladdr((const void *)nmo_context_create, &module))
        host = module.dli_fname;
#elif defined(_WIN32)
    char path[MAX_PATH];
    HMODULE module;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)nmo_context_create, &module)) {
        DWORD n = GetModuleFileNameA(module, path, MAX_PATH);
        if (n && n < MAX_PATH)
            host = path;
    }
#endif
    char binary[65];
    if (!host || nmf_file_sha256(host, binary) != NMO_OK)
        goto done;
    nmf_effect_bounds_t b = nmf_program_effect_bounds(program);
    printf("%s %s %s %s %" PRIu64 " %" PRIu64 "\n", hash, rules, structure, binary,
           b.effects, b.failures);
    for (size_t i = 1; i < loaded.count; ++i) {
        const nmf_source_unit_t *unit = &loaded.units[i];
        if (unit->library)
            continue;
        printf("dependency %s ", unit->sha);
        for (const unsigned char *p = (const unsigned char *)unit->path; *p; ++p)
            printf("%02x", *p);
        putchar('\n');
    }
    for (const nmf_static_fact_t *f = nmf_program_facts(program); f; f = f->next) {
        printf("%zu %zu %d %zu %zu %zu %zu %u %u %u %08x%08x %08x%08x %d %d %d %s",
               f->id, f->owner, f->kind, f->slot, f->storage, f->from, f->to, f->needs,
               (unsigned)f->readable, (unsigned)f->writable, f->type.d1, f->type.d2,
               f->operation.d1, f->operation.d2, f->swapped, f->current_delay, f->initial_delay,
               f->catalog_sha256 ? f->catalog_sha256 : "-");
        signature(f->requested);
        signature(f->selected);
        printf(" %u %u %u %u %u %u\n", f->file_id, f->class_id, f->format,
               (unsigned)f->bound, (unsigned)f->overridden, (unsigned)f->added);
    }
    if (graph && !host_observations(ctx, program, graph))
        goto done;
    result = ferror(stdout) ? 1 : 0;
    if (!result && nmf_file_sources_recheck(fs, &loaded, file, d) != NMF_OK)
        result = 1;
done:
    for (size_t i = 0; i < NMF_SOURCE_LIMIT; ++i)
        free(virtual_paths[i]);
    free(entry_path);
    nmf_sources_dispose(&loaded);
    nmf_program_destroy(program);
    nmf_free(text);
    return result;
}

int main(int argc, const char **argv)
{
    if (argc != 4 && argc != 5 && argc != 7) {
        fprintf(stderr, "usage: nmf_evidence_probe LIBRARY DATA SOURCE [PROFILE [--observe GRAPH]]\n");
        return 2;
    }
    nmf_library_path_t *path = NULL;
    nmf_diagnostic_t d = {0};
    int result = 1;
    const char *profile = argc > 4 && strcmp(argv[4], "-") ? argv[4] : NULL;
    if (argc == 7 && strcmp(argv[5], "--observe"))
        return 2;
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(argv[2], profile);
    if (ctx && nmf_library_path_create(argv + 1, 1, &path, &d) == NMF_OK)
        result = inspect(ctx, argv[3], nmf_library_path_libraries(path), &d, argc == 7 ? argv[6] : NULL);
    if (ctx)
        nmo_context_release(ctx);
    if (result)
        fprintf(stderr, "E_FLOW_EVIDENCE: %s\n", d.detail ? d.detail : "host identity unavailable");
    nmf_library_path_destroy(path);
    nmf_diagnostic_release(&d);
    return result;
}
