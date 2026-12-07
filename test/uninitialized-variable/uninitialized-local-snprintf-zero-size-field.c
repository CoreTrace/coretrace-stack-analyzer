// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

struct request
{
    size_t size;
    const char* user;
};

// A size read from a field that was last written with zero is zero: snprintf writes nothing, as
// with a constant of zero.
int measures_with_a_field_of_zero(const char* user)
{
    struct request request = {0};
    request.user = user;
    char line[64];
    int length = snprintf(line, request.size, "user: %s", request.user);
    puts(line);
    return length;
}

int measures_after_a_field_was_set_to_zero(const char* user, size_t size)
{
    struct request request = {size, user};
    request.size = 0;
    char line[64];
    int length = snprintf(line, request.size, "user: %s", request.user);
    puts(line);
    return length;
}

// Next to them, a field that holds another size, one that a parameter was stored to, and one
// that a single branch sets, still count as a write.
int writes_with_a_field_of_its_size(const char* user)
{
    char line[64];
    struct request request = {sizeof(line), user};
    int length = snprintf(line, request.size, "user: %s", request.user);
    puts(line);
    return length;
}

int writes_with_a_field_that_was_given(const char* user, size_t size)
{
    char line[64];
    struct request request = {0};
    request.size = size;
    request.user = user;
    if (request.size > sizeof(line))
        return 0;
    int length = snprintf(line, request.size, "user: %s", request.user);
    puts(line);
    return length;
}

int writes_where_one_branch_sets_the_field(const char* user)
{
    char line[64];
    struct request request = {0};
    request.user = user;
    if (user[0] != '\0')
        request.size = sizeof(line);
    int length = snprintf(line, request.size, "user: %s", request.user);
    puts(line);
    return length;
}

// at line 17, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function

// at line 27, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
