// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// Read by check_uninitialized_va_list_target_set_by_call in run_test.py: a function that copies
// through the pointer that a structure holds writes the va_list that this pointer designates when
// it is called. After a call that stores another pointer in the structure, the va_arg that reads
// the va_list stored there before is reported, and the one that reads the new one is not. A call
// that writes another field of the structure leaves the pointer as it was.

struct holder
{
    va_list* target;
    int flags;
};

void set_target(struct holder* holder, va_list* fresh)
{
    holder->target = fresh;
}

void set_flags(struct holder* holder, int flags)
{
    holder->flags = flags;
}

void copies_into_target(struct holder* holder, va_list from)
{
    va_copy(*holder->target, from);
}

int reads_old_target(int last, ...)
{
    va_list source;
    va_list untouched;
    va_list fresh;
    struct holder holder = {&untouched, 0};
    va_start(source, last);
    set_target(&holder, &fresh);
    copies_into_target(&holder, source);
    int value = va_arg(untouched, int);
    va_end(fresh);
    va_end(source);
    return value;
}

int reads_new_target(int last, ...)
{
    va_list source;
    va_list untouched;
    va_list fresh;
    struct holder holder = {&untouched, 0};
    va_start(source, last);
    va_copy(untouched, source);
    set_target(&holder, &fresh);
    copies_into_target(&holder, source);
    int value = va_arg(fresh, int);
    va_end(fresh);
    va_end(untouched);
    va_end(source);
    return value;
}

int reads_target_after_flags(int last, ...)
{
    va_list source;
    va_list destination;
    struct holder holder = {&destination, 0};
    va_start(source, last);
    set_flags(&holder, 1);
    copies_into_target(&holder, source);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(source);
    return value;
}

// at line 40, column 17
// [ !!Warn ] potential read of uninitialized local variable 'untouched'
// ↳ this load may execute before any definite initialization on all control-flow paths
