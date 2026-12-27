/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2023-2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io CUtil.
 *
 * Ghoti.io CUtil is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io CUtil is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 * Atomic operations.  See atomic.h for the contract and for why there is only
 * one memory ordering.
 *
 * GCC and Clang use the `__atomic_*` builtins rather than `<stdatomic.h>`,
 * because those operate on **ordinary** objects.  That is what lets the public
 * types be plain structs a C++ consumer can include: `_Atomic` is not a C++
 * type and `<stdatomic.h>` is not a C++ header, so a type spelled with either
 * could not appear in a header this suite's tests include.
 *
 * MSVC has no such builtins in C mode and uses the Interlocked family.
 */

#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/atomic.h>
#include <ghoti.io/cutil/mutex.h>

#if defined(_MSC_VER) && !defined(__clang__)

#include <windows.h>

// Interlocked operates on LONG and LONG64.  Every cast below is between
// same-width integer types, checked by the static assertions here rather than
// assumed: a silent width mismatch would make the operation non-atomic on
// exactly the platform this library's own gates do not compile for.
typedef char gcu_atomic_check_long[sizeof(LONG) == sizeof(int32_t) ? 1 : -1];
typedef char gcu_atomic_check_ptr[sizeof(PVOID) == sizeof(void *) ? 1 : -1];

// There is no Interlocked "load".  A compare-exchange against zero returns
// the current value and writes only if it was already zero, i.e. writes the
// value it already had -- so it reads atomically with a full barrier.  A
// plain volatile read would be adequate on x86 and wrong on ARM.
#define GCU_ATOMIC_LOAD32(p)  InterlockedCompareExchange((volatile LONG *)(p), 0, 0)
#define GCU_ATOMIC_LOAD64(p)  InterlockedCompareExchange64((volatile LONG64 *)(p), 0, 0)

void gcu_atomic_int_init(GCU_Atomic_Int * atomic, int32_t value) {
  atomic->value = value;
}

int32_t gcu_atomic_int_load(const GCU_Atomic_Int * atomic) {
  return (int32_t)GCU_ATOMIC_LOAD32(&atomic->value);
}

void gcu_atomic_int_store(GCU_Atomic_Int * atomic, int32_t value) {
  InterlockedExchange((volatile LONG *)&atomic->value, (LONG)value);
}

int32_t gcu_atomic_int_exchange(GCU_Atomic_Int * atomic, int32_t value) {
  return (int32_t)InterlockedExchange((volatile LONG *)&atomic->value,
      (LONG)value);
}

int32_t gcu_atomic_int_fetch_add(GCU_Atomic_Int * atomic, int32_t addend) {
  return (int32_t)InterlockedExchangeAdd((volatile LONG *)&atomic->value,
      (LONG)addend);
}

int32_t gcu_atomic_int_fetch_sub(GCU_Atomic_Int * atomic, int32_t subtrahend) {
  // Negating in the unsigned domain: -INT32_MIN overflows a signed int32 and
  // is undefined, and a subtract-by-INT32_MIN is a legitimate call.
  uint32_t negated = 0u - (uint32_t)subtrahend;
  return (int32_t)InterlockedExchangeAdd((volatile LONG *)&atomic->value,
      (LONG)negated);
}

bool gcu_atomic_int_compare_exchange(GCU_Atomic_Int * atomic,
    int32_t * expected, int32_t desired) {
  LONG found = InterlockedCompareExchange((volatile LONG *)&atomic->value,
      (LONG)desired, (LONG)*expected);
  if ((int32_t)found == *expected) {
    return true;
  }
  *expected = (int32_t)found;
  return false;
}

void gcu_atomic_size_init(GCU_Atomic_Size * atomic, size_t value) {
  atomic->value = value;
}

size_t gcu_atomic_size_load(const GCU_Atomic_Size * atomic) {
  return (size_t)GCU_ATOMIC_LOAD64(&atomic->value);
}

void gcu_atomic_size_store(GCU_Atomic_Size * atomic, size_t value) {
  InterlockedExchange64((volatile LONG64 *)&atomic->value, (LONG64)value);
}

size_t gcu_atomic_size_exchange(GCU_Atomic_Size * atomic, size_t value) {
  return (size_t)InterlockedExchange64((volatile LONG64 *)&atomic->value,
      (LONG64)value);
}

size_t gcu_atomic_size_fetch_add(GCU_Atomic_Size * atomic, size_t addend) {
  return (size_t)InterlockedExchangeAdd64((volatile LONG64 *)&atomic->value,
      (LONG64)addend);
}

size_t gcu_atomic_size_fetch_sub(GCU_Atomic_Size * atomic, size_t subtrahend) {
  size_t negated = (size_t)0 - subtrahend;
  return (size_t)InterlockedExchangeAdd64((volatile LONG64 *)&atomic->value,
      (LONG64)negated);
}

bool gcu_atomic_size_compare_exchange(GCU_Atomic_Size * atomic,
    size_t * expected, size_t desired) {
  LONG64 found = InterlockedCompareExchange64((volatile LONG64 *)&atomic->value,
      (LONG64)desired, (LONG64)*expected);
  if ((size_t)found == *expected) {
    return true;
  }
  *expected = (size_t)found;
  return false;
}

void gcu_atomic_ptr_init(GCU_Atomic_Ptr * atomic, void * value) {
  atomic->value = value;
}

void * gcu_atomic_ptr_load(const GCU_Atomic_Ptr * atomic) {
  return InterlockedCompareExchangePointer((PVOID volatile *)&atomic->value,
      NULL, NULL);
}

void gcu_atomic_ptr_store(GCU_Atomic_Ptr * atomic, void * value) {
  InterlockedExchangePointer((PVOID volatile *)&atomic->value, value);
}

void * gcu_atomic_ptr_exchange(GCU_Atomic_Ptr * atomic, void * value) {
  return InterlockedExchangePointer((PVOID volatile *)&atomic->value, value);
}

bool gcu_atomic_ptr_compare_exchange(GCU_Atomic_Ptr * atomic,
    void ** expected, void * desired) {
  PVOID found = InterlockedCompareExchangePointer(
      (PVOID volatile *)&atomic->value, desired, *expected);
  if (found == *expected) {
    return true;
  }
  *expected = found;
  return false;
}

void gcu_atomic_flag_init(GCU_Atomic_Flag * flag) {
  flag->value = 0;
}

bool gcu_atomic_flag_test_and_set(GCU_Atomic_Flag * flag) {
  return InterlockedExchange((volatile LONG *)&flag->value, 1) != 0;
}

bool gcu_atomic_flag_load(const GCU_Atomic_Flag * flag) {
  return GCU_ATOMIC_LOAD32(&flag->value) != 0;
}

void gcu_atomic_flag_clear(GCU_Atomic_Flag * flag) {
  InterlockedExchange((volatile LONG *)&flag->value, 0);
}


//-----------------------------------------------------------------------------
// Fixed-width atomics on an address (MSVC)
//-----------------------------------------------------------------------------

// The Interlocked operations are lock-free on every target MSVC builds cutil
// for; anything else is refused here rather than built with a lock nobody
// asked for.
#if !defined(_M_IX86) && !defined(_M_X64) && !defined(_M_ARM64)
#error "cutil's atomics are lock-free only on x86, x64 and ARM64 under MSVC"
#endif

// Interlocked has no plain load or store with an ordering; a stronger
// ordering is always a correct one. A sequentially consistent or acquire load
// is a compare-exchange that never changes the value, and a release store an
// exchange. A relaxed access of up to 32 bits is __iso_volatile_*, which
// never tears an aligned element; at 64 bits it is a compare-exchange, since
// x86 reads a 64-bit volatile in two halves.
#define GCU_MSVC_WIDTH(W, T, SUF, LOADV, STOREV) \
  uint##W##_t gcu_atomic_load_u##W(const uint##W##_t * address) { \
    return (uint##W##_t)_InterlockedCompareExchange##SUF((volatile T *)(size_t)address, 0, 0); \
  } \
  void gcu_atomic_store_u##W(uint##W##_t * address, uint##W##_t value) { \
    (void)_InterlockedExchange##SUF((volatile T *)address, (T)value); \
  } \
  uint##W##_t gcu_atomic_exchange_u##W(uint##W##_t * address, uint##W##_t value) { \
    return (uint##W##_t)_InterlockedExchange##SUF((volatile T *)address, (T)value); \
  } \
  uint##W##_t gcu_atomic_fetch_add_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return (uint##W##_t)_InterlockedExchangeAdd##SUF((volatile T *)address, (T)operand); \
  } \
  uint##W##_t gcu_atomic_fetch_sub_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return (uint##W##_t)_InterlockedExchangeAdd##SUF((volatile T *)address, \
        (T)(uint##W##_t)(0u - operand)); \
  } \
  uint##W##_t gcu_atomic_fetch_and_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return (uint##W##_t)_InterlockedAnd##SUF((volatile T *)address, (T)operand); \
  } \
  uint##W##_t gcu_atomic_fetch_or_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return (uint##W##_t)_InterlockedOr##SUF((volatile T *)address, (T)operand); \
  } \
  uint##W##_t gcu_atomic_fetch_xor_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return (uint##W##_t)_InterlockedXor##SUF((volatile T *)address, (T)operand); \
  } \
  bool gcu_atomic_compare_exchange_u##W(uint##W##_t * address, \
      uint##W##_t * expected, uint##W##_t desired) { \
    uint##W##_t found = (uint##W##_t)_InterlockedCompareExchange##SUF( \
        (volatile T *)address, (T)desired, (T)*expected); \
    if (found == *expected) { \
      return true; \
    } \
    *expected = found; \
    return false; \
  } \
  uint##W##_t gcu_atomic_load_relaxed_u##W(const uint##W##_t * address) { \
    return (uint##W##_t)LOADV; \
  } \
  void gcu_atomic_store_relaxed_u##W(uint##W##_t * address, uint##W##_t value) { \
    STOREV; \
  } \
  uint##W##_t gcu_atomic_load_acquire_u##W(const uint##W##_t * address) { \
    return gcu_atomic_load_u##W(address); \
  } \
  void gcu_atomic_store_release_u##W(uint##W##_t * address, uint##W##_t value) { \
    gcu_atomic_store_u##W(address, value); \
  }

GCU_MSVC_WIDTH(8, char, 8,
    __iso_volatile_load8((const volatile __int8 *)address),
    __iso_volatile_store8((volatile __int8 *)address, (__int8)value))
GCU_MSVC_WIDTH(16, short, 16,
    __iso_volatile_load16((const volatile __int16 *)address),
    __iso_volatile_store16((volatile __int16 *)address, (__int16)value))
GCU_MSVC_WIDTH(32, long, ,
    __iso_volatile_load32((const volatile __int32 *)address),
    __iso_volatile_store32((volatile __int32 *)address, (__int32)value))
GCU_MSVC_WIDTH(64, __int64, 64,
    gcu_atomic_load_u64(address),
    (void)gcu_atomic_exchange_u64(address, value))

bool gcu_atomic_is_lock_free(size_t width) {
  return width == 1 || width == 2 || width == 4 || width == 8;
}

#else

// __atomic_* rather than <stdatomic.h>: these operate on ordinary objects, so
// the public types stay plain structs that a C++ translation unit can include.
// See the file comment.
#define GCU_SEQ __ATOMIC_SEQ_CST

// The builtins take a non-const pointer even for a load, and a load of a
// const object is a reasonable thing for a caller to want -- so the const is
// cast away here, in one place, rather than removed from the public
// signatures. The object is not modified.
#define GCU_UNCONST(T, p) ((T *)(size_t)(const void *)(p))

void gcu_atomic_int_init(GCU_Atomic_Int * atomic, int32_t value) {
  atomic->value = value;
}

int32_t gcu_atomic_int_load(const GCU_Atomic_Int * atomic) {
  return __atomic_load_n(GCU_UNCONST(int32_t, &atomic->value), GCU_SEQ);
}

void gcu_atomic_int_store(GCU_Atomic_Int * atomic, int32_t value) {
  __atomic_store_n(&atomic->value, value, GCU_SEQ);
}

int32_t gcu_atomic_int_exchange(GCU_Atomic_Int * atomic, int32_t value) {
  return __atomic_exchange_n(&atomic->value, value, GCU_SEQ);
}

int32_t gcu_atomic_int_fetch_add(GCU_Atomic_Int * atomic, int32_t addend) {
  return __atomic_fetch_add(&atomic->value, addend, GCU_SEQ);
}

int32_t gcu_atomic_int_fetch_sub(GCU_Atomic_Int * atomic, int32_t subtrahend) {
  return __atomic_fetch_sub(&atomic->value, subtrahend, GCU_SEQ);
}

bool gcu_atomic_int_compare_exchange(GCU_Atomic_Int * atomic,
    int32_t * expected, int32_t desired) {
  // weak=false: a spurious failure would be correct for a caller looping on
  // the result and a silent defect for one that is not, and this API does not
  // force a loop.
  return __atomic_compare_exchange_n(&atomic->value, expected, desired,
      false, GCU_SEQ, GCU_SEQ);
}

void gcu_atomic_size_init(GCU_Atomic_Size * atomic, size_t value) {
  atomic->value = value;
}

size_t gcu_atomic_size_load(const GCU_Atomic_Size * atomic) {
  return __atomic_load_n(GCU_UNCONST(size_t, &atomic->value), GCU_SEQ);
}

void gcu_atomic_size_store(GCU_Atomic_Size * atomic, size_t value) {
  __atomic_store_n(&atomic->value, value, GCU_SEQ);
}

size_t gcu_atomic_size_exchange(GCU_Atomic_Size * atomic, size_t value) {
  return __atomic_exchange_n(&atomic->value, value, GCU_SEQ);
}

size_t gcu_atomic_size_fetch_add(GCU_Atomic_Size * atomic, size_t addend) {
  return __atomic_fetch_add(&atomic->value, addend, GCU_SEQ);
}

size_t gcu_atomic_size_fetch_sub(GCU_Atomic_Size * atomic,
    size_t subtrahend) {
  return __atomic_fetch_sub(&atomic->value, subtrahend, GCU_SEQ);
}

bool gcu_atomic_size_compare_exchange(GCU_Atomic_Size * atomic,
    size_t * expected, size_t desired) {
  return __atomic_compare_exchange_n(&atomic->value, expected, desired,
      false, GCU_SEQ, GCU_SEQ);
}

void gcu_atomic_ptr_init(GCU_Atomic_Ptr * atomic, void * value) {
  atomic->value = value;
}

void * gcu_atomic_ptr_load(const GCU_Atomic_Ptr * atomic) {
  return __atomic_load_n(GCU_UNCONST(void *, &atomic->value), GCU_SEQ);
}

void gcu_atomic_ptr_store(GCU_Atomic_Ptr * atomic, void * value) {
  __atomic_store_n(&atomic->value, value, GCU_SEQ);
}

void * gcu_atomic_ptr_exchange(GCU_Atomic_Ptr * atomic, void * value) {
  return __atomic_exchange_n(&atomic->value, value, GCU_SEQ);
}

bool gcu_atomic_ptr_compare_exchange(GCU_Atomic_Ptr * atomic,
    void ** expected, void * desired) {
  return __atomic_compare_exchange_n(&atomic->value, expected, desired,
      false, GCU_SEQ, GCU_SEQ);
}

void gcu_atomic_flag_init(GCU_Atomic_Flag * flag) {
  flag->value = 0;
}

bool gcu_atomic_flag_test_and_set(GCU_Atomic_Flag * flag) {
  return __atomic_exchange_n(&flag->value, 1, GCU_SEQ) != 0;
}

bool gcu_atomic_flag_load(const GCU_Atomic_Flag * flag) {
  return __atomic_load_n(GCU_UNCONST(int32_t, &flag->value), GCU_SEQ) != 0;
}

void gcu_atomic_flag_clear(GCU_Atomic_Flag * flag) {
  __atomic_store_n(&flag->value, 0, GCU_SEQ);
}


//-----------------------------------------------------------------------------
// Fixed-width atomics on an address
//-----------------------------------------------------------------------------

// 1, 2 and 4 bytes must be lock-free: a target without them is refused. The
// compiler states it in macros (2: always lock-free), which an #if can read;
// __atomic_always_lock_free() is not a constant expression to ISO C.
#if !defined(__GCC_ATOMIC_CHAR_LOCK_FREE) || __GCC_ATOMIC_CHAR_LOCK_FREE != 2 || \
    !defined(__GCC_ATOMIC_SHORT_LOCK_FREE) || __GCC_ATOMIC_SHORT_LOCK_FREE != 2 || \
    !defined(__GCC_ATOMIC_INT_LOCK_FREE) || __GCC_ATOMIC_INT_LOCK_FREE != 2
#error "cutil needs 1, 2 and 4-byte atomics that are always lock-free"
#endif
_Static_assert(sizeof(char) == 1 && sizeof(short) == 2 && sizeof(int) == 4 &&
    sizeof(long long) == 8, "the lock-free macros name these widths");

// 8 bytes are not lock-free everywhere (32-bit PowerPC has no instruction for
// them). There the 64-bit operations take a lock. GCU_ATOMIC_FORCE_LOCKED_64
// builds that arm on any target, for the test of it.
#if defined(GCU_ATOMIC_FORCE_LOCKED_64) || \
    !defined(__GCC_ATOMIC_LLONG_LOCK_FREE) || __GCC_ATOMIC_LLONG_LOCK_FREE != 2
#define GCU_LOCKED_64 1
#else
#define GCU_LOCKED_64 0
#endif

// The builtins are given a type that says the address is aligned to the width,
// which every caller promises. A 32-bit x86 compiler takes a uint64_t pointer
// for 4-aligned, and clang then refuses the 8-byte operation as misaligned.
typedef uint8_t GCU_Whole_u8;
typedef uint16_t GCU_Whole_u16;
typedef uint32_t GCU_Whole_u32;
typedef uint64_t __attribute__((__aligned__(8))) GCU_Whole_u64;
#define GCU_WHOLE(W, address) ((GCU_Whole_u##W *)GCU_UNCONST(uint##W##_t, address))

#define GCU_FIXED_WIDTH(W) \
  uint##W##_t gcu_atomic_load_u##W(const uint##W##_t * address) { \
    return __atomic_load_n(GCU_WHOLE(W, address), GCU_SEQ); \
  } \
  void gcu_atomic_store_u##W(uint##W##_t * address, uint##W##_t value) { \
    __atomic_store_n(GCU_WHOLE(W, address), value, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_exchange_u##W(uint##W##_t * address, uint##W##_t value) { \
    return __atomic_exchange_n(GCU_WHOLE(W, address), value, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_fetch_add_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return __atomic_fetch_add(GCU_WHOLE(W, address), operand, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_fetch_sub_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return __atomic_fetch_sub(GCU_WHOLE(W, address), operand, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_fetch_and_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return __atomic_fetch_and(GCU_WHOLE(W, address), operand, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_fetch_or_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return __atomic_fetch_or(GCU_WHOLE(W, address), operand, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_fetch_xor_u##W(uint##W##_t * address, uint##W##_t operand) { \
    return __atomic_fetch_xor(GCU_WHOLE(W, address), operand, GCU_SEQ); \
  } \
  bool gcu_atomic_compare_exchange_u##W(uint##W##_t * address, \
      uint##W##_t * expected, uint##W##_t desired) { \
    return __atomic_compare_exchange_n(GCU_WHOLE(W, address), expected, desired, false, \
        GCU_SEQ, GCU_SEQ); \
  } \
  uint##W##_t gcu_atomic_load_relaxed_u##W(const uint##W##_t * address) { \
    return __atomic_load_n(GCU_WHOLE(W, address), __ATOMIC_RELAXED); \
  } \
  void gcu_atomic_store_relaxed_u##W(uint##W##_t * address, uint##W##_t value) { \
    __atomic_store_n(GCU_WHOLE(W, address), value, __ATOMIC_RELAXED); \
  } \
  uint##W##_t gcu_atomic_load_acquire_u##W(const uint##W##_t * address) { \
    return __atomic_load_n(GCU_WHOLE(W, address), __ATOMIC_ACQUIRE); \
  } \
  void gcu_atomic_store_release_u##W(uint##W##_t * address, uint##W##_t value) { \
    __atomic_store_n(GCU_WHOLE(W, address), value, __ATOMIC_RELEASE); \
  }

GCU_FIXED_WIDTH(8)
GCU_FIXED_WIDTH(16)
GCU_FIXED_WIDTH(32)

#if !GCU_LOCKED_64

GCU_FIXED_WIDTH(64)

#else

// The lock is chosen by the address, so that unrelated elements seldom share
// one. Every 64-bit operation goes through it, the relaxed ones included, and
// that is what makes each of them whole: a load cannot see half of a store.
// The locks are initialised statically, so no operation can run before them.
#define GCU_LOCKS 16u
#ifdef _WIN32
#define GCU_LOCK_INITIALIZER SRWLOCK_INIT
#else
#define GCU_LOCK_INITIALIZER PTHREAD_MUTEX_INITIALIZER
#endif
#define GCU_FOUR_LOCKS GCU_LOCK_INITIALIZER, GCU_LOCK_INITIALIZER, \
    GCU_LOCK_INITIALIZER, GCU_LOCK_INITIALIZER

static GCU_MUTEX_T locks_64[GCU_LOCKS] = {
    GCU_FOUR_LOCKS, GCU_FOUR_LOCKS, GCU_FOUR_LOCKS, GCU_FOUR_LOCKS};

// The fences on each side put a locked operation into the one order of the
// sequentially consistent ones: a lock alone is only an acquire and a release,
// which would let a later load of another object pass the store.
static GCU_MUTEX_T * lock_64(const uint64_t * address) {
  GCU_MUTEX_T * lock = &locks_64[((uintptr_t)address >> 3) % GCU_LOCKS];
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  GCU_MUTEX_LOCK(*lock);
  return lock;
}

static void unlock_64(GCU_MUTEX_T * lock) {
  GCU_MUTEX_UNLOCK(*lock);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

// One read-modify-write under the lock: `before` is what was there, and the
// value stored is `after`, an expression that may read it.
#define GCU_LOCKED_UPDATE(after) \
  GCU_MUTEX_T * lock = lock_64(address); \
  uint64_t before = *address; \
  *address = (after); \
  unlock_64(lock); \
  return before

uint64_t gcu_atomic_load_u64(const uint64_t * address) {
  GCU_MUTEX_T * lock = lock_64(address);
  uint64_t value = *address;
  unlock_64(lock);
  return value;
}

void gcu_atomic_store_u64(uint64_t * address, uint64_t value) {
  (void)gcu_atomic_exchange_u64(address, value);
}

uint64_t gcu_atomic_exchange_u64(uint64_t * address, uint64_t value) {
  GCU_LOCKED_UPDATE(value);
}

uint64_t gcu_atomic_fetch_add_u64(uint64_t * address, uint64_t operand) {
  GCU_LOCKED_UPDATE(before + operand);
}

uint64_t gcu_atomic_fetch_sub_u64(uint64_t * address, uint64_t operand) {
  GCU_LOCKED_UPDATE(before - operand);
}

uint64_t gcu_atomic_fetch_and_u64(uint64_t * address, uint64_t operand) {
  GCU_LOCKED_UPDATE(before & operand);
}

uint64_t gcu_atomic_fetch_or_u64(uint64_t * address, uint64_t operand) {
  GCU_LOCKED_UPDATE(before | operand);
}

uint64_t gcu_atomic_fetch_xor_u64(uint64_t * address, uint64_t operand) {
  GCU_LOCKED_UPDATE(before ^ operand);
}

bool gcu_atomic_compare_exchange_u64(uint64_t * address, uint64_t * expected,
    uint64_t desired) {
  GCU_MUTEX_T * lock = lock_64(address);
  uint64_t found = *address;
  bool equal = found == *expected;
  if (equal) {
    *address = desired;
  }
  unlock_64(lock);
  if (!equal) {
    *expected = found;
  }
  return equal;
}

// Taking and releasing a lock, with the fences, orders at least as much as any of these asks.
uint64_t gcu_atomic_load_relaxed_u64(const uint64_t * address) {
  return gcu_atomic_load_u64(address);
}

void gcu_atomic_store_relaxed_u64(uint64_t * address, uint64_t value) {
  gcu_atomic_store_u64(address, value);
}

uint64_t gcu_atomic_load_acquire_u64(const uint64_t * address) {
  return gcu_atomic_load_u64(address);
}

void gcu_atomic_store_release_u64(uint64_t * address, uint64_t value) {
  gcu_atomic_store_u64(address, value);
}

#endif

bool gcu_atomic_is_lock_free(size_t width) {
  return width == 1 || width == 2 || width == 4 ||
      (width == 8 && !GCU_LOCKED_64);
}

#endif
