/* SPDX-License-Identifier: MIT */
#ifndef KTYPES_H
#define KTYPES_H

/*
 * ktypes - shared scalar, address and type-helper definitions for the k*
 * kernel libraries and their hosts.
 *
 * This header is deliberately freestanding: it has no include dependencies
 * and defines only compiler-level primitives. Architecture/ABI structs
 * (trap frames, page-table entries) and library-owned opaque types stay in
 * their owning packages.
 */

#define KTYPES_VERSION_MAJOR 0
#define KTYPES_VERSION_MINOR 1
#define KTYPES_VERSION_PATCH 0
#define KTYPES_VERSION_STRING "0.1.0"

/* Fixed-width integer types. Widths come from the compiler. */
typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;

typedef __INT8_TYPE__ int8_t;
typedef __INT16_TYPE__ int16_t;
typedef __INT32_TYPE__ int32_t;
typedef __INT64_TYPE__ int64_t;

typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
typedef __INTPTR_TYPE__ intptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INTPTR_TYPE__ ssize_t;
typedef __INTMAX_TYPE__ intmax_t;
typedef __UINTMAX_TYPE__ uintmax_t;

/* Address aliases used by the kernel libraries and hosts. */
typedef uintptr_t vaddr_t;
typedef uint64_t paddr_t;

/*
 * Freestanding boolean definitions. If the host already included <stdbool.h>,
 * its marker stops us from redefining bool and true/false.
 */
#if !defined(__cplusplus) && !defined(__bool_true_false_are_defined)
#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L
typedef _Bool bool;
#define true 1
#define false 0
#endif
#define __bool_true_false_are_defined 1
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

/* Fixed-width integer limits. */
#ifndef INT8_MIN
#define INT8_MIN (-__INT8_MAX__ - 1)
#endif
#ifndef INT8_MAX
#define INT8_MAX __INT8_MAX__
#endif
#ifndef UINT8_MAX
#define UINT8_MAX __UINT8_MAX__
#endif

#ifndef INT16_MIN
#define INT16_MIN (-__INT16_MAX__ - 1)
#endif
#ifndef INT16_MAX
#define INT16_MAX __INT16_MAX__
#endif
#ifndef UINT16_MAX
#define UINT16_MAX __UINT16_MAX__
#endif

#ifndef INT32_MIN
#define INT32_MIN (-__INT32_MAX__ - 1)
#endif
#ifndef INT32_MAX
#define INT32_MAX __INT32_MAX__
#endif
#ifndef UINT32_MAX
#define UINT32_MAX __UINT32_MAX__
#endif

#ifndef INT64_MIN
#define INT64_MIN (-__INT64_MAX__ - 1)
#endif
#ifndef INT64_MAX
#define INT64_MAX __INT64_MAX__
#endif
#ifndef UINT64_MAX
#define UINT64_MAX __UINT64_MAX__
#endif

/* Pointer, size and max-width limits. */
#ifndef PTRDIFF_MIN
#define PTRDIFF_MIN (-__PTRDIFF_MAX__ - 1)
#endif
#ifndef PTRDIFF_MAX
#define PTRDIFF_MAX __PTRDIFF_MAX__
#endif
#ifndef SIZE_MAX
#define SIZE_MAX __SIZE_MAX__
#endif
#ifndef SSIZE_MAX
#define SSIZE_MAX __INTPTR_MAX__
#endif

#ifndef INTPTR_MIN
#define INTPTR_MIN (-__INTPTR_MAX__ - 1)
#endif
#ifndef INTPTR_MAX
#define INTPTR_MAX __INTPTR_MAX__
#endif
#ifndef UINTPTR_MAX
#define UINTPTR_MAX __UINTPTR_MAX__
#endif

#ifndef INTMAX_MIN
#define INTMAX_MIN (-__INTMAX_MAX__ - 1)
#endif
#ifndef INTMAX_MAX
#define INTMAX_MAX __INTMAX_MAX__
#endif
#ifndef UINTMAX_MAX
#define UINTMAX_MAX __UINTMAX_MAX__
#endif

/* Common type-level helpers. */
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#ifndef offsetof
#define offsetof(type, member) __builtin_offsetof(type, member)
#endif

#ifndef container_of
#define container_of(ptr, type, member) \
    __extension__({ \
        const __typeof__(((type *)0)->member) *__mptr = (ptr); \
        (type *)((char *)__mptr - offsetof(type, member)); \
    })
#endif

#ifndef MIN
#define MIN(a, b) \
    __extension__({ \
        __typeof__(a) _a = (a); \
        __typeof__(b) _b = (b); \
        _a < _b ? _a : _b; \
    })
#endif

#ifndef MAX
#define MAX(a, b) \
    __extension__({ \
        __typeof__(a) _a = (a); \
        __typeof__(b) _b = (b); \
        _a > _b ? _a : _b; \
    })
#endif

#ifndef CLAMP
#define CLAMP(x, lo, hi) MIN(MAX(x, lo), hi)
#endif

#ifndef BIT
#define BIT(n) (1UL << (n))
#endif
#ifndef BIT64
#define BIT64(n) (1ULL << (n))
#endif

#ifndef ALIGN_UP
#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#endif
#ifndef ALIGN_DOWN
#define ALIGN_DOWN(x, a) ((x) & ~((a) - 1))
#endif
#ifndef IS_ALIGNED
#define IS_ALIGNED(x, a) (((x) & ((a) - 1)) == 0)
#endif

#ifndef STATIC_ASSERT
#define STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#ifndef PACKED
#define PACKED __attribute__((packed))
#endif
#ifndef ALIGNED
#define ALIGNED(n) __attribute__((aligned(n)))
#endif
#ifndef NORETURN
#define NORETURN __attribute__((noreturn))
#endif
#ifndef UNUSED
#define UNUSED __attribute__((unused))
#endif
#ifndef WEAK
#define WEAK __attribute__((weak))
#endif
#ifndef ALIAS
#define ALIAS(alias) __attribute__((alias(#alias)))
#endif

#endif /* KTYPES_H */
