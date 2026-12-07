// SPDX-License-Identifier: Apache-2.0
#include <stddef.h>
#include <stdio.h>

struct request
{
    size_t size;
    size_t limit;
    const char* user;
};

void refills(struct request* request);

// A size read from memory twice, with no write in between, is one value: where a comparison
// leaves the first read at zero, the second is zero, and snprintf writes nothing.
int measures_where_a_field_is_zero(const struct request* request)
{
    if (request->size != 0)
        return 0;
    char line[64];
    int length = snprintf(line, request->size, "user: %s", request->user);
    puts(line);
    return length;
}

// Next to it, a field that the comparison leaves positive, one that a call may have written in
// between, one that was set in between, and another field than the one compared, still count as
// a write.
int writes_where_a_field_is_positive(const struct request* request)
{
    if (request->size == 0 || request->size > 64)
        return 0;
    char line[64];
    int length = snprintf(line, request->size, "user: %s", request->user);
    puts(line);
    return length;
}

int writes_after_a_call_that_may_set_the_field(struct request* request)
{
    if (request->size != 0)
        return 0;
    refills(request);
    char line[64];
    int length = snprintf(line, request->size, "user: %s", request->user);
    puts(line);
    return length;
}

int writes_after_the_field_was_set(struct request* request)
{
    char line[64];
    if (request->size != 0)
        return 0;
    request->size = sizeof(line);
    int length = snprintf(line, request->size, "user: %s", request->user);
    puts(line);
    return length;
}

int writes_where_another_field_is_zero(const struct request* request)
{
    if (request->limit != 0 || request->size > 64)
        return 0;
    char line[64];
    int length = snprintf(line, request->size, "user: %s", request->user);
    puts(line);
    return length;
}

// at line 20, column 1
// [ !!Warn ] local variable 'line' is never initialized
// ↳ declared without initializer and no definite write was found in this function
