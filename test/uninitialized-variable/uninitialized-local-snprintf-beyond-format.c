// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <unistd.h>

// Beyond what its format always writes, snprintf may leave its destination as it was.
char reads_after_text(const char* name)
{
    char text[16];
    snprintf(text, sizeof(text), "%s", name);
    return text[1];
}

char reads_after_literal_argument(void)
{
    char text[16];
    snprintf(text, sizeof(text), "%s", "ab");
    return text[3];
}

// Under a precision of zero, a value of zero prints no digit.
char reads_after_no_digit(int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%.0d", value);
    return digits[1];
}

// Under a precision of zero, a %f may print "0" alone.
char reads_after_short_number(double value)
{
    char text[32];
    snprintf(text, sizeof(text), "%.0f", value);
    return text[2];
}

char reads_after_unknown_width(int width, int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%*d", width, value);
    return digits[2];
}

void sends_too_much(int fd)
{
    char reply[16];
    snprintf(reply, sizeof(reply), "OK\n");
    write(fd, reply, 5);
}

// Without the alternative form, an octal zero under a precision of zero prints no digit.
char reads_after_no_octal_digit(unsigned value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%.0o", value);
    return digits[1];
}

// at line 10, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 17, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 25, column 12
// [ !!Warn ] potential read of uninitialized local variable 'digits'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 33, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 40, column 12
// [ !!Warn ] potential read of uninitialized local variable 'digits'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 47, column 5
// [ !!Warn ] potential information leak: local variable 'reply' may expose uninitialized bytes through external sink 'write'
// ↳ transmitted range is not fully initialized on all control-flow paths

// at line 55, column 12
// [ !!Warn ] potential read of uninitialized local variable 'digits'
// ↳ this load may execute before any definite initialization on all control-flow paths
