// SPDX-License-Identifier: Apache-2.0
//
// #217: a lambda converted to a pointer to function is called through that pointer, whose type
// sets the types of its parameters: const cannot be added to them. The pointer holds a function
// that the compiler writes, which calls the lambda's body. A lambda that is only called keeps the
// suggestion.
extern "C" int start_worker(void* (*routine)(void*), void* argument);
extern "C" int visit_each(int (*visit)(int*), int* values, int count);

struct Counter
{
    int value;
};

static int observed;

// The shape of a thread's start routine.
// not contains: parameter 'raw'
int start_counting(Counter& counter)
{
    return start_worker(
        [](void* raw) -> void*
        {
            observed += static_cast<Counter*>(raw)->value;
            return nullptr;
        },
        &counter);
}

// not contains: parameter 'visited'
int sum_values(int* values, int count)
{
    return visit_each([](int* visited) -> int { return *visited; }, values, count);
}

// at line 42, column 0
// [ !Info! ] ConstParameterNotModified.Pointer: parameter 'read' in function 'double_value(int)::$_0::operator()(int*) const' is never used to modify the pointed object
//          ↳ current type: int *read
//          ↳ suggested type: const int *read
int double_value(int number)
{
    auto twice = [](int* read) { return *read * 2; };
    return twice(&number);
}
