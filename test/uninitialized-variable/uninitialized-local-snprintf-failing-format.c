// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <wchar.h>

// A call that fails may write the terminator alone, whatever its format begins with: the C
// library of macOS does so when a wide character cannot be encoded and when a width is over
// INT_MAX, musl in the second case.
char reads_after_wide_character(wint_t character)
{
    char text[8];
    snprintf(text, sizeof(text), "AB%lc", character);
    return text[1];
}

char reads_after_wide_string(const wchar_t* name)
{
    char text[8];
    snprintf(text, sizeof(text), "AB%ls", name);
    return text[1];
}

char reads_after_oversized_width(int value)
{
    char text[8];
    snprintf(text, sizeof(text), "AB%2147483648d", value);
    return text[1];
}

// at line 12, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 19, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 26, column 12
// [ !!Warn ] potential read of uninitialized local variable 'text'
// ↳ this load may execute before any definite initialization on all control-flow paths
