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
 * Atomic integers, pointers and flags; fixed-width atomics on any aligned
 * address; and waiting on an address.
 *
 * For the case where one thread writes a value and others read it, and taking
 * a mutex to do so would be absurd -- a counter, a "shutting down" flag, a
 * pointer published once. Anything more structured than that wants a mutex,
 * which is easier to reason about and usually not slower.
 *
 * ## Only one ordering, deliberately (for the wrapped types)
 *
 * Every operation on the wrapped types (GCU_Atomic_Int and the rest) is
 * sequentially consistent. C11 offers six memory
 * orderings; this offers one, because the acquire/release ones are exactly as
 * fast on x86 (where they compile to the same instructions) and exactly as
 * wrong when chosen by guess, and a wrong ordering produces a bug that
 * appears on one machine and not another, under load, once.
 *
 * If you have measured that sequential consistency is your bottleneck, use
 * `<stdatomic.h>` directly and write down what you measured. That is a better
 * outcome than this file growing an `_explicit` variant of everything.
 *
 * The fixed-width family further down is the one exception, and its orderings
 * are not chosen by guess: it is the access path to memory a guest language
 * shares between threads, whose own memory model (ECMA-262 clause 29, the
 * WebAssembly threads proposal) says that an atomic operation is sequentially
 * consistent and a plain access is relaxed but never tears. It also offers
 * an acquire load and a release store, for a length or a pointer one thread
 * publishes and others read.
 *
 * ## These are function calls
 *
 * The operation is lock-free (8-byte ones only where gcu_atomic_is_lock_free(8)
 * says so); the call around it is not free. That is the
 * right trade for the uses above and the wrong one inside a hot loop, where
 * the platform's own intrinsics belong.
 *
 * ## For a value computed once, prefer once.h
 *
 * The "cache a CPU feature check in an atomic int" pattern -- which two files
 * in `compress` currently hand-roll with `<stdatomic.h>` -- is what
 * gcu_once() is for. It expresses the intent, it cannot be raced into running
 * the detection twice, and it needs no ordering decision at all.
 *
 * ## Initialise before sharing
 *
 * A value is only atomic once gcu_atomic_*_init() has run, and that call is
 * not itself atomic. Initialise it before any other thread can reach it.
 * Copying one of these types after that point does not copy atomically.
 */

#ifndef GHOTI_IO_GCU_ATOMIC_H
#define GHOTI_IO_GCU_ATOMIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ghoti.io/cutil/macros.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * An atomic 32-bit integer.
 *
 * A plain struct, not a C11 `_Atomic`: this header is included from C++,
 * where `_Atomic` does not exist and `<stdatomic.h>` is not valid. The
 * atomicity lives in the operations, in atomic.c, not in the type.
 *
 * Read and write it only through the functions below.
 */
typedef struct {
  int32_t value;   ///< Private.  Do not touch.
} GCU_Atomic_Int;

/** An atomic `size_t`, for counters and sizes. */
typedef struct {
  size_t value;    ///< Private.  Do not touch.
} GCU_Atomic_Size;

/** An atomic pointer, for publishing an object once it is fully built. */
typedef struct {
  void * value;    ///< Private.  Do not touch.
} GCU_Atomic_Ptr;

/** An atomic flag: set it, read it, clear it.  Never more than two states. */
typedef struct {
  int32_t value;   ///< Private.  Do not touch.
} GCU_Atomic_Flag;

//-----------------------------------------------------------------------------
// int32
//-----------------------------------------------------------------------------

/** Set the initial value.  Not atomic; do it before sharing. */
GCU_API void gcu_atomic_int_init(GCU_Atomic_Int * atomic, int32_t value);
/** @return The current value. */
GCU_API int32_t gcu_atomic_int_load(const GCU_Atomic_Int * atomic);
/** Replace the value. */
GCU_API void gcu_atomic_int_store(GCU_Atomic_Int * atomic, int32_t value);
/** Replace the value.  @return The value it had before. */
GCU_API int32_t gcu_atomic_int_exchange(GCU_Atomic_Int * atomic,
    int32_t value);
/** Add, wrapping on overflow.  @return The value it had before. */
GCU_API int32_t gcu_atomic_int_fetch_add(GCU_Atomic_Int * atomic,
    int32_t addend);
/** Subtract, wrapping.  @return The value it had before. */
GCU_API int32_t gcu_atomic_int_fetch_sub(GCU_Atomic_Int * atomic,
    int32_t subtrahend);
/**
 * Set to @p desired only if it currently equals @p expected.
 *
 * @param atomic The value.
 * @param expected Points to the value required; **overwritten with what was
 *   actually found** when the swap does not happen, so a retry loop can use
 *   it directly without re-reading.
 * @param desired The value to store.
 * @return true if the swap happened.
 */
GCU_API bool gcu_atomic_int_compare_exchange(GCU_Atomic_Int * atomic,
    int32_t * expected, int32_t desired);

//-----------------------------------------------------------------------------
// size_t
//-----------------------------------------------------------------------------

/** Set the initial value.  Not atomic; do it before sharing. */
GCU_API void gcu_atomic_size_init(GCU_Atomic_Size * atomic, size_t value);
/** @return The current value. */
GCU_API size_t gcu_atomic_size_load(const GCU_Atomic_Size * atomic);
/** Replace the value. */
GCU_API void gcu_atomic_size_store(GCU_Atomic_Size * atomic, size_t value);
/** Replace the value.  @return The value it had before. */
GCU_API size_t gcu_atomic_size_exchange(GCU_Atomic_Size * atomic,
    size_t value);
/** Add, wrapping on overflow.  @return The value it had before. */
GCU_API size_t gcu_atomic_size_fetch_add(GCU_Atomic_Size * atomic,
    size_t addend);
/** Subtract, wrapping.  @return The value it had before. */
GCU_API size_t gcu_atomic_size_fetch_sub(GCU_Atomic_Size * atomic,
    size_t subtrahend);
/** As gcu_atomic_int_compare_exchange(), for `size_t`. */
GCU_API bool gcu_atomic_size_compare_exchange(GCU_Atomic_Size * atomic,
    size_t * expected, size_t desired);

//-----------------------------------------------------------------------------
// pointer
//-----------------------------------------------------------------------------

/** Set the initial value.  Not atomic; do it before sharing. */
GCU_API void gcu_atomic_ptr_init(GCU_Atomic_Ptr * atomic, void * value);
/** @return The current value. */
GCU_API void * gcu_atomic_ptr_load(const GCU_Atomic_Ptr * atomic);
/** Replace the value. */
GCU_API void gcu_atomic_ptr_store(GCU_Atomic_Ptr * atomic, void * value);
/** Replace the value.  @return The value it had before. */
GCU_API void * gcu_atomic_ptr_exchange(GCU_Atomic_Ptr * atomic, void * value);
/** As gcu_atomic_int_compare_exchange(), for a pointer. */
GCU_API bool gcu_atomic_ptr_compare_exchange(GCU_Atomic_Ptr * atomic,
    void ** expected, void * desired);

//-----------------------------------------------------------------------------
// flag
//-----------------------------------------------------------------------------

/** Clear the flag.  Not atomic; do it before sharing. */
GCU_API void gcu_atomic_flag_init(GCU_Atomic_Flag * flag);
/**
 * Set the flag and report what it was.
 *
 * The primitive every other lock is built from: exactly one of the threads
 * racing here sees false.
 *
 * @return true if it was already set.
 */
GCU_API bool gcu_atomic_flag_test_and_set(GCU_Atomic_Flag * flag);
/** @return Whether the flag is set, without changing it. */
GCU_API bool gcu_atomic_flag_load(const GCU_Atomic_Flag * flag);
/** Clear the flag. */
GCU_API void gcu_atomic_flag_clear(GCU_Atomic_Flag * flag);

//-----------------------------------------------------------------------------
// Fixed-width atomics on an address
//-----------------------------------------------------------------------------

/*
 * Each operation below exists for W = 8, 16, 32 and 64, on a plain `uintW_t`
 * at any address aligned to its width -- an element of a byte buffer that
 * several threads share, which is why these take an address rather than a
 * wrapper type. A misaligned address is undefined, as the hardware makes it;
 * it is not checked. A signed element converts to and from its unsigned type
 * exactly.
 *
 * Sequentially consistent:
 *
 *   uintW_t gcu_atomic_load_uW(const uintW_t * address);
 *   void    gcu_atomic_store_uW(uintW_t * address, uintW_t value);
 *   uintW_t gcu_atomic_exchange_uW(uintW_t * address, uintW_t value);
 *   uintW_t gcu_atomic_fetch_add_uW(uintW_t * address, uintW_t operand);
 *   uintW_t gcu_atomic_fetch_sub_uW(uintW_t * address, uintW_t operand);
 *   uintW_t gcu_atomic_fetch_and_uW(uintW_t * address, uintW_t operand);
 *   uintW_t gcu_atomic_fetch_or_uW(uintW_t * address, uintW_t operand);
 *   uintW_t gcu_atomic_fetch_xor_uW(uintW_t * address, uintW_t operand);
 *   bool    gcu_atomic_compare_exchange_uW(uintW_t * address,
 *               uintW_t * expected, uintW_t desired);
 *
 * Exchange and the fetch operations return the value before; add and subtract
 * wrap. Compare-exchange is strong (it fails only when the value differs) and,
 * when it fails, writes the value it found into `*expected`, as
 * gcu_atomic_int_compare_exchange() does.
 *
 * Never torn, with a weaker ordering:
 *
 *   uintW_t gcu_atomic_load_relaxed_uW(const uintW_t * address);
 *   void    gcu_atomic_store_relaxed_uW(uintW_t * address, uintW_t value);
 *   uintW_t gcu_atomic_load_acquire_uW(const uintW_t * address);
 *   void    gcu_atomic_store_release_uW(uintW_t * address, uintW_t value);
 *
 * A relaxed access reads or writes the whole element at once -- another
 * thread sees the old value or the new one, never a mix -- and orders nothing
 * else. An acquire load sees everything the thread that made the value did
 * before its release store of it.
 */
#define GCU_ATOMIC_DECLARE_WIDTH(W) \
  GCU_API uint##W##_t gcu_atomic_load_u##W(const uint##W##_t * address); \
  GCU_API void gcu_atomic_store_u##W(uint##W##_t * address, uint##W##_t value); \
  GCU_API uint##W##_t gcu_atomic_exchange_u##W(uint##W##_t * address, uint##W##_t value); \
  GCU_API uint##W##_t gcu_atomic_fetch_add_u##W(uint##W##_t * address, uint##W##_t operand); \
  GCU_API uint##W##_t gcu_atomic_fetch_sub_u##W(uint##W##_t * address, uint##W##_t operand); \
  GCU_API uint##W##_t gcu_atomic_fetch_and_u##W(uint##W##_t * address, uint##W##_t operand); \
  GCU_API uint##W##_t gcu_atomic_fetch_or_u##W(uint##W##_t * address, uint##W##_t operand); \
  GCU_API uint##W##_t gcu_atomic_fetch_xor_u##W(uint##W##_t * address, uint##W##_t operand); \
  GCU_API bool gcu_atomic_compare_exchange_u##W(uint##W##_t * address, \
      uint##W##_t * expected, uint##W##_t desired); \
  GCU_API uint##W##_t gcu_atomic_load_relaxed_u##W(const uint##W##_t * address); \
  GCU_API void gcu_atomic_store_relaxed_u##W(uint##W##_t * address, uint##W##_t value); \
  GCU_API uint##W##_t gcu_atomic_load_acquire_u##W(const uint##W##_t * address); \
  GCU_API void gcu_atomic_store_release_u##W(uint##W##_t * address, uint##W##_t value);

GCU_ATOMIC_DECLARE_WIDTH(8)
GCU_ATOMIC_DECLARE_WIDTH(16)
GCU_ATOMIC_DECLARE_WIDTH(32)
GCU_ATOMIC_DECLARE_WIDTH(64)

/**
 * Whether atomics of a width are lock-free.
 *
 * 1, 2 and 4-byte atomics are lock-free on every target cutil builds for. 8-byte
 * atomics are too wherever the processor has them; where it has none (32-bit
 * PowerPC is one) they take a lock inside cutil, and this answers false for 8.
 * A lock-free operation is one a thread stopped part-way through cannot leave
 * half done for another, which is what memory shared with a guest needs.
 *
 * Where 8 bytes are locked, every `_u64` operation is still atomic, never torn
 * and ordered at least as strongly as its name says, but only against the other
 * `_u64` operations of cutil: an access to the same element made any other way
 * (the compiler's `__atomic_*`, `<stdatomic.h>`, an 8-byte load by hand) does
 * not take the lock. The operations are then not async-signal-safe, and a child
 * of fork() must not use them if another thread may have been inside one.
 *
 * @param width The width in bytes.
 * @return true for 1, 2 and 4, and for 8 where 8 bytes are lock-free; false for
 *   any other width.
 */
GCU_API bool gcu_atomic_is_lock_free(size_t width);

//-----------------------------------------------------------------------------
// Waiting on an address
//-----------------------------------------------------------------------------

/** What gcu_atomic_wait_u32() and gcu_atomic_wait_u64() report. */
typedef enum {
  /** Woken by a notify -- or spuriously, so re-read the value. */
  GCU_ATOMIC_WAIT_WOKEN = 0,
  /** The value was not the one expected on entry; nothing slept. */
  GCU_ATOMIC_WAIT_NOT_EQUAL,
  /** The timeout passed with the value still the one expected. */
  GCU_ATOMIC_WAIT_TIMED_OUT
} GCU_Atomic_Wait;

/**
 * Sleep while a 32-bit value equals @p expected, until a notify on its
 * address or the timeout.
 *
 * The check and the sleep are one step with respect to a notify: a thread
 * that stores a new value and then notifies the address either finds this
 * one asleep and wakes it, or this one sees the new value and does not sleep.
 * A wake can be spurious, as a condition variable's can, so a caller loops on
 * its own condition. Waits are private to the process.
 *
 * Linux uses a futex, Windows `WaitOnAddress` (Windows 8 and later), and other
 * platforms a table of mutexes and condition variables hashed by address.
 *
 * @param address The value, aligned to 4.
 * @param expected The value to sleep on.
 * @param timeout_ns The longest to sleep, in nanoseconds; negative waits
 *   for ever and zero only checks.
 * @return ::GCU_ATOMIC_WAIT_NOT_EQUAL, ::GCU_ATOMIC_WAIT_WOKEN or
 *   ::GCU_ATOMIC_WAIT_TIMED_OUT.
 */
GCU_API GCU_Atomic_Wait gcu_atomic_wait_u32(const uint32_t * address,
    uint32_t expected, int64_t timeout_ns);

/**
 * As gcu_atomic_wait_u32(), for a 64-bit value.
 *
 * Linux has no 64-bit futex, so there this uses the hashed table too.
 *
 * @param address The value, aligned to 8.
 * @param expected The value to sleep on.
 * @param timeout_ns As for gcu_atomic_wait_u32().
 * @return As for gcu_atomic_wait_u32().
 */
GCU_API GCU_Atomic_Wait gcu_atomic_wait_u64(const uint64_t * address,
    uint64_t expected, int64_t timeout_ns);

/**
 * Wake at least one thread waiting on @p address, if any is.
 *
 * Others may wake too, and see a spurious wake. Store the new value before
 * notifying. Nothing happens when nobody waits.
 *
 * @param address The address waited on, of either width.
 */
GCU_API void gcu_atomic_notify_one(const void * address);

/**
 * Wake every thread waiting on @p address.
 *
 * @param address The address waited on, of either width.
 */
GCU_API void gcu_atomic_notify_all(const void * address);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCU_ATOMIC_H
