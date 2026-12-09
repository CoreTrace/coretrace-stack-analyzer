// SPDX-License-Identifier: Apache-2.0
#include <stdarg.h>

typedef char* text;

// A va_list is a type of its own: a pointer on some targets, an array of one structure on
// others, which a parameter turns into a pointer to that structure. No const form of it stays
// a va_list, and va_copy refuses a pointer to const.
void copies_list(va_list* to, va_list from)
{
    va_copy(*to, from);
}

int ignores_list(va_list from)
{
    (void)from;
    return 0;
}

// A typedef of a pointer that is not a va_list keeps the suggestion.
// at line 25, column 0
// [ !Info! ] ConstParameterNotModified.Pointer: parameter 'value' in function 'first_of' is never used to modify the pointed object
//          ↳ current type: char *value
//          ↳ suggested type: const char *value
char first_of(text value)
{
    return value[0];
}

// not contains: parameter 'from'
