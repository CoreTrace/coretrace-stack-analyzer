// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

// A size read from a local that was last given zero is zero: snprintf writes nothing, as with a
// constant of zero.
int measures_with_a_local_of_zero(const char* user)
{
    size_t size = 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int measures_after_the_size_was_set_to_zero(const char* user, size_t size)
{
    char line[64];
    size = 0;
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

// Next to them, a local that holds another size, from its only store, from the one that
// replaced a zero, or after a store of zero to its first byte alone, still counts as a write.
int writes_with_a_local_of_its_size(const char* user)
{
    char line[64];
    size_t size = sizeof(line);
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_after_zero_was_replaced(const char* user, size_t size)
{
    char line[64];
    size = 0;
    size = sizeof(line);
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_after_a_partial_store(void)
{
    size_t size = 256;
    *(unsigned char*)&size = 0;
    char line[256];
    int length = snprintf(line, size, "%s", "OK");
    puts(line);
    return length;
}

// at line 10, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function

// at line 18, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
