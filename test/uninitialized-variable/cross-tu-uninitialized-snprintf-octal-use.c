// SPDX-License-Identifier: Apache-2.0
extern void formats_mode_cross_tu(char* out, unsigned mode);
extern void formats_plain_mode_cross_tu(char* out, unsigned mode);

// Analyzed with cross-tu-uninitialized-snprintf-octal-def.c, whose first function always writes
// two bytes: the second is a digit or the terminator.
char second_of_mode_cross_tu(unsigned mode)
{
    char text[8];
    formats_mode_cross_tu(text, mode);
    return text[1];
}

// The second function may write the terminator alone: with its file, the read of the second
// byte is reported. Alone, this file presumes that a function given the address of a local
// variable writes it.
char second_of_plain_mode_cross_tu(unsigned mode)
{
    char text[8];
    formats_plain_mode_cross_tu(text, mode);
    return text[1];
}

// not contains: potential read of uninitialized local variable
