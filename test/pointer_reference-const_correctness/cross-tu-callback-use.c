// SPDX-License-Identifier: Apache-2.0
//
// Gives on_value(), defined in cross-tu-callback-def.c, to a function that calls it back (#217),
// and calls only_called().
int on_value(int* value);
int only_called(int* value);
int for_each_value(int (*visit)(int*), int* values, int count);

int visit_values(int* values, int count)
{
    return for_each_value(on_value, values, count) + only_called(values);
}
