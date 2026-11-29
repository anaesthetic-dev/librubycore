#ifndef RB_TEST_ALIGN_H
#define RB_TEST_ALIGN_H
#include <stddef.h>

/* Moving/fault allocators return the byte immediately following their header.
 * Every header is a union containing this member, so its size is a multiple
 * of the required alignment. Windows x64 malloc provides 16-byte alignment. */
#if defined(_MSC_VER) && !defined(__clang__)
typedef struct { _Alignas(16) unsigned char byte; } rb_test_alignment;
#else
typedef max_align_t rb_test_alignment;
#endif
_Static_assert(_Alignof(rb_test_alignment) >= 8 && sizeof(rb_test_alignment) % 8 == 0,
               "allocator headers preserve tagged pointer alignment");
#endif
