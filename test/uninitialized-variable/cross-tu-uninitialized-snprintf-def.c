// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

void formats_greeting_cross_tu(char* out, unsigned long size, const char* who)
{
    snprintf(out, size, "hello %s", who);
}

// With a size of zero, snprintf only measures the text: this one writes nothing through @out.
int measures_greeting_cross_tu(char* out, const char* who)
{
    return snprintf(out, 0, "hello %s", who);
}
