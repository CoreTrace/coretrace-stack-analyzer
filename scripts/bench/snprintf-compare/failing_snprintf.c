// SPDX-License-Identifier: Apache-2.0
// Which bytes of its destination does snprintf write when it fails, or when its size is over
// INT_MAX? The destination has eight bytes, all 0x7f before each call. Prints what the call
// returns and these eight bytes, nothing else.
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static void show(const char* label, int result, const char* buffer)
{
    printf("%-22s %11d :", label, result);
    for (size_t index = 0; index < 8; ++index)
        printf(" %02x", (unsigned char)buffer[index]);
    puts("");
}

int main(void)
{
    char buffer[8];
    // The formats and the sizes are volatile so that the compiler leaves the calls as they are.
    const char* volatile wide = "AB%lc";
    const char* volatile wide_string = "AB%ls";
    const char* volatile width = "AB%2147483648d";
    const char* volatile plain = "AB%d";
    volatile size_t over_int_max = (size_t)INT_MAX + 1;
    volatile size_t greatest = (size_t)-1;
    static const wchar_t text[] = {0x100, 0};

    setlocale(LC_ALL, "C");
    memset(buffer, 0x7f, sizeof buffer);
    show("encoding error, %lc", snprintf(buffer, sizeof buffer, wide, (wint_t)0x100), buffer);
    memset(buffer, 0x7f, sizeof buffer);
    show("encoding error, %ls", snprintf(buffer, sizeof buffer, wide_string, text), buffer);
    memset(buffer, 0x7f, sizeof buffer);
    show("width over INT_MAX", snprintf(buffer, sizeof buffer, width, 1), buffer);
    memset(buffer, 0x7f, sizeof buffer);
    show("size INT_MAX + 1", snprintf(buffer, over_int_max, plain, 1), buffer);
    memset(buffer, 0x7f, sizeof buffer);
    show("size SIZE_MAX", snprintf(buffer, greatest, plain, 1), buffer);
    memset(buffer, 0x7f, sizeof buffer);
    show("size 1", snprintf(buffer, 1, plain, 1), buffer);
    return 0;
}
