// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>
/* Three sizes of zero that the proof did not see at ec35559: main reports the buffer as never
   initialized, and so must the branch. */
static int format_user(char* out, size_t size, const char* user)
{
    return snprintf(out, size, "user: %s", user);
}
int through_a_wrapper(const char* user)
{
    char line[64];
    int length = format_user(line, 0, user);
    puts(line);
    return length;
}
int from_two_comparisons(const char* user, int size)
{
    if (size < 0)
        return 0;
    if (size > 0)
        return 0;
    char line[64];
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}
int set_to_zero_in_another_block(const char* user, size_t size)
{
    char line[64];
    size = 0;
    if (user[0] == '\0')
        return 0;
    int length = snprintf(line, size, "user: %s", user);
    puts(line);
    return length;
}
