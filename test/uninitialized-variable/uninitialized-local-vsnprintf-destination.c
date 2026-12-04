// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>
#include <stdio.h>

// vsnprintf writes its destination, as snprintf does.
void reports_with(const char* format, va_list arguments)
{
    char line[128];
    vsnprintf(line, sizeof(line), format, arguments);
    puts(line);
}

// not contains: local variable 'line' is never initialized
