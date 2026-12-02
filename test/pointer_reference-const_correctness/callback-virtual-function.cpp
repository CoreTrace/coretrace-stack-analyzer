// SPDX-License-Identifier: Apache-2.0
//
// #217: the address of a virtual function is in the table of its class. That is not the use of a
// callback: its parameter types follow the function it overrides, another matter, and a function
// that overrides nothing keeps the suggestion.
struct Shape
{
    virtual ~Shape() = default;

    // at line 14, column 0
    // [ !Info! ] ConstParameterNotModified.Pointer: parameter 'scale' in function 'Shape::scaled(int*)' is never used to modify the pointed object
    //          ↳ current type: int *scale
    //          ↳ suggested type: const int *scale
    virtual bool scaled(int* scale)
    {
        return *scale != 1;
    }
};

bool unit_shape_is_scaled(int scale)
{
    Shape shape;
    return shape.scaled(&scale);
}
