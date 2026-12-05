// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

// With a size from 1 to INT_MAX, snprintf writes at least the first byte of its destination: a
// character or the terminator.
char first_digit(int value)
{
    char digits[16];
    snprintf(digits, sizeof(digits), "%d", value);
    return digits[0];
}

// not contains: potential read of uninitialized local variable 'digits'
// not contains: local variable 'digits' is never initialized
