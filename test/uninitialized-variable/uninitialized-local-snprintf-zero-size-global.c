// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

static size_t never_set;
static size_t set_elsewhere;
size_t shared_size;

void allows(size_t size)
{
    set_elsewhere = size;
}

// A size read from a global of this file that nothing sets is the zero it starts with: snprintf
// writes nothing.
int measures_with_a_global_that_is_never_set(const char* user)
{
    char line[64];
    int length = snprintf(line, never_set, "user: %s", user);
    puts(line);
    return length;
}

// Next to it, a global that a function of this file sets, and one that other files may set,
// still count as a write.
int writes_with_a_global_that_is_set_elsewhere(const char* user)
{
    char line[64];
    if (set_elsewhere > sizeof(line))
        return 0;
    int length = snprintf(line, set_elsewhere, "user: %s", user);
    puts(line);
    return length;
}

int writes_with_a_global_of_the_program(const char* user)
{
    char line[64];
    if (shared_size > sizeof(line))
        return 0;
    int length = snprintf(line, shared_size, "user: %s", user);
    puts(line);
    return length;
}

// at line 18, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
