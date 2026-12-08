// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>

// Writes @mode in octal, in the alternative form: a leading zero at least, and the terminator.
// Its summary keeps these two bytes for the callers of
// cross-tu-uninitialized-snprintf-octal-use.c.
void formats_mode_cross_tu(char* out, unsigned mode)
{
    snprintf(out, 8, "%#.0o", mode);
}

// Without the alternative form, a mode of zero prints no digit: the terminator alone is sure.
void formats_plain_mode_cross_tu(char* out, unsigned mode)
{
    snprintf(out, 8, "%.0o", mode);
}
