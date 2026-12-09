// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// Read by check_uninitialized_va_list_target_set_by_call_cross_tu in run_test.py, with
// cross-tu-uninitialized-va-list-target-set-by-call-def.c: after a call to a function of that
// file that stores another pointer in the structure, the va_arg that reads the va_list stored
// there before is reported, and the one that reads the new one is not.

struct holder
{
    va_list* target;
};

void set_target(struct holder* holder, va_list* fresh);
void copies_into_target(struct holder* holder, va_list from);

int reads_old_target(int last, ...)
{
    va_list source;
    va_list untouched;
    va_list fresh;
    struct holder holder = {&untouched};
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
    struct holder holder = {&untouched};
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

// at line 26, column 17
// [ !!Warn ] potential read of uninitialized local variable 'untouched'
// ↳ this load may execute before any definite initialization on all control-flow paths
