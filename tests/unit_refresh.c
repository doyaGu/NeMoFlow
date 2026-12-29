/* Keep the link plan alive while the test edits a transitive dependency.
 * One newline requests a rebuild. Never build the old plan on an error. */
#include "nmf/unit.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

int main(int argc, char **argv)
{
    if (argc != 4)
        return 2;
    nmf_unit_plan_t *plan = NULL;
    const char *libraries[] = {argv[2]};
    while (getchar() != EOF) {
        nmf_diagnostic_t d = {0};
        uintptr_t prior = (uintptr_t)plan;
        nmf_status_t status = nmf_units_refresh(argv[1], NULL, libraries, 1, &plan, &d);
        if (status == NMF_OK)
            status = nmf_unit_build(plan, getenv("NMO_DATA_DIR"), argv[3], &d);
        if (status == NMF_OK)
            printf("%s %s\n", prior == (uintptr_t)plan ? "reuse" : "reload", nmf_unit_effect_key(plan));
        else
            printf("error %s\n", d.detail ? d.detail : "no detail");
        fflush(stdout);
        nmf_diagnostic_release(&d);
    }
    nmf_unit_plan_destroy(plan);
    return 0;
}
