/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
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
 * Waiting on an address.  See atomic.h for the contract.
 *
 * One mechanism per platform, each behind its own condition:
 *
 * - Windows: `WaitOnAddress`, for both widths.
 * - Linux: a futex for a 32-bit value. Linux has no 64-bit futex, so a 64-bit
 *   value uses the parking lot.
 * - Everything else (macOS, the BSDs): the parking lot for both widths.
 *
 * The parking lot is a fixed table of buckets hashed by address, each a
 * mutex, a condition variable and a count of the threads waiting in it. A
 * waiter counts itself in and then re-reads the value under the bucket's
 * mutex, so the read and the sleep are one step to a notifier, which takes the
 * same mutex to broadcast. The notifier skips the mutex when the count is
 * zero, which is safe because the count increment and the caller's store of
 * the new value are both sequentially consistent: either the notifier sees
 * the waiter, or the waiter sees the new value. A broadcast wakes every
 * waiter in the bucket, including ones on other addresses that hash there,
 * which the contract allows (a spurious wake).
 */

// clock_gettime() and CLOCK_MONOTONIC need 199309L; -std=c17 hides them.
// syscall() (the futex) needs _DEFAULT_SOURCE on glibc.
#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L
#ifdef __linux__
#define _DEFAULT_SOURCE
#endif
#endif

#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/atomic.h>

#include <limits.h>
#include <stdint.h>

#ifdef _WIN32

#include <windows.h>

// The longest single WaitOnAddress, in milliseconds: anything at or above
// INFINITE would mean for ever.
#define GCU_WAIT_MAX_MS ((DWORD)(INFINITE - 1u))

static GCU_Atomic_Wait wait_windows(const void * address, const void * expected,
    size_t size, int64_t timeout_ns) {
  ULONGLONG deadline = 0;
  if (timeout_ns > 0) {
    // Whole milliseconds, rounded up: a wait never ends early.
    ULONGLONG ms = (ULONGLONG)(timeout_ns / 1000000) + (timeout_ns % 1000000 != 0);
    deadline = GetTickCount64() + ms;
  }
  for (;;) {
    DWORD ms = INFINITE;
    if (timeout_ns == 0) {
      return GCU_ATOMIC_WAIT_TIMED_OUT;
    }
    if (timeout_ns > 0) {
      ULONGLONG now = GetTickCount64();
      if (now >= deadline) {
        return GCU_ATOMIC_WAIT_TIMED_OUT;
      }
      ULONGLONG left = deadline - now;
      ms = left > GCU_WAIT_MAX_MS ? GCU_WAIT_MAX_MS : (DWORD)left;
    }
    if (WaitOnAddress((volatile VOID *)(size_t)address, (PVOID)(size_t)expected,
            size, ms)) {
      return GCU_ATOMIC_WAIT_WOKEN; // or the value had changed: a re-read says
    }
    if (GetLastError() != ERROR_TIMEOUT) {
      return GCU_ATOMIC_WAIT_WOKEN; // treated as spurious: the caller re-reads
    }
    if (timeout_ns < 0) {
      continue; // a capped wait in an unbounded one
    }
  }
}

GCU_Atomic_Wait gcu_atomic_wait_u32(const uint32_t * address,
    uint32_t expected, int64_t timeout_ns) {
  if (gcu_atomic_load_u32(address) != expected) {
    return GCU_ATOMIC_WAIT_NOT_EQUAL;
  }
  return wait_windows(address, &expected, sizeof expected, timeout_ns);
}

GCU_Atomic_Wait gcu_atomic_wait_u64(const uint64_t * address,
    uint64_t expected, int64_t timeout_ns) {
  if (gcu_atomic_load_u64(address) != expected) {
    return GCU_ATOMIC_WAIT_NOT_EQUAL;
  }
  return wait_windows(address, &expected, sizeof expected, timeout_ns);
}

void gcu_atomic_notify_one(const void * address) {
  WakeByAddressSingle((PVOID)(size_t)address);
}

void gcu_atomic_notify_all(const void * address) {
  WakeByAddressAll((PVOID)(size_t)address);
}

#else // not Windows: the parking lot, and on Linux the futex

#include <errno.h>
#include <time.h>
#include <ghoti.io/cutil/cond.h>
#include <ghoti.io/cutil/mutex.h>
#include <ghoti.io/cutil/once.h>

#ifdef __linux__
#include <linux/futex.h>
#include <linux/time_types.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#define GCU_PARK_BUCKETS 64u

typedef struct {
  GCU_MUTEX_T mutex;
  GCU_Cond cond;
  uint32_t waiters;   // threads in this bucket's wait, read without the mutex
} Bucket;

static Bucket buckets[GCU_PARK_BUCKETS];
static GCU_Once buckets_once = GCU_ONCE_INIT;
// Set (sequentially consistent) once every bucket exists. A notifier reads
// it before anything else: zero means nobody has ever parked.
static uint32_t buckets_ready;

static void buckets_create(void) {
  for (size_t i = 0; i < GCU_PARK_BUCKETS; i++) {
    if (GCU_MUTEX_CREATE(buckets[i].mutex) != 0 ||
        gcu_cond_create(&buckets[i].cond) != 0) {
      return; // never ready: every wait returns at once, a spurious wake
    }
  }
  gcu_atomic_store_u32(&buckets_ready, 1);
}

static Bucket * bucket_of(const void * address) {
  // The low bits of an aligned address are zero; a multiplicative hash
  // spreads the rest over the table.
  uint64_t a = (uint64_t)(uintptr_t)address;
  return &buckets[(size_t)((a * UINT64_C(0x9E3779B97F4A7C15)) >> 58) % GCU_PARK_BUCKETS];
}

static int64_t monotonic_ns(void) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
    return 0;
  }
  return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

// Whether the value at `address` still equals `expected`, read sequentially
// consistently.
static bool still(const void * address, uint64_t expected, size_t size) {
  return size == 4
      ? gcu_atomic_load_u32((const uint32_t *)address) == (uint32_t)expected
      : gcu_atomic_load_u64((const uint64_t *)address) == expected;
}

static GCU_Atomic_Wait park(const void * address, uint64_t expected,
    size_t size, int64_t timeout_ns) {
  if (!still(address, expected, size)) {
    return GCU_ATOMIC_WAIT_NOT_EQUAL;
  }
  if (timeout_ns == 0) {
    return GCU_ATOMIC_WAIT_TIMED_OUT;
  }
  gcu_once(&buckets_once, buckets_create);
  if (gcu_atomic_load_u32(&buckets_ready) == 0) {
    return GCU_ATOMIC_WAIT_WOKEN; // no table: a spurious wake, re-read
  }
  int64_t deadline = timeout_ns > 0 ? monotonic_ns() + timeout_ns : 0;
  Bucket * b = bucket_of(address);
  (void)gcu_atomic_fetch_add_u32(&b->waiters, 1);
  GCU_MUTEX_LOCK(b->mutex);
  GCU_Atomic_Wait result;
  if (!still(address, expected, size)) {
    result = GCU_ATOMIC_WAIT_NOT_EQUAL;
  } else if (timeout_ns < 0) {
    // A failure is reported as a wake too: the caller re-reads either way.
    (void)gcu_cond_wait(&b->cond, &b->mutex);
    result = GCU_ATOMIC_WAIT_WOKEN;
  } else {
    result = GCU_ATOMIC_WAIT_WOKEN;
    for (;;) {
      int64_t left = deadline - monotonic_ns();
      if (left <= 0) {
        result = GCU_ATOMIC_WAIT_TIMED_OUT;
        break;
      }
      // Whole milliseconds, rounded up, so a wait never ends early.
      int64_t ms = left / 1000000 + (left % 1000000 != 0);
      int r = gcu_cond_timedwait(&b->cond, &b->mutex,
          ms > INT_MAX ? INT_MAX : (int)ms);
      if (r != GCU_COND_TIMEDOUT) {
        break; // woken, or a failure, which a caller treats as spurious
      }
    }
  }
  GCU_MUTEX_UNLOCK(b->mutex);
  (void)gcu_atomic_fetch_sub_u32(&b->waiters, 1);
  return result;
}

static void unpark(const void * address) {
  if (gcu_atomic_load_u32(&buckets_ready) == 0) {
    return; // nobody has ever parked
  }
  Bucket * b = bucket_of(address);
  if (gcu_atomic_load_u32(&b->waiters) == 0) {
    return;
  }
  GCU_MUTEX_LOCK(b->mutex);
  (void)gcu_cond_broadcast(&b->cond);
  GCU_MUTEX_UNLOCK(b->mutex);
}

#ifdef __linux__

// Threads in a futex wait, so a notify with none skips the system call. The
// same Dekker argument as the parking lot's count.
static uint32_t futex_waiters;

// A relative wait of `timeout_ns`, or none when it is negative. The kernel's
// timespec is used rather than the C library's: a 32-bit library may give
// `time_t` 64 bits while SYS_futex still reads two longs, which makes a wait
// end early. So a 32-bit build asks for futex_time64, and falls back to the
// old call only on a kernel that predates it.
static long futex(const uint32_t * address, int op, uint32_t value,
    int64_t timeout_ns) {
  const int64_t seconds = timeout_ns / 1000000000;
  const int64_t nanoseconds = timeout_ns % 1000000000;
#ifdef SYS_futex_time64
  struct __kernel_timespec wide = {seconds, nanoseconds};
  long r = syscall(SYS_futex_time64, address, op, value,
      timeout_ns < 0 ? NULL : &wide, NULL, 0);
#ifdef SYS_futex
  if (r != -1 || errno != ENOSYS) {
    return r;
  }
#else
  return r;
#endif
#endif
#ifdef SYS_futex
  struct __kernel_old_timespec narrow = {
      seconds > LONG_MAX ? LONG_MAX : (long)seconds, (long)nanoseconds};
  return syscall(SYS_futex, address, op, value,
      timeout_ns < 0 ? NULL : &narrow, NULL, 0);
#endif
}

GCU_Atomic_Wait gcu_atomic_wait_u32(const uint32_t * address,
    uint32_t expected, int64_t timeout_ns) {
  (void)gcu_atomic_fetch_add_u32(&futex_waiters, 1);
  long r = futex(address, FUTEX_WAIT_PRIVATE, expected, timeout_ns);
  int error = errno;
  (void)gcu_atomic_fetch_sub_u32(&futex_waiters, 1);
  if (r == 0) {
    return GCU_ATOMIC_WAIT_WOKEN;
  }
  if (error == EAGAIN) {
    return GCU_ATOMIC_WAIT_NOT_EQUAL; // the kernel compared, and it differed
  }
  if (error == ETIMEDOUT) {
    return GCU_ATOMIC_WAIT_TIMED_OUT;
  }
  return GCU_ATOMIC_WAIT_WOKEN; // EINTR: spurious, the caller re-reads
}

#else

GCU_Atomic_Wait gcu_atomic_wait_u32(const uint32_t * address,
    uint32_t expected, int64_t timeout_ns) {
  return park(address, expected, sizeof expected, timeout_ns);
}

#endif

GCU_Atomic_Wait gcu_atomic_wait_u64(const uint64_t * address,
    uint64_t expected, int64_t timeout_ns) {
  return park(address, expected, sizeof expected, timeout_ns);
}

void gcu_atomic_notify_one(const void * address) {
#ifdef __linux__
  if (gcu_atomic_load_u32(&futex_waiters) != 0) {
    (void)futex((const uint32_t *)address, FUTEX_WAKE_PRIVATE, 1, -1);
  }
#endif
  unpark(address);
}

void gcu_atomic_notify_all(const void * address) {
#ifdef __linux__
  if (gcu_atomic_load_u32(&futex_waiters) != 0) {
    (void)futex((const uint32_t *)address, FUTEX_WAKE_PRIVATE, INT_MAX, -1);
  }
#endif
  unpark(address);
}

#endif
