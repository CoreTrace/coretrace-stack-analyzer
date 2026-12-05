// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

// A size that is a variable is zero when the comparisons on every path to the call leave it
// at zero, one alone or two together: snprintf then writes nothing, as with a constant of zero.
int measures_where_size_is_zero(const char* user, size_t size)
{
    if (size != 0)
        return 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int measures_where_two_comparisons_leave_zero(const char* user, int size)
{
    if (size < 0)
        return 0;
    if (size > 0)
        return 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

// Next to them, a size that is positive, that only may be zero, that was changed after the
// comparison or raised by it, of which the comparison read the first byte alone, or that two
// comparisons leave at one, still counts as a write.
int writes_where_size_is_positive(const char* user, size_t size)
{
    if (size == 0 || size > 64)
        return 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_after_a_check_that_goes_on(const char* user, size_t size)
{
    char line[64];
    if (size > sizeof(line))
        return 0;
    if (size != 0)
        puts("has room");
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_after_the_size_was_changed(const char* user, size_t size)
{
    char line[64];
    if (size != 0)
        return 0;
    size = sizeof(line);
    if (user[0] == '\0')
        return 0;
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_where_a_byte_of_the_size_is_zero(const char* user, size_t size)
{
    char line[512];
    if (size > sizeof(line))
        return 0;
    if (*(unsigned char*)&size != 0)
        return 0;
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_where_two_comparisons_leave_one(const char* user, int size)
{
    if (size < 1)
        return 0;
    if (size > 1)
        return 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

int writes_where_the_size_was_raised_after_it_was_read(const char* user, size_t size)
{
    if (size++ != 0)
        return 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}

// at line 11, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function

// at line 23, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
