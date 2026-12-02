// SPDX-License-Identifier: Apache-2.0
//
// Two functions that only read through their parameter (#217). Alone, const is suggested for both.
// With cross-tu-callback-use.c, which uses on_value() as a callback, the pointer to function sets
// the type of its parameter; only_called() keeps the suggestion. run_test.py checks each pairing.
int on_value(int* value)
{
    return *value;
}

int only_called(int* value)
{
    return *value == 0;
}
