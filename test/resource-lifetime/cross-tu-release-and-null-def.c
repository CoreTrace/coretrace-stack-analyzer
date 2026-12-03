// SPDX-License-Identifier: Apache-2.0
// Callees for cross-tu-release-and-null-use.c (check_release_and_null_cross_tu).
#include <stdlib.h>

// strict-diagnostic-count: false

void xtu_release_and_null(char** pp)
{
    free(*pp);
    *pp = NULL;
}

void xtu_release_only(char** pp)
{
    free(*pp);
}
