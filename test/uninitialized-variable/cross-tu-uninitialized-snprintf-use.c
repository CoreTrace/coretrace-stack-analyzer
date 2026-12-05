// SPDX-License-Identifier: Apache-2.0
extern void formats_greeting_cross_tu(char* out, unsigned long size, const char* who);
extern int measures_greeting_cross_tu(char* out, const char* who);
extern int puts(const char* text);

// Analyzed with cross-tu-uninitialized-snprintf-def.c, which writes @text through snprintf.
void greets_cross_tu(const char* who)
{
    char text[64];
    formats_greeting_cross_tu(text, sizeof(text), who);
    puts(text);
}

// The other function only measures: analyzed with its file, @text is never initialized. Alone,
// this file presumes that a function given the address of a local variable writes it.
int measures_cross_tu(const char* who)
{
    char text[64];
    int length = measures_greeting_cross_tu(text, who);
    puts(text);
    return length;
}

// not contains: local variable 'text' is never initialized
