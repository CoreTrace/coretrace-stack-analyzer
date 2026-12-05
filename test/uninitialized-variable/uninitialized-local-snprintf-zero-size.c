// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

// With a size of zero, snprintf only measures the text: it writes nothing.
int measures_user(const char* user)
{
    char line[64];
    int length = snprintf(line, 0, "user: %s", user);
    puts(line);
    return length;
}

// at line 7, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
