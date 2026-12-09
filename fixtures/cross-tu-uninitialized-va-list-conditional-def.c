// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// The functions that copy a va_list into the one of their caller, for
// cross-tu-uninitialized-va-list-conditional-use.c: on one path, on every path to the return,
// or on each branch of a test, directly, through a pointer that a structure holds, or through
// a call, and through a pointer that the function stores in the structure first.

struct holder
{
    va_list* target;
};

void maybe_copies_held(struct holder* holder, va_list from, int copy)
{
    if (copy)
        va_copy(*holder->target, from);
}

void always_copies_held(struct holder* holder, va_list from)
{
    va_copy(*holder->target, from);
}

void maybe_copies_into(va_list* into, va_list from, int copy)
{
    if (copy)
        va_copy(*into, from);
}

void always_copies_into(va_list* into, va_list from)
{
    va_copy(*into, from);
}

void maybe_calls_copier(va_list* into, va_list from, int copy)
{
    if (copy)
        always_copies_into(into, from);
}

void always_calls_copier(va_list* into, va_list from)
{
    always_copies_into(into, from);
}

void maybe_calls_held_copier(struct holder* holder, va_list from, int copy)
{
    if (copy)
        always_copies_held(holder, from);
}

void always_calls_held_copier(struct holder* holder, va_list from)
{
    always_copies_held(holder, from);
}

void both_copies_held(struct holder* holder, va_list first, va_list second, int select)
{
    if (select)
        va_copy(*holder->target, first);
    else
        va_copy(*holder->target, second);
}

void both_copies_into(va_list* into, va_list first, va_list second, int select)
{
    if (select)
        va_copy(*into, first);
    else
        va_copy(*into, second);
}

void copies_into_new_target(struct holder* holder, va_list* fresh, va_list from)
{
    holder->target = fresh;
    va_copy(*holder->target, from);
}
