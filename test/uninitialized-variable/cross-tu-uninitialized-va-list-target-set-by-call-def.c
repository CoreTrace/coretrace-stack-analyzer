// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// The functions that store a pointer in a structure and copy a va_list through it, for
// cross-tu-uninitialized-va-list-target-set-by-call-use.c.

struct holder
{
    va_list* target;
};

void set_target(struct holder* holder, va_list* fresh)
{
    holder->target = fresh;
}

void copies_into_target(struct holder* holder, va_list from)
{
    va_copy(*holder->target, from);
}
