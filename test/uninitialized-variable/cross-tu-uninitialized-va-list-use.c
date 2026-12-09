// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

extern void copies_list_cross_tu(va_list* to, va_list from);
extern void ignores_list_cross_tu(va_list* to, va_list from);

// Analyzed with cross-tu-uninitialized-va-list-def.c, whose first function copies a va_list
// into the one it is given.
int first_of_copy_cross_tu(int count, ...)
{
    va_list arguments;
    va_list copy;
    va_start(arguments, count);
    copies_list_cross_tu(&copy, arguments);
    int first = va_arg(copy, int);
    va_end(copy);
    va_end(arguments);
    return first;
}

// The second function writes nothing: with its file, the va_arg that reads the va_list is
// reported. Alone, this file presumes that a function given the address of a local variable
// writes it.
int first_of_nothing_cross_tu(int count, ...)
{
    va_list arguments;
    va_list copy;
    va_start(arguments, count);
    ignores_list_cross_tu(&copy, arguments);
    int first = va_arg(copy, int);
    va_end(arguments);
    return first;
}

// not contains: potential read of uninitialized local variable
// not contains: is never initialized
