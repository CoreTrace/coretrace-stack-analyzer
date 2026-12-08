// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <unistd.h>

// snprintf always writes the plain characters of its format, the least that each integer
// prints, a literal given to a %s, and the terminator.
char second_digit(int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%02d", value);
    return digits[1];
}

char digit_or_terminator(int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%d", value);
    return digits[1];
}

char third_digit_of_precision(int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%.3d", value);
    return digits[2];
}

char terminator_after_sign(int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%+d", value);
    return digits[2];
}

char terminator_after_percent(void)
{
    char text[8];
    snprintf(text, sizeof(text), "100%%");
    return text[4];
}

char terminator_after_character(char letter)
{
    char text[8];
    snprintf(text, sizeof(text), "%c", letter);
    return text[1];
}

char terminator_after_literal_argument(void)
{
    char text[16];
    snprintf(text, sizeof(text), "%s", "abc");
    return text[3];
}

void sends_reply(int fd)
{
    char reply[16];
    snprintf(reply, sizeof(reply), "OK\n");
    write(fd, reply, 3);
}

// The alternative form of an octal number always has a leading zero: one digit at least, under a
// precision of zero too.
char digit_or_terminator_of_alternate_octal(unsigned value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%#.0o", value);
    return digits[1];
}

// not contains: potential read of uninitialized local variable
// not contains: may expose uninitialized bytes
