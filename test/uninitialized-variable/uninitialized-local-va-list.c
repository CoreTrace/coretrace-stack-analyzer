// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>
#include <stdio.h>

struct leading_list
{
    va_list arguments;
    int count;
};

struct inner_list
{
    int before;
    va_list arguments;
    int after;
};

// va_start initializes the va_list that va_arg, vsnprintf and va_end then read.
int sums(int count, ...)
{
    va_list arguments;
    va_start(arguments, count);
    int total = 0;
    for (int i = 0; i < count; ++i)
        total += va_arg(arguments, int);
    va_end(arguments);
    return total;
}

void logs(const char* format, ...)
{
    char line[64];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    puts(line);
}

// va_copy initializes its destination.
int sums_twice(int count, ...)
{
    va_list arguments;
    va_list again;
    va_start(arguments, count);
    va_copy(again, arguments);
    int total = va_arg(arguments, int) + va_arg(again, int);
    va_end(again);
    va_end(arguments);
    return total;
}

// va_start writes the va_list alone: the fields around it stay as they were.
int reads_past_leading_list(const char* format, ...)
{
    char line[64];
    struct leading_list context;
    va_start(context.arguments, format);
    vsnprintf(line, sizeof(line), format, context.arguments);
    va_end(context.arguments);
    puts(line);
    return context.count;
}

int reads_past_inner_list(const char* format, ...)
{
    char line[64];
    struct inner_list context;
    va_start(context.arguments, format);
    vsnprintf(line, sizeof(line), format, context.arguments);
    va_end(context.arguments);
    puts(line);
    return context.after;
}

// at line 62, column 20
// [ !!Warn ] potential read of uninitialized local variable 'context'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 73, column 20
// [ !!Warn ] potential read of uninitialized local variable 'context'
// ↳ this load may execute before any definite initialization on all control-flow paths

// not contains: local variable 'arguments'
// not contains: local variable 'again'
