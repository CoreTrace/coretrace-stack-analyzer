// SPDX-License-Identifier: Apache-2.0
#include <limits.h>
#include <stdio.h>

// POSIX has snprintf fail when its size is over INT_MAX, and does not say what it writes then:
// the call counts as a write of its destination, of no known byte.
static void formats_within_oversized(char* out, const char* who)
{
    snprintf(out, (size_t)INT_MAX + 1, "hello %s", who);
}

char first_of_greeting(const char* who)
{
    char text[64];
    formats_within_oversized(text, who);
    return text[0];
}

// at line 16, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths
