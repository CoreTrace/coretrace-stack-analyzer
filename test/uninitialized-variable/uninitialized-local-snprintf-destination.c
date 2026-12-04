// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

// snprintf writes its destination.
void logs_user(const char* user)
{
    char line[64];
    snprintf(line, sizeof(line), "user: %s", user);
    puts(line);
}

// not contains: local variable 'line' is never initialized
