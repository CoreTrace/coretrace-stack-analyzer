// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>

// What a check of the result of snprintf does not prove: the bytes read where the call failed,
// after a check that goes on, where the result is only greater as an unsigned number, beyond
// what the format prints at least or what the result is known to be, after the check of
// another result, after the result was handed to a function that may change it, and in a
// buffer that another call wrote, or beyond what its own call did.
void adjust(int* length);

char reads_where_it_failed(wint_t character)
{
    char text[8];
    int length = snprintf(text, sizeof(text), "AB%lc", character);
    if (length < 0)
        return text[1];
    return 0;
}

char reads_after_a_check_that_goes_on(wint_t character)
{
    char text[8];
    int length = snprintf(text, sizeof(text), "AB%lc", character);
    if (length < 0)
        puts("not formatted");
    return text[1];
}

char reads_where_it_is_greater_as_unsigned(wint_t character)
{
    char text[8];
    int length = snprintf(text, sizeof(text), "AB%lc", character);
    if ((size_t)length > 1)
        return text[1];
    return 0;
}

char reads_beyond_an_empty_string(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%s", name);
    if (length < 0)
        return 0;
    return text[1];
}

char reads_beyond_the_result(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%s", name);
    if (length > 2)
        return text[4];
    return 0;
}

char reads_after_the_result_of_another_call(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%8s", name);
    length = puts(name);
    if (length < 0)
        return 0;
    return text[8];
}

char reads_after_the_result_was_handed_over(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%8s", name);
    adjust(&length);
    if (length < 0)
        return 0;
    return text[8];
}

char reads_the_buffer_of_another_call(const char* name)
{
    char first[16];
    char second[16];
    int length = snprintf(first, sizeof(first), "%8s", name);
    snprintf(second, sizeof(second), "%8s", name);
    if (length < 0)
        return 0;
    return second[8];
}

char reads_the_buffer_of_an_earlier_call(const char* name)
{
    char first[16];
    char second[16];
    int length = snprintf(first, sizeof(first), "%8s", name);
    length = snprintf(second, sizeof(second), "%8s", name);
    if (length < 0)
        return 0;
    return first[8];
}

char reads_beyond_what_its_own_call_wrote(const char* name)
{
    char wide[16];
    char narrow[16];
    if (snprintf(wide, sizeof(wide), "%8s", name) < 0)
        return 0;
    if (snprintf(narrow, sizeof(narrow), "%4s", name) < 0)
        return 0;
    return narrow[8];
}

// at line 18, column 16
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 28, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 36, column 16
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 46, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 54, column 16
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 65, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 75, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 86, column 12
// [ !!Warn ] potential read of uninitialized local variable 'second'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 97, column 12
// [ !!Warn ] potential read of uninitialized local variable 'first'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 108, column 12
// [ !!Warn ] potential read of uninitialized local variable 'narrow'
// ↳ this load may execute before any definite initialization on all control-flow paths
