// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

// A function that gives its size to snprintf writes nothing when it is given zero: the buffer
// of a caller that gives zero, as a constant, through a second function, or where a comparison
// leaves it at zero, is reported as never initialized.
static int formats_user(char* out, size_t size, const char* user)
{
    return snprintf(out, size, "user: %s", user);
}

static int formats_user_again(char* out, size_t size, const char* user)
{
    return formats_user(out, size, user);
}

int measures_through_a_function(const char* user)
{
    char line[64];
    int length = formats_user(line, 0, user);
    puts(line);
    return length;
}

int measures_through_two_functions(const char* user)
{
    char line[64];
    int length = formats_user_again(line, 0, user);
    puts(line);
    return length;
}

int measures_where_the_size_given_is_zero(const char* user, size_t size)
{
    if (size != 0)
        return 0;
    char line[64];
    int length = formats_user(line, size, user);
    puts(line);
    return length;
}

// A function that only lowers the size it was given still gives zero for zero.
static int formats_user_within(char* out, size_t size, const char* user)
{
    if (size > 64)
        size = 64;
    return snprintf(out, size, "user: %s", user);
}

int measures_through_a_function_that_lowers_its_size(const char* user)
{
    char line[64];
    int length = formats_user_within(line, 0, user);
    puts(line);
    return length;
}

// Next to them, a caller that gives a positive size, or one that only may be zero, gets a write.
int writes_through_a_function(const char* user)
{
    char line[64];
    int length = formats_user(line, sizeof(line), user);
    puts(line);
    return length;
}

int writes_through_two_functions(const char* user)
{
    char line[64];
    int length = formats_user_again(line, sizeof(line), user);
    puts(line);
    return length;
}

int writes_where_the_size_given_may_be_positive(const char* user, size_t size)
{
    char line[64];
    if (size > sizeof(line))
        return 0;
    int length = formats_user(line, size, user);
    puts(line);
    return length;
}

// A function that changes the size it was given before the call may write with zero too.
static int formats_user_in_full(char* out, size_t size, const char* user)
{
    if (size == 0)
        size = 64;
    return snprintf(out, size, "user: %s", user);
}

int writes_through_a_function_that_sets_its_size(const char* user)
{
    char line[64];
    int length = formats_user_in_full(line, 0, user);
    puts(line);
    return length;
}

int writes_through_a_function_that_lowers_its_size(const char* user)
{
    char line[64];
    int length = formats_user_within(line, 128, user);
    puts(line);
    return length;
}

// A function that adds to the size it was given writes with zero too.
static int formats_user_and_more(char* out, size_t size, const char* user)
{
    return snprintf(out, size + 1, "user: %s", user);
}

int writes_through_a_function_that_adds_to_its_size(const char* user)
{
    char line[64];
    int length = formats_user_and_more(line, 0, user);
    puts(line);
    return length;
}

// at line 20, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function

// at line 28, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function

// at line 38, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function

// at line 54, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
