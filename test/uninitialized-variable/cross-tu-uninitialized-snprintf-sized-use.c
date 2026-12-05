// SPDX-License-Identifier: Apache-2.0
extern void formats_user_cross_tu(char* out, unsigned long size, const char* user);
extern int puts(const char* text);

// Analyzed with cross-tu-uninitialized-snprintf-sized-def.c, whose function gives its size to
// snprintf: given zero, it writes nothing, and @line is never initialized. Alone, this file
// presumes that a function given the address of a local variable writes it.
void measures_given_zero_cross_tu(const char* user)
{
    char line[64];
    formats_user_cross_tu(line, 0, user);
    puts(line);
}

// Given the size of @line, the function writes it.
void writes_given_its_size_cross_tu(const char* user)
{
    char line[64];
    formats_user_cross_tu(line, sizeof(line), user);
    puts(line);
}

// not contains: local variable 'line' is never initialized
