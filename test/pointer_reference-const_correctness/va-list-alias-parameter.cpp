// SPDX-License-Identifier: Apache-2.0
#include <cstdarg>

// A type of the program that is only named va_list is not the va_list of the target: its
// parameter keeps the suggestion.
namespace application
{
    using va_list = int*;

    int peek(va_list value)
    {
        return *value;
    }
} // namespace application

// The va_list of the target, given to va_copy, gets none.
void copies_list(std::va_list* to, std::va_list from)
{
    va_copy(*to, from);
}

// at line 10, column 0
// [ !Info! ] ConstParameterNotModified.Pointer: parameter 'value' in function 'application::peek(int*)' is never used to modify the pointed object
//          ↳ current type: int *value
//          ↳ suggested type: const int *value

// not contains: parameter 'from'
