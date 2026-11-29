// SPDX-License-Identifier: Apache-2.0
// Callers of the callees in cross-tu-release-and-null-def.c (check_release_and_null_cross_tu):
// a callee defined in another file releases *pp and resets it, or only releases it (#278).
#include <stdlib.h>

extern void xtu_release_and_null(char** pp);
extern void xtu_release_only(char** pp);

// strict-diagnostic-count: false

void reset_twice(void)
{
    char* twice = malloc(8);
    xtu_release_and_null(&twice);
    xtu_release_and_null(&twice);
}

void reset_then_freed(void)
{
    char* freed = malloc(8);
    xtu_release_and_null(&freed);
    free(freed);
}

void reset_then_checked_use(void)
{
    char* checked = malloc(8);
    xtu_release_and_null(&checked);
    if (checked)
        checked[0] = 1;
}

void other_copy_freed(void)
{
    char* original = malloc(8);
    char* copy = original;
    xtu_release_and_null(&copy);
    free(original);
}

void not_reset_then_freed(void)
{
    char* kept = malloc(8);
    xtu_release_only(&kept);
    free(kept);
}
