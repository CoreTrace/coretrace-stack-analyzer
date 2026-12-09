// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

// Read by check_uninitialized_va_list_conditional_copy in run_test.py: a va_copy that a path
// to the return skips leaves the caller's va_list without a value there, and the va_arg that
// reads it is reported; one made on every path to the return, also one on each branch of a test,
// initializes it. A copy through the pointer that a structure holds goes to the va_list that it
// designates when the copy is made, after the function stored another one there too.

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

// at line 88, column 17
// [ !!Warn ] potential read of uninitialized local variable 'destination'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 112, column 17
// [ !!Warn ] potential read of uninitialized local variable 'destination'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 135, column 17
// [ !!Warn ] potential read of uninitialized local variable 'destination'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 159, column 17
// [ !!Warn ] potential read of uninitialized local variable 'destination'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 216, column 17
// [ !!Warn ] potential read of uninitialized local variable 'untouched'
// ↳ this load may execute before any definite initialization on all control-flow paths
