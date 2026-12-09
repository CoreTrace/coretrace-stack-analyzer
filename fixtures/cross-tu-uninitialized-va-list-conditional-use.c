// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// Read by check_uninitialized_va_list_conditional_copy_cross_tu in run_test.py, with
// cross-tu-uninitialized-va-list-conditional-def.c: the va_arg after a copy that a path skips
// is reported, and the one after a copy made on every path, also on each branch of a test, is
// not. A copy through a pointer that the function stores in the structure first goes to that
// va_list, not to the one that the structure held.

struct holder
{
    va_list* target;
};

void maybe_copies_held(struct holder* holder, va_list from, int copy);
void always_copies_held(struct holder* holder, va_list from);
void maybe_copies_into(va_list* into, va_list from, int copy);
void always_copies_into(va_list* into, va_list from);
void maybe_calls_copier(va_list* into, va_list from, int copy);
void always_calls_copier(va_list* into, va_list from);
void maybe_calls_held_copier(struct holder* holder, va_list from, int copy);
void always_calls_held_copier(struct holder* holder, va_list from);
void both_copies_held(struct holder* holder, va_list first, va_list second, int select);
void both_copies_into(va_list* into, va_list first, va_list second, int select);
void copies_into_new_target(struct holder* holder, va_list* fresh, va_list from);

int reads_maybe_held(int copy, ...)
{
    va_list arguments;
    va_list destination;
    struct holder holder = {&destination};
    va_start(arguments, copy);
    maybe_copies_held(&holder, arguments, copy);
    int value = va_arg(destination, int);
    va_end(arguments);
    return value;
}

int reads_always_held(int copy, ...)
{
    va_list arguments;
    va_list destination;
    struct holder holder = {&destination};
    va_start(arguments, copy);
    always_copies_held(&holder, arguments);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(arguments);
    return value;
}

int reads_maybe_into(int copy, ...)
{
    va_list arguments;
    va_list destination;
    va_start(arguments, copy);
    maybe_copies_into(&destination, arguments, copy);
    int value = va_arg(destination, int);
    va_end(arguments);
    return value;
}

int reads_always_into(int copy, ...)
{
    va_list arguments;
    va_list destination;
    va_start(arguments, copy);
    always_copies_into(&destination, arguments);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(arguments);
    return value;
}

int reads_maybe_through_call(int copy, ...)
{
    va_list arguments;
    va_list destination;
    va_start(arguments, copy);
    maybe_calls_copier(&destination, arguments, copy);
    int value = va_arg(destination, int);
    va_end(arguments);
    return value;
}

int reads_always_through_call(int copy, ...)
{
    va_list arguments;
    va_list destination;
    va_start(arguments, copy);
    always_calls_copier(&destination, arguments);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(arguments);
    return value;
}

int reads_maybe_held_through_call(int copy, ...)
{
    va_list arguments;
    va_list destination;
    struct holder holder = {&destination};
    va_start(arguments, copy);
    maybe_calls_held_copier(&holder, arguments, copy);
    int value = va_arg(destination, int);
    va_end(arguments);
    return value;
}

int reads_always_held_through_call(int copy, ...)
{
    va_list arguments;
    va_list destination;
    struct holder holder = {&destination};
    va_start(arguments, copy);
    always_calls_held_copier(&holder, arguments);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(arguments);
    return value;
}

int reads_both_held(int select, ...)
{
    va_list arguments;
    va_list again;
    va_list destination;
    struct holder holder = {&destination};
    va_start(arguments, select);
    va_copy(again, arguments);
    both_copies_held(&holder, arguments, again, select);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(again);
    va_end(arguments);
    return value;
}

int reads_both_into(int select, ...)
{
    va_list arguments;
    va_list again;
    va_list destination;
    va_start(arguments, select);
    va_copy(again, arguments);
    both_copies_into(&destination, arguments, again, select);
    int value = va_arg(destination, int);
    va_end(destination);
    va_end(again);
    va_end(arguments);
    return value;
}

int reads_old_target(int copy, ...)
{
    va_list arguments;
    va_list untouched;
    va_list fresh;
    struct holder holder = {&untouched};
    va_start(arguments, copy);
    copies_into_new_target(&holder, &fresh, arguments);
    int value = va_arg(untouched, int);
    va_end(fresh);
    va_end(arguments);
    return value;
}

int reads_new_target(int copy, ...)
{
    va_list arguments;
    va_list untouched;
    va_list fresh;
    struct holder holder = {&untouched};
    va_start(arguments, copy);
    va_copy(untouched, arguments);
    copies_into_new_target(&holder, &fresh, arguments);
    int value = va_arg(fresh, int);
    va_end(fresh);
    va_end(untouched);
    va_end(arguments);
    return value;
}
