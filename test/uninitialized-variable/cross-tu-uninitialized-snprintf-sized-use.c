// SPDX-License-Identifier: Apache-2.0
extern int formats_user_cross_tu(char* out, unsigned long size, const char* user);
extern int puts(const char* text);

// Analyzed with cross-tu-uninitialized-snprintf-sized-def.c, whose function gives its size to
// snprintf: given zero, it writes nothing, and @line is never initialized. Alone, this file
// presumes that a function given the address of a local variable writes it.
int measures_given_zero_cross_tu(const char* user)
{
    char line[64];
    int length = formats_user_cross_tu(line, 0, user);
    puts(line);
    return length;
}

// Given the size of @line, the function writes it.
int writes_given_its_size_cross_tu(const char* user)
{
    char line[64];
    int length = formats_user_cross_tu(line, sizeof(line), user);
    puts(line);
    return length;
}

// not contains: local variable 'line' is never initialized
