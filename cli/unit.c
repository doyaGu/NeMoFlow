/* Inspect, link or compile a module graph with explicit project and library roots. */
#include "nmf/unit.h"
#ifdef NMF_UNIT_NATIVE
#include "nmf/libnmo.h"
#endif
#include "nmf/export.h"
#include "output.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int generate(const char *data, const char *dir)
{
    nmf_library_set_t *set = NULL;
    nmf_diagnostic_t d = {0};
    if (nmf_export_generate_directory(data, &set, &d) != NMF_OK) {
        fprintf(stderr, "%s\n", d.detail ? d.detail : "library generation failed");
        nmf_diagnostic_release(&d);
        return 2;
    }
    bool ok = true;
    for (size_t i = 0; ok && i < nmf_library_set_count(set); ++i) {
        const nmf_library_text_t *unit = nmf_library_set_item(set, i);
        size_t size = strlen(dir) + strlen(unit->name) + sizeof "/.nmf";
        char *path = malloc(size);
        if (path)
            snprintf(path, size, "%s/%s.nmf", dir, unit->name);
        FILE *file = !path || strpbrk(unit->name, "/\\:") ? NULL : fopen(path, "wbx");
        ok = file && fwrite(unit->text, 1, unit->size, file) == unit->size;
        if (file && fclose(file))
            ok = false;
        if (!ok)
            fprintf(stderr, "Cannot create %s.nmf in %s (use an empty directory)\n", unit->name, dir);
        free(path);
    }
    nmf_library_set_destroy(set);
    return ok ? 0 : 2;
}

static void describe(const nmf_units_t *g)
{
    const nmf_unit_t *u;
    const nmf_unit_import_t *edge;
    const nmf_unit_resource_t *r;
    for (size_t i = 0; (u = nmf_units_at(g, i)); ++i)
        printf("%s %s %s\n", u->library ? "library" : "file", u->name, u->sha256);
    for (size_t i = 0; (edge = nmf_units_import(g, i)); ++i)
        printf("%s %s %s %s\n", edge->mount ? "mount" : "import", edge->from->name, edge->alias,
               nmf_units_resolve(g, edge->from, edge->alias)->name);
    for (size_t i = 0; (r = nmf_units_resource(g, i)); ++i)
        printf("resource %s %s %s\n", r->from->name, r->path, r->sha256);
}

int main(int argc, char **argv)
{
    plain_output();
    if (argc == 2 && !strcmp(argv[1], "--revision")) {
        puts(NMF_LANGUAGE_REVISION);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "generate"))
        return generate(argv[2], argv[3]);
    bool effects = argc >= 3 && !strcmp(argv[1], "effects");
    bool audit = argc >= 3 && !strcmp(argv[1], "audit");
    bool native_order = false;
    bool build = false;
#ifdef NMF_UNIT_NATIVE
    native_order = argc >= 3 && !strcmp(argv[1], "native-order");
    build = argc >= 3 && (!strcmp(argv[1], "compile") || !strcmp(argv[1], "check"));
#endif
    const char *output = NULL, *against = NULL;
    const char *file = argv[argc - 1];
    nmf_diagnostic_t d = {0};
    nmf_status_t status;
#ifdef NMF_UNIT_NATIVE
    if (argc == 3 && native_order) {
        char key[65];
        status = nmf_native_order_key(file, getenv("NMO_DATA_DIR"), key, &d);
        if (status == NMF_OK)
            puts(key);
    } else
#endif
    if (argc == 3 && !strcmp(argv[1], "format")) {
        char *text = NULL;
        size_t size = 0;
        status = nmf_unit_format(file, &text, &size, &d);
        if (status == NMF_OK)
            fwrite(text, 1, size, stdout);
        nmf_free(text);
    } else if (argc >= 3 && (effects || audit || native_order || build || !strcmp(argv[1], "load") || !strcmp(argv[1], "link")) && argc % 2) {
        const char *root = NULL, *libraries[64];
#ifdef NMF_UNIT_NATIVE
        const char *profile = NULL, *order = NULL;
#endif
        size_t count = 0;
        for (int i = 2; i < argc - 1; i += 2) {
            if (!root && !strcmp(argv[i], "--root"))
                root = argv[i + 1];
            else if ((build || effects) && !against && !strcmp(argv[i], "--against"))
                against = argv[i + 1];
#ifdef NMF_UNIT_NATIVE
            else if (build && !order && !strcmp(argv[i], "--native-order"))
                order = argv[i + 1];
            else if (build && nmf_package_path(file) && !profile && !strcmp(argv[i], "--profile"))
                profile = argv[i + 1];
#endif
            else if (build && !output && !strcmp(argv[i], "-o"))
                output = argv[i + 1];
            else if (count < 64 && !strcmp(argv[i], "--library"))
                libraries[count++] = argv[i + 1];
            else
                goto usage;
        }
        if (build && ((output != NULL) != (strcmp(argv[1], "compile") == 0)))
            goto usage;
#ifdef NMF_UNIT_NATIVE
        if (order && (against || nmf_package_path(file)))
            goto usage;
        if (nmf_package_path(file)) {
            if (!build || root || against)
                goto usage;
            status = nmf_package_build(file, getenv("NMO_DATA_DIR"), profile, libraries, count, output, &d);
        } else
#endif
        if (effects || audit || native_order || build || !strcmp(argv[1], "link")) {
            nmf_unit_plan_t *plan = NULL;
            status = nmf_units_link(file, root, libraries, count, &plan, &d);
#ifdef NMF_UNIT_NATIVE
            if (native_order && status == NMF_OK) {
                char key[65];
                status = nmf_unit_native_order_key(plan, getenv("NMO_DATA_DIR"), key, &d);
                if (status == NMF_OK)
                    puts(key);
            } else if (build && against && status == NMF_OK) {
                nmf_unit_plan_t *prior = NULL;
                status = nmf_units_link(against, root, libraries, count, &prior, &d);
                if (status == NMF_OK)
                    status = nmf_unit_build_against(prior, plan, getenv("NMO_DATA_DIR"), output, &d);
                nmf_unit_plan_destroy(prior);
            } else if (build && order && status == NMF_OK)
                status = nmf_unit_preserve_order(plan, getenv("NMO_DATA_DIR"), order, output, &d);
            else if (build && status == NMF_OK)
                status = nmf_unit_build(plan, getenv("NMO_DATA_DIR"), output, &d);
#endif
            if (effects && against && status == NMF_OK) {
                nmf_unit_plan_t *prior = NULL;
                status = nmf_units_link(against, root, libraries, count, &prior, &d);
                if (status == NMF_OK)
                    status = nmf_unit_check_effects(prior, plan, &d);
                nmf_unit_plan_destroy(prior);
            }
            if (effects && status == NMF_OK) {
                printf("effects-v1 %s\n", nmf_unit_effect_key(plan));
                const nmf_unit_effect_t *e;
                for (size_t i = 0; (e = nmf_unit_effect(plan, i)); ++i)
                    printf("%s#%s\t%s\t%s\t%s\t%s\t%s\t%s@%zu\t%s\n", e->module, e->definition,
                           e->instance, e->access, e->member, e->role, e->target, e->source, e->offset, e->contract);
            }
            if (audit && status == NMF_OK) {
                nmf_unit_audit_t *report = NULL;
#ifdef NMF_UNIT_NATIVE
                const char *data = getenv("NMO_DATA_DIR");
                status = (data && *data && count)
                             ? nmf_unit_audit_native(plan, data, &report, &d)
                             : nmf_unit_audit_plan(plan, &report, &d);
#else
                status = nmf_unit_audit_plan(plan, &report, &d);
#endif
                if (status == NMF_OK) {
                    printf("audit-v1 %zu\n", nmf_unit_audit_count(report));
                    const nmf_unit_audit_item_t *it;
                    for (size_t i = 0; (it = nmf_unit_audit_at(report, i)); ++i)
                        printf("%s\t%s\t%s:%zu:%zu\t%s\t%s\n", it->kind, it->verdict,
                               it->source, it->line, it->column, it->subject, it->detail);
                }
                nmf_unit_audit_destroy(report);
            }
            const nmf_instance_view_t *v;
            for (size_t i = 0; !build && !effects && !audit && !native_order && (v = nmf_unit_instance(plan, i)); ++i)
                printf("%s %s %s\n", v->script ? "script" : "object", v->module, v->name);
            nmf_unit_plan_destroy(plan);
        } else {
            nmf_units_t *g = NULL;
            status = nmf_units_load(file, root, libraries, count, &g, &d);
            if (status == NMF_OK)
                describe(g);
            nmf_units_destroy(g);
        }
    } else {
    usage:
        fprintf(stderr, "usage: nemoflow-unit format FILE | generate DATA_DIR LIBRARY_DIR | "
#ifdef NMF_UNIT_NATIVE
                        "native-order GRAPH | native-order [--root DIR] [--library DIR]... FILE | check|compile [--native-order KEY] [-o OUT] [--profile NAME] --library DIR PACKAGE.nmfp | (check [--against FILE]|compile [--against FILE] -o OUT|load|link|effects|audit) "
#else
                        "(load|link|effects|audit) "
#endif
                        "[--root DIR] [--library DIR]... FILE\n");
        return 1;
    }
    if (status != NMF_OK)
        fprintf(stderr, "%s:%zu:%zu: %s\n", d.path ? d.path : file, d.line, d.column,
                d.detail ? d.detail : "unit failed");
    nmf_diagnostic_release(&d);
    return status == NMF_OK ? 0 : 2;
}
