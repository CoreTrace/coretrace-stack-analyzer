// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

// A size that is not a constant may be zero: the call still counts as a write.
void logs_user_within(const char* user, unsigned long size)
{
    char line[64];
    if (size > sizeof(line))
        size = sizeof(line);
    snprintf(line, size, "user: %s", user);
    puts(line);
}

// not contains: local variable 'line' is never initialized
