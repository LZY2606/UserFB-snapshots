/*
 * tests/deblock_ref.c — standalone compile unit for the independent
 * deblocking reference.  The reference implementation lives in
 * deblock_ref.h as static functions so the fixed task_support/run.sh
 * target build, which compiles only tests/deblock_contract.c, pulls the
 * same module into the test binary.  This translation unit exists so the
 * reference module can be compile-checked on its own:
 *
 *   cc -std=c99 -Wall -Wextra -Itests -c tests/deblock_ref.c -o /tmp/deblock_ref.o
 */
#include "deblock_ref.h"

/* Anchor the header-only entry point and the standard tables so the
 * standalone object keeps a concrete reference to the module. */
int deblock_ref_module_anchor(void) {
    volatile void *keep_run = (void *)deblock_ref_run;
    (void)keep_run;
    return (int)sizeof(ref_alpha) + (int)sizeof(ref_beta) +
           (int)sizeof(ref_tc0) + (int)sizeof(ref_qp_c) +
           (int)(sizeof(ref_grid_t) + sizeof(ref_mb_t));
}
