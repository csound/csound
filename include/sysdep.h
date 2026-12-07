/*
    sysdep.h:

    Copyright (C) 1991 Barry Vercoe, John ffitch

    This file is part of Csound.

    The Csound Library is free software; you can redistribute it
    and/or modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    Csound is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with Csound; if not, write to the Free Software
    Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
*/

#ifndef CSOUND_SYSDEP_H
#define CSOUND_SYSDEP_H

/* check for the presence of a modern compiler (for use of certain features) */
#if defined(WIN32)
#if !defined(locale_t)
typedef void *locale_t;
#endif
#endif
#include <limits.h>
#if defined(__wasm__) && !defined(__wasm64__)
_Static_assert(sizeof(long) == 4, "expected 32-bit long on wasm32");
#ifndef LONG_MAX
#  define LONG_MAX 2147483647L
#endif
#ifndef LONG_MIN
#  define LONG_MIN (-2147483647L - 1L)
#endif
#endif
/* this checks for 64BIT builds */
#if (defined(__WORDSIZE) && __WORDSIZE == 64) || defined(_WIN64) || defined(__x86_64__) || defined(_M_X64) || defined(__ppc64__) || defined(__aarch64__) || (defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 8)
    #define B64BIT
#endif

#ifndef __cplusplus
#include <stdbool.h>
#endif
#if defined(__MACH__) || defined(__FreeBSD__) || defined(__DragonFly__)
#include <xlocale.h>
#endif

#ifdef HAVE_GCC3
#  undef HAVE_GCC3
#endif
#ifdef HAVE_C99
#  undef HAVE_C99
#endif
#if (defined(__GNUC__) && (__GNUC__ >= 3))
#  define HAVE_C99 1
#  if defined(__BUILDING_LIBCSOUND) || defined(CSOUND_CSDL_H)
#    ifndef _ISOC99_SOURCE
#      define _ISOC99_SOURCE  1
#    endif
#    ifndef _ISOC9X_SOURCE
#      define _ISOC9X_SOURCE  1
#    endif
#  endif
#  if !(defined(__MACH__) && (__GNUC__ == 3) && (__GNUC_MINOR__ < 2))
#    define HAVE_GCC3 1
#  endif
#elif (defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 199901L))
#  define HAVE_C99 1
#endif

#if defined(__GNUC__)
# if defined(__GNUC_PATCHLEVEL__)
#  define __GNUC_VERSION__ (__GNUC__ * 10000 \
                            + __GNUC_MINOR__ * 100 \
                            + __GNUC_PATCHLEVEL__)
# else
#  define __GNUC_VERSION__ (__GNUC__ * 10000 \
                            + __GNUC_MINOR__ * 100)
# endif
#endif

#if defined(MSVC)
#include <intrin.h> /* for _InterlockedExchange */
#endif

#ifndef CABBAGE
#ifdef MSVC
typedef __int32 int32;
typedef __int16 int16;
typedef unsigned __int32 uint32;
typedef unsigned __int16 uint16;
#else
#include <stdint.h>
#if defined(__HAIKU__) && defined(__HAIKU_CONFLICT)
 /* Haiku has different typedefs -- relevant to rthaiku and network*/
 #include <SupportDefs.h>
#else
typedef int_least32_t int32;
typedef int_least64_t int64;
typedef int_least16_t int16;
typedef uint_least32_t uint32;
typedef uint_least16_t uint16;
#endif
#endif
#endif

#if defined(HAVE_PTHREAD_SPIN_LOCK)
#include <pthread.h>
#endif

#ifdef __MACH__
#include <AvailabilityMacros.h>
#endif

#include "csound_types.h"

#ifdef USE_DOUBLE
/* Defined here as Android does not have log2 functions */
#define MYRECIPLN2  1.442695040888963407359924681001892137426 /* 1.0/log(2) */
#define LOG2(a) (MYRECIPLN2*log(a))       /* floating point logarithm base 2 */

  #define ACOS acos
  #define ASIN asin
  #define ATAN atan
  #define ATAN2 atan2
  #define COS cos
  #define SIN sin
  #define TAN tan
  #define COSH cosh
  #define SINH sinh
  #define TANH tanh
  #define ACOSH acosh
  #define ASINH asinh
  #define ATANH atanh
  #define EXP exp
  #define LOG log
  #define LOG10 log10
  /* #define LOG2 log2 */
  #define POWER pow
  #define SQRT sqrt
  #define HYPOT hypot
  #define FABS fabs
  #define FLOOR floor
  #define CEIL ceil
  #define FMOD fmod
  #define MODF modf
#else
/* Defined here as Android does not have log2 functions */
#define MYRECIPLN2  1.442695040888963407359924681001892137426 /* 1.0/log(2) */
#define LOG2(a) (MYRECIPLN2*logf(a))       /* floating point logarithm base 2 */

  #define ACOS acosf
  #define ASIN asinf
  #define ATAN atanf
  #define ATAN2 atan2f
  #define COS cosf
  #define SIN sinf
  #define TAN tanf
  #define COSH coshf
  #define SINH sinhf
  #define TANH tanhf
  #define ACOSH acoshf
  #define ASINH asinhf
  #define ATANH atanhf
  #define EXP expf
  #define LOG logf
  #define LOG10 log10f
  /* #define LOG2 log2f */
  #define POWER powf
  #define SQRT sqrtf
  #define HYPOT hypotf
  #define FABS(x) fabsf(FL(x))
  #define FLOOR floorf
  #define CEIL ceilf
  #define FMOD fmodf
  #define MODF modff
#endif

// #include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#if defined(HAVE_FCNTL_H) || defined(__unix) || defined(__unix__)
#include <fcntl.h>
#endif
#if defined(HAVE_UNISTD_H) || defined(__unix) || defined(__unix__)
#include <unistd.h>
#endif

/* Aligning to double boundaries, should work with cs_float as float or double */
#define CS_FLOAT_ALIGN(x) ((int32_t)(x + sizeof(cs_float)-1) & (~(sizeof(cs_float)-1)))

#if defined(__BUILDING_LIBCSOUND) || defined(CSOUND_CSDL_H)

#define FL(x) ((cs_float) (x))

/* Subtract a nearby value from an unrounded product. Clang with fast-math
   can split an explicit fma on targets without the instruction. On generic
   x86 with SSE2, a binary64 product retains all 48 binary32 significand bits
   and avoids a library call. Other targets use a fused operation. */
#if defined(USE_FLOAT) && defined(__clang__) && defined(__SSE2__) && !defined(__FMA__)
# define CS_PRODUCT_RESIDUAL(out, a, b, rounded) \
    ((out) = (cs_double)((cs_float64)(a) * (cs_float64)(b) - (cs_float64)(rounded)))
#else
# if defined(USE_FLOAT)
#  define CS_RESIDUAL_FMA fmaf
# else
#  define CS_RESIDUAL_FMA fma
# endif
# if defined(__clang__)
#  define CS_RESIDUAL_STEP _Pragma("clang fp reassociate(off)")
# else
#  define CS_RESIDUAL_STEP
# endif
# define CS_PRODUCT_RESIDUAL(out, a, b, rounded) do { \
    CS_RESIDUAL_STEP \
    (out) = CS_RESIDUAL_FMA((a), (b), -(rounded)); \
  } while (0)
#endif

/* find out operating system if not specified on the command line */

#if defined(_WIN32) || defined(__WIN32__)
#  ifndef WIN32
#    define WIN32 1
#  endif
#elif (defined(linux) || defined(__linux)) && !defined(LINUX)
#  define LINUX 1
#endif

#if defined(WIN32) && defined(_MSC_VER) && !defined(__GNUC__)
#  ifndef MSVC
#    define MSVC 1
#  endif
#elif defined(MSVC)
#  undef MSVC
#endif

/* inline keyword: always available in C++, C99, and GCC 3.x and above */
/* add any other compiler that supports 'inline' */

#if !(defined(__cplusplus) || defined(inline))
#  if defined(HAVE_C99) || defined(HAVE_GCC3)
#    if defined(__GNUC__) && defined(__STRICT_ANSI__)
#      define inline __inline__
#    endif
#  elif defined(MSVC)
#    define inline  __inline
#  else
#    define inline
#  endif
#endif

#define DIRSEP '/'
#ifdef WIN32
#  undef  DIRSEP
#  define DIRSEP '\\'
#  if !defined(O_NDELAY)
#    define  O_NDELAY (0)
#  endif
#  include <io.h>
#else
#  ifdef DOSGCC
#    if !defined(O_NDELAY)
#      define  O_NDELAY (0)
#    endif
#  endif
#  ifdef HAVE_SYS_TYPES_H
#    include <sys/types.h>
#  endif
/*  RWD for WIN32 on VC++ */
#endif
#ifndef MSVC
#  include <sys/file.h>
#endif
#include <sys/stat.h>

#endif  /* __BUILDING_LIBCSOUND || CSOUND_CSDL_H */

#ifdef WIN32
#  define ENVSEP ';'
#else
#  define ENVSEP ':'
#endif
/* standard integer types */

#if defined(USE_GUSI2)
/* When compiling with GUSI on MacOS 9 (for Python),  */
/* all of the other integer types are already defined */
typedef int64_t             int_least64_t;
typedef uint64_t            uint_least64_t;
#elif defined(HAVE_STDINT_H) || defined(HAVE_C99)
#  include <stdint.h>

#    if defined(__CYGWIN__)
#define __int8 char
#define __int16 short
#define __int32 int
#define __int64 long long
#    endif
#else
typedef signed char         int8_t;
typedef unsigned char       uint8_t;
typedef short               int16_t;
typedef unsigned short      uint16_t;
typedef int32_t                 int32_t;
typedef uint32_t        uint32_t;
#  if defined(__GNUC__) || !defined(WIN32)
typedef long long           int64_t;
typedef unsigned long long  uint64_t;
typedef long long           int_least64_t;
typedef unsigned long long  uint_least64_t;
#  else
typedef __int64             int64_t;
typedef unsigned __int64    uint64_t;
typedef __int64             int_least64_t;
typedef unsigned __int64    uint_least64_t;
#  endif
#if !defined(_MSC_VER)
typedef long                intptr_t;
typedef unsigned long       uintptr_t;
#endif
#endif      /* !(USE_GUSI2 || HAVE_STDINT_H || HAVE_C99) */



/* function attributes */

#if defined(HAVE_GCC3) && !defined(SWIG)
/* deprecated function, variable, or type that is to be removed eventually */
#  define CS_DEPRECATED __attribute__ ((__deprecated__))
/* a function that should not be inlined */
#  define CS_NOINLINE   __attribute__ ((__noinline__))
/* a function that never returns (e.g. csoundDie()) */
#  define CS_NORETURN   __attribute__ ((__noreturn__))
/* MinGW's ANSI stdio supports C99 formats such as %zu and %lld. */
#  if defined(__MINGW32__) && defined(__USE_MINGW_ANSI_STDIO) && __USE_MINGW_ANSI_STDIO
#    define CS_PRINTF_FORMAT __gnu_printf__
#  else
#    define CS_PRINTF_FORMAT __printf__
#  endif
/* printf-style function with first argument as format string */
#  define CS_PRINTF1    __attribute__ ((__format__ (CS_PRINTF_FORMAT, 1, 2)))
/* printf-style function with second argument as format string */
#  define CS_PRINTF2    __attribute__ ((__format__ (CS_PRINTF_FORMAT, 2, 3)))
/* printf-style function with third argument as format string */
#  define CS_PRINTF3    __attribute__ ((__format__ (CS_PRINTF_FORMAT, 3, 4)))
/* a function with no side effects or dependencies on volatile data */
#  define CS_PURE       __attribute__ ((__pure__))
#else
#  define CS_DEPRECATED
#  define CS_NOINLINE
#  define CS_NORETURN
#  define CS_PRINTF1
#  define CS_PRINTF2
#  define CS_PRINTF3
#  define CS_PURE
#endif
#if defined(__clang__) ||  defined(HAVE_GCC3)
#  define LIKELY(x)     __builtin_expect(!!(x),1)
#  define UNLIKELY(x)   __builtin_expect(!!(x),0)
#else
/* Preserve grouping when a condition contains && or ||. */
#  define LIKELY(x)     (x)
#  define UNLIKELY(x)   (x)
#endif

#if defined(__BUILDING_LIBCSOUND) || defined(CSOUND_CSDL_H)

/* macros for converting floats to integers */
/* CS_FLOAT2LONG: converts with unspecified rounding */
/* CS_FLOAT2LRND: rounds to nearest integer */

#ifdef USE_LRINT
#  ifndef USE_DOUBLE
#    define CS_FLOAT2LONG(x) (x > LONG_MIN && x < (cs_double)LONG_MAX ? \
                           (int32) lrintf((cs_float) (x)) : 0)
#    define CS_FLOAT2LRND(x) (x > LONG_MIN && x < (cs_double)LONG_MAX ? \
                           (int32) lrintf((cs_float) (x)) : 0)
#  else
#    define CS_FLOAT2LONG(x) (x > LONG_MIN && x < (cs_double)LONG_MAX ? \
                           (int32) lrint((cs_double) (x)) : 0)
#    define CS_FLOAT2LRND(x) (x > LONG_MIN && x < (cs_double)LONG_MAX ? \
                           (int32) lrint((cs_double) (x)) : 0)
#    define CS_FLOAT2LONG64(x) (x > LONG_MIN && x < (cs_double)LONG_MAX ? \
                           (int64_t) lrintl((cs_double) (x)) : 0)
#    define CS_FLOAT2LRND64(x) (x > LONG_MIN && x < (cs_double)LONG_MAX ? \
                           (int64_t) lrintl((cs_double) (x)) : 0)
#  endif
#elif defined(MSVC) && (defined(_M_IX86) || defined(_M_X64))
#include <emmintrin.h>
#  ifndef USE_DOUBLE
// From Agner Fog optimisation manuals p.144
static inline int32_t CS_FLOAT2LONG (cs_float const x) {
    return _mm_cvtss_si32 (_mm_load_ss (&x));
}

static inline int32_t CS_FLOAT2LRND (cs_float const x) {
    return _mm_cvtss_si32 (_mm_load_ss (&x));
}

#  else
static inline int32_t CS_FLOAT2LONG (cs_double const x) {
    return _mm_cvtsd_si32 (_mm_load_sd (&x));
}

static inline int32_t CS_FLOAT2LRND (cs_double const x) {
    return _mm_cvtsd_si32 (_mm_load_sd (&x));
}
#  endif
#else
#  ifndef USE_DOUBLE
#    define CS_FLOAT2LONG(x) ((int32) (x))
#    if defined(HAVE_GCC3) && defined(__i386__) && !defined(__ICC)
#      define CS_FLOAT2LRND(x) ((int32) lrintf((cs_float) (x)))
#    else
static inline int32 CS_FLOAT2LRND(cs_float fval)
{
    return ((int32) (fval + (fval < 0.0f ? -0.5f : 0.5f)));
}
#    endif
#  else
#    define CS_FLOAT2LONG(x) ((int32) (x))
#    if defined(HAVE_GCC3) && defined(__i386__) && !defined(__ICC)
#      define CS_FLOAT2LRND(x) ((int32) lrint((cs_double) (x)))
#    else

static inline int32 CS_FLOAT2LRND(cs_double fval)
{
    return ((int32) (fval + (fval < 0.0 ? -0.5 : 0.5)));
}

#    endif
#  endif

/* Keep the 64-bit helpers available in both float and double builds. */
#  define CS_FLOAT2LONG64(x) ((int64_t) (x))
static inline int64_t CS_FLOAT2LRND64(cs_double fval)
{
    return ((int64_t) (fval + (fval < 0.0 ? -0.5 : 0.5)));
}
#endif

#ifdef HAVE_C99
#define CS_FLOAT2UINT64(x) ((uint64_t) llrint(x))
#else
#define CS_FLOAT2UINT64(x) ((uint64_t) ((x) + 0.5))
#endif

/* inline functions and macros for clamping denormals to zero */

#if defined(__i386__) || defined(MSVC)
static inline cs_float32 csoundUndenormalizeFloat(cs_float32 x)
{
    volatile cs_float32  tmp = 1.0e-30f;
    return ((x + 1.0e-30f) - tmp);
}

static inline cs_double csoundUndenormalizeDouble(cs_double x)
{
#ifdef USE_FLOAT
    return csoundUndenormalizeFloat(x);
#else
    volatile cs_double tmp = 1.0e-200;
    return ((x + 1.0e-200) - tmp);
#endif
}
#else
#  define csoundUndenormalizeFloat(x)   x
#  define csoundUndenormalizeDouble(x)  x
#endif

#ifndef USE_DOUBLE
#  define csoundUndenormalizeCsFloat      csoundUndenormalizeFloat
#else
#  define csoundUndenormalizeCsFloat      csoundUndenormalizeDouble
#endif

#endif  /* __BUILDING_LIBCSOUND || CSOUND_CSDL_H */

// This is wrong.....  needs thought
/* #ifdef HAVE_SPRINTF_L */
/* # define CS_SPRINTF sprintf_l */
/* #elseif HAVE__SPRINT_L */
/*   /\* this would be the case for the Windows locale aware function *\/ */
/* # define CS_SPRINTF _sprintf_l */
/* #else */
# define CS_SPRINTF csoundSprintf
# define CS_SSCANF csoundSscanf
/* #endif */

#if !defined(HAVE_STRLCAT) && !defined(strlcat)
size_t strlcat(char *dst, const char *src, size_t siz);
#endif
char *strNcpy(char *dst, const char *src, size_t siz);

/* atomics */
#if defined(MSVC)
#define ATOMIC_SET(var, val)  InterlockedExchange(&var, val);
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_SET(var, val) __atomic_store_n(&var, val, __ATOMIC_SEQ_CST);
#else
#define ATOMIC_SET(var, val) var = val;
#endif

#if defined(MSVC)
#define ATOMIC_SET8(var, val)  InterlockedExchange8(&var, val);
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_SET8(var, val) __atomic_store_n(&var, val,__ATOMIC_SEQ_CST);
#else
#define ATOMIC_SET8(var, val) var = val;
#endif

#ifdef MSVC
#define ATOMIC_GET(var) InterlockedExchangeAdd(&var, 0)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_GET(var) __atomic_load_n(&var, __ATOMIC_SEQ_CST)
#else
#define ATOMIC_GET(var) var
#endif

#ifdef MSVC
#define ATOMIC_GET8(var) InterlockedExchangeAdd8(&var, 0)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_GET8(var) __atomic_load_n(&var, __ATOMIC_SEQ_CST)
#else
#define ATOMIC_GET8(var) var
#endif

/* For a size_t: ATOMIC_SET and ATOMIC_GET are 32 bits wide under MSVC.
   A C file using these includes <intrin.h> after csoundCore.h. */
#if defined(MSVC) && defined(_WIN64)
#define ATOMIC_SET_SIZE(var, val) \
  ((void) _InterlockedExchange64((volatile __int64 *) &(var), (__int64) (val)))
#define ATOMIC_GET_SIZE(var) \
  ((size_t) _InterlockedExchangeAdd64((volatile __int64 *) &(var), 0))
#elif defined(MSVC)
#define ATOMIC_SET_SIZE(var, val) \
  ((void) _InterlockedExchange((volatile long *) &(var), (long) (val)))
#define ATOMIC_GET_SIZE(var) \
  ((size_t) _InterlockedExchangeAdd((volatile long *) &(var), 0))
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_SET_SIZE(var, val) \
  __atomic_store_n(&(var), (val), __ATOMIC_RELAXED)
#define ATOMIC_GET_SIZE(var) __atomic_load_n(&(var), __ATOMIC_RELAXED)
#else
#define ATOMIC_SET_SIZE(var, val) ((var) = (val))
#define ATOMIC_GET_SIZE(var) (var)
#endif

#ifdef MSVC
#define ATOMIC_SET_BOOL(var, val) \
  ((void) InterlockedExchange8((volatile char *) &(var), (char) !!(val)))
#define ATOMIC_GET_BOOL(var) \
  (InterlockedExchangeAdd8((volatile char *) &(var), 0) != 0)
#else
#define ATOMIC_SET_BOOL(var, val) \
  do { ATOMIC_SET8(var, !!(val)); } while (0)
#define ATOMIC_GET_BOOL ATOMIC_GET8
#endif

#ifdef MSVC
#define ATOMIC_DECR(var) InterlockedExchangeAdd(&var, -1)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_DECR(var) __atomic_sub_fetch(&var, 1, __ATOMIC_SEQ_CST)
#else
#define ATOMIC_DECR(var) var -= 1
#endif

#ifdef MSVC
#define ATOMIC_INCR(var) InterlockedExchangeAdd(&var, 1)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_INCR(var) __atomic_add_fetch(&var, 1, __ATOMIC_SEQ_CST)
#else
#define ATOMIC_INCR(var) ((var) += 1)
#endif

#ifdef MSVC
#define ATOMIC_SUB(var, val) InterlockedExchangeAdd(&var, -val)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_SUB(var, val) __atomic_sub_fetch(&var, val, __ATOMIC_SEQ_CST)
#else
#define ATOMIC_SUB(var, val) var -= val
#endif

#ifdef MSVC
#define ATOMIC_ADD(var, val) InterlockedExchangeAdd(&var, val)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_ADD(var, val) __atomic_add_fetch(&var, val, __ATOMIC_SEQ_CST)
#else
#define ATOMIC_ADD(var, val) var += val
#endif

/* Serialized fallback only; this does not synchronize concurrent callers. */
static inline int csoundCompareExchangeSerial(volatile long *value,
                                              long desired, long expected)
{
  if (*value != expected)
    return 1;
  *value = desired;
  return 0;
}

#if defined(MSVC)
#define ATOMIC_CMP_XCH(val, newVal, oldVal) \
  (InterlockedCompareExchange(val, newVal, oldVal) != oldVal)
#elif defined(HAVE_ATOMIC_BUILTIN)
#define ATOMIC_CMP_XCH(val, newVal, oldVal) \
  !(__atomic_compare_exchange(val, (long *) &oldVal,  &newVal, 0, \
                              __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
#else
#define ATOMIC_CMP_XCH(val, newVal, oldVal) \
  csoundCompareExchangeSerial(val, newVal, oldVal)
#endif

#if defined(WIN32)
typedef int32_t spin_lock_t;
#define SPINLOCK_INIT 0

#elif defined(MACOSX)
#if MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_X_VERSION_10_12
#include <os/lock.h>
typedef struct os_unfair_lock_s spin_lock_t;
#define SPINLOCK_INIT {0}
#else
#include <libkern/OSAtomic.h>
typedef int32_t spin_lock_t;
#define SPINLOCK_INIT 0
#endif // MAC_OS_X_VERSION_MIN_REQUIRED

#elif defined(__wasi__)
/* WASI doesn't support pthread spinlocks */
typedef int32_t spin_lock_t;
#define SPINLOCK_INIT 0
#elif defined(__GNUC__) && defined(HAVE_PTHREAD_SPIN_LOCK)
typedef pthread_spinlock_t spin_lock_t;
#ifndef PTHREAD_SPINLOCK_INITIALIZER
#define PTHREAD_SPINLOCK_INITIALIZER 0
#endif
#define SPINLOCK_INIT PTHREAD_SPINLOCK_INITIALIZER
#elif defined(__GNUC__) && defined(HAVE_ATOMIC_BUILTIN)
typedef char spin_lock_t;
#define SPINLOCK_INIT 0

#else
typedef int32_t spin_lock_t;
#define SPINLOCK_INIT 0
#endif

#if defined(MSVC) || defined(MACOSX) || \
    (defined(__GNUC__) && (defined(HAVE_PTHREAD_SPIN_LOCK) || \
                           defined(HAVE_ATOMIC_BUILTIN)))
#define CSOUND_SPINLOCK_AVAILABLE 1
#else
#define CSOUND_SPINLOCK_AVAILABLE 0
#endif

#if (defined(__MACH__) || defined(ANDROID) || defined(NACL) \
  || defined(__CYGWIN__) || defined(__HAIKU__))
#include <pthread.h>
#define BARRIER_SERIAL_THREAD (-1)
  typedef struct {
    pthread_mutex_t mut;
    pthread_cond_t cond;
    uint32_t count, max, iteration;
  } barrier_t;
#ifndef PTHREAD_BARRIER_SERIAL_THREAD
#define pthread_barrier_t barrier_t
#endif /* PTHREAD_BARRIER_SERIAL_THREAd */
#endif /* __MACH__ */


/* The ignore_value() macro is taken from GNULIB ignore-value.h,
   licensed under the terms of the LGPLv2+
   Normally casting an expression to void discards its value, but GCC
   versions 3.4 and newer have __attribute__ ((__warn_unused_result__))
   which may cause unwanted diagnostics in that case.  Use __typeof__
   and __extension__ to work around the problem, if the workaround is
   known to be needed.  */
#if 3 < __GNUC__ + (4 <= __GNUC_MINOR__)
# define ignore_value(x) \
    (__extension__ ({ __typeof__ (x) __x = (x); (void) __x; }))
#else
# define ignore_value(x) ((void) (x))
#endif

#if defined(_WIN32) || defined(_WIN64)
# define strtok_r strtok_s
#endif

#if defined(__unix) || defined(__unix__) || defined(__MACH__)
#  ifdef HAVE_SYS_TIME_H
#    include <sys/time.h>
#  endif
#  ifdef HAVE_SYS_TYPES_H
#    include <sys/types.h>
#  endif
#  ifdef HAVE_TERMIOS_H
#    include <termios.h>
#  endif
#elif defined(WIN32)
#  include <conio.h>
#endif

#ifdef USE_DOUBLE
#  define CS_FLOAT_INT_TYPE int64_t
#else
#  define CS_FLOAT_INT_TYPE int32_t
#endif

/* CS7 source compatibility: use the CS_FLOAT names in new code. */
#define MYFLT2LONG CS_FLOAT2LONG
#define MYFLT2LRND CS_FLOAT2LRND
#define MYFLT2LONG64 CS_FLOAT2LONG64
#define MYFLT2LRND64 CS_FLOAT2LRND64
#define MYFLT2UINT64 CS_FLOAT2UINT64
#define MYFLT_INT_TYPE CS_FLOAT_INT_TYPE
#define csoundUndenormalizeMYFLT csoundUndenormalizeCsFloat

#endif  /* CSOUND_SYSDEP_H */
