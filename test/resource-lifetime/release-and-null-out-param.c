// SPDX-License-Identifier: Apache-2.0
#include <stdlib.h>

// resource-model: models/resource-lifetime/generic.txt
// A callee that releases *pp and then resets it leaves the caller's variable null: releasing or
// using that variable afterwards touches nothing (#278). The released object stays released for
// every other copy of the pointer, and a callee that does not reset *pp leaves it named.

struct holder
{
    char* p;
};

static void release_and_null(char** pp)
{
    free(*pp);
    *pp = NULL;
}

static void release_and_zero(char** pp)
{
    free(*pp);
    *pp = 0;
}

static void release_through_wrapper(char** pp)
{
    release_and_null(pp);
}

static void release_field(struct holder* h)
{
    free(h->p);
    h->p = NULL;
}

static void release_only(char** pp)
{
    free(*pp);
}

static void null_only(char** pp)
{
    *pp = NULL;
}

void released_twice(void)
{
    char* twice = malloc(8);
    release_and_null(&twice);
    release_and_null(&twice);
}

void released_then_freed(void)
{
    char* freed = malloc(8);
    release_and_null(&freed);
    free(freed);
}

void released_then_checked_use(void)
{
    char* checked = malloc(8);
    release_and_null(&checked);
    if (checked)
        checked[0] = 1;
}

void zeroed_then_freed(void)
{
    char* zeroed = malloc(8);
    release_and_zero(&zeroed);
    free(zeroed);
}

void wrapped_then_freed(void)
{
    char* wrapped = malloc(8);
    release_through_wrapper(&wrapped);
    free(wrapped);
}

void field_then_freed(void)
{
    struct holder box;
    box.p = malloc(8);
    release_field(&box);
    free(box.p);
}

void not_reset_then_freed(void)
{
    char* kept = malloc(8);
    release_only(&kept);
    free(kept);
}

void not_reset_then_used(void)
{
    char* named = malloc(8);
    release_only(&named);
    if (named)
        named[0] = 1;
}

void other_copy_freed(void)
{
    char* original = malloc(8);
    char* copy = original;
    release_and_null(&copy);
    free(original);
}

void other_copy_used(void)
{
    char* source = malloc(8);
    char* alias = source;
    release_and_null(&alias);
    if (source)
        source[0] = 1;
}

void pointer_lost(void)
{
    char* lost = malloc(8);
    null_only(&lost);
    free(lost);
}

// not contains: handle 'twice'
// not contains: handle 'freed'
// not contains: handle 'checked'
// not contains: handle 'zeroed'
// not contains: handle 'wrapped'
// not contains: handle 'box'

// at line 95, column 5
// [!!!Error] potential double release: 'HeapAlloc' handle 'kept' is released without a matching acquire in this function

// at line 103, column 9
// [!!!Error] potential use-after-release: 'HeapAlloc' handle 'named' is used after a release in this function

// The callee releases through the copy it resets: the release counters find no acquisition of
// that copy in this function, as before #278.
// at line 110, column 5
// [ !!Warn ] inter-procedural resource analysis incomplete: handle 'copy' may be acquired by an unmodeled/external callee before release

// at line 111, column 5
// [!!!Error] potential double release: 'HeapAlloc' handle 'original' is released without a matching acquire in this function

// at line 118, column 5
// [ !!Warn ] inter-procedural resource analysis incomplete: handle 'alias' may be acquired by an unmodeled/external callee before release

// at line 120, column 9
// [!!!Error] potential use-after-release: 'HeapAlloc' handle 'source' is used after a release in this function

// at line 125, column 18
// [ !!Warn ] potential resource leak: 'HeapAlloc' acquired in handle 'lost' is not released in this function
