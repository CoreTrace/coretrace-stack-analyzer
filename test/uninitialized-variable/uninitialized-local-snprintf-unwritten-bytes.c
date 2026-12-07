// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <unistd.h>

// snprintf writes the text and its terminator, not the rest of its destination.
char reads_last_byte(void)
{
    char line[64];
    snprintf(line, sizeof(line), "ready");
    return line[63];
}

void sends_whole_buffer(int fd)
{
    char line[64];
    snprintf(line, sizeof(line), "ready");
    write(fd, line, sizeof(line));
}

// at line 10, column 12
// [ !!Warn ] potential read of uninitialized local variable 'line'
// ↳ this load may execute before any definite initialization on all control-flow paths

// at line 17, column 5
// [ !!Warn ] potential information leak: local variable 'line' may expose uninitialized bytes through external sink 'write'
// ↳ transmitted range is not fully initialized on all control-flow paths
