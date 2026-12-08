// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

// On the path where the result of snprintf was found to be zero or more, the call succeeded: it
// wrote what its format prints at least, the conversions that may make a call fail included,
// and as many characters as its result is known to be, within the size.
char third_character_of_number(double value)
{
    char text[32];
    int length = snprintf(text, sizeof(text), "%f", value);
    if (length < 0)
        return 0;
    return text[2];
}

char terminator_after_padding(const char* name)
{
    char text[16];
    if (snprintf(text, sizeof(text), "%8s", name) < 0)
        return 0;
    return text[8];
}

char second_character_of_prefix(const char* name)
{
    char text[16];
    int length = 0;
    length = snprintf(text, sizeof(text), "id:%s", name);
    if (0 <= length)
        return text[1];
    return 0;
}

char within_the_result(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%s", name);
    if (length > 2)
        return text[3];
    return 0;
}

char within_the_size(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%4s", name);
    if ((size_t)length >= sizeof(text))
        return 0;
    return text[4];
}

char checked_after_another_statement(const char* name)
{
    char text[16];
    int length = snprintf(text, sizeof(text), "%4s", name);
    int shown = puts(name);
    if (length < 0 || shown < 0)
        return 0;
    return text[4];
}

char each_by_its_own_call(const char* name)
{
    char wide[16];
    char narrow[16];
    if (snprintf(wide, sizeof(wide), "%8s", name) < 0)
        return 0;
    if (snprintf(narrow, sizeof(narrow), "%4s", name) < 0)
        return 0;
    return wide[8] + narrow[4];
}

// not contains: potential read of uninitialized local variable
