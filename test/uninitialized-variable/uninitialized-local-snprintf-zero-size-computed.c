// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

// A size that is computed is zero when its computation gives zero whatever its operands:
// snprintf writes nothing, as with a constant of zero.
int measures_with_a_difference_of_zero(const char* user, size_t size)
{
    char line[64];
    int length = snprintf(line, size - size, "user: %s", user);
    puts(line);
    return length;
}

// Next to it, a computation that gives one, and one that gives the room left in the buffer,
// still count as a write.
int writes_with_a_difference_of_one(const char* user, size_t size)
{
    char line[64];
    int length = snprintf(line, size + 1 - size, "user: %s", user);
    puts(line);
    return length;
}

int writes_within_the_room_left(const char* user, size_t used)
{
    char line[64];
    if (used >= sizeof(line))
        return 0;
    int length = snprintf(line, sizeof(line) - used, "user: %s", user);
    puts(line);
    return length;
}

// at line 9, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
