// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// Fills the va_list of its caller.
void copies_list_cross_tu(va_list* to, va_list from)
{
    va_copy(*to, from);
}

// Leaves the va_list of its caller as it was.
void ignores_list_cross_tu(va_list* to, va_list from)
{
    (void)to;
    (void)from;
}
