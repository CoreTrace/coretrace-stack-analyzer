// SPDX-License-Identifier: Apache-2.0
//
// #217: a function used as a callback takes the parameter types of the pointer to function that
// receives its address. const cannot be added to them, wherever the address goes: to a call, into
// a table, into a variable, or out of a function. A function that is only called keeps the
// suggestion.
void for_each(void (*visit)(int*), int* values, int count);

struct handlers
{
    void (*on_value)(int*);
};

static int total;

// not contains: parameter 'value' in function 'given_to_a_call'
static void given_to_a_call(int* value)
{
    total += *value;
}

// not contains: parameter 'value' in function 'kept_in_a_table'
static void kept_in_a_table(int* value)
{
    total += *value;
}

// not contains: parameter 'value' in function 'kept_in_a_variable'
static void kept_in_a_variable(int* value)
{
    total += *value;
}

// not contains: parameter 'value' in function 'returned_to_the_caller'
static void returned_to_the_caller(int* value)
{
    total += *value;
}

// at line 44, column 0
// [ !Info! ] ConstParameterNotModified.Pointer: parameter 'value' in function 'only_called' is never used to modify the pointed object
//          ↳ current type: int *value
//          ↳ suggested type: const int *value
static void only_called(int* value)
{
    total += *value;
}

static const struct handlers table = {kept_in_a_table};

void (*pick_handler(void))(int*)
{
    return returned_to_the_caller;
}

int run_callbacks(int* values, int count)
{
    void (*handler)(int*) = kept_in_a_variable;

    for_each(given_to_a_call, values, count);
    table.on_value(values);
    handler(values);
    only_called(values);
    return total;
}
