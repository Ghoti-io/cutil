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

// clock_gettime() and CLOCK_MONOTONIC need 199309L; -std=c17 hides them.
#ifndef _WIN32
#define _POSIX_C_SOURCE 199309L
#endif

/**
 * @file
 *
 * The monotonic clock.  See clock.h for the contract and
 * `documentation/loop.md` for the reasoning.
 *
 * ## Planted defect
 *
 * `GCU_CLOCK_PLANT_BACKWARDS` compiles one deliberate defect into the
 * clock, for `make check-network-defects`: the seconds are scaled by a
 * million instead of a billion before the nanoseconds are added, so every
 * time the nanosecond field wraps the reading falls by most of a second.  No
 * ordinary build defines it.
 */

#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/clock.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#ifdef GCU_CLOCK_PLANT_BACKWARDS
#define GCU_CLOCK_NS_PER_SECOND INT64_C(1000000)
#else
#define GCU_CLOCK_NS_PER_SECOND INT64_C(1000000000)
#endif

int64_t gcu_clock_monotonic_ns(void) {
#ifdef _WIN32
  // The frequency is fixed at boot and the call is cheap, so it is read every
  // time rather than cached in a static that two threads could race to fill.
  LARGE_INTEGER frequency;
  LARGE_INTEGER counter;
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&counter);
  // Split before scaling: the counter times a billion overflows 64 bits after
  // a few weeks at a 10 MHz frequency.  The remainder is below the frequency,
  // so its product with a billion stays in range for any frequency below
  // 9.2 GHz.
  int64_t seconds = counter.QuadPart / frequency.QuadPart;
  int64_t rest = counter.QuadPart % frequency.QuadPart;
  return seconds * GCU_CLOCK_NS_PER_SECOND
    + rest * INT64_C(1000000000) / frequency.QuadPart;
#else
  struct timespec ts = {0, 0};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * GCU_CLOCK_NS_PER_SECOND + (int64_t)ts.tv_nsec;
#endif
}

uint64_t gcu_clock_ms_until(int64_t deadline_ms) {
  int64_t now = gcu_clock_monotonic_ms();
  return deadline_ms <= now ? 0 : (uint64_t)(deadline_ms - now);
}

int64_t gcu_clock_monotonic_ms(void) {
  return gcu_clock_monotonic_ns() / INT64_C(1000000);
}
