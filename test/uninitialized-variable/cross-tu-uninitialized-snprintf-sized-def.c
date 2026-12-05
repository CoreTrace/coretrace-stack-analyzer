// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

// Gives its size to snprintf: it writes @out unless that size is zero. Its summary keeps that
// for the callers of cross-tu-uninitialized-snprintf-sized-use.c.
int formats_user_cross_tu(char* out, size_t size, const char* user)
{
    return snprintf(out, size, "user: %s", user);
}
