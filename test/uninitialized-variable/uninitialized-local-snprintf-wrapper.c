// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

// A function that passes its parameter to snprintf writes through it.
static void formats_greeting(char* out, unsigned long size, const char* who)
{
    snprintf(out, size, "hello %s", who);
}

void greets(const char* who)
{
    char text[64];
    formats_greeting(text, sizeof(text), who);
    puts(text);
}

// not contains: local variable 'text' is never initialized
