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
 *
 * The monotonic clock: a count of nanoseconds that only ever moves forward,
 * for measuring intervals and setting deadlines.
 *
 * It is the clock the event loop's timers run on (loop.h), so a deadline
 * worked out from it and a timer started for the time left agree: a timer
 * started for gcu_clock_ms_until(deadline) milliseconds fires no earlier
 * than gcu_clock_monotonic_ms() reaches `deadline`, and at once if it
 * already has.  (Subtracting the reading from the deadline by hand goes
 * negative once the deadline has passed, which is why the helper exists.)
 *
 * The value counts from an unspecified point (usually the machine's boot) and
 * means nothing on its own; only the difference between two readings does.
 * It is not the time of day and does not move when the time of day is set,
 * so it is the wrong clock for a timestamp a person reads and the right one
 * for "how long has this taken".  Whether it counts time the machine spends
 * suspended is the platform's choice: Linux's `CLOCK_MONOTONIC` does not,
 * Windows's performance counter does.
 *
 * `CLOCK_MONOTONIC` (POSIX) on Linux and every other POSIX target;
 * `QueryPerformanceCounter` on Windows.  Both are readable from any thread
 * at any time, and neither can fail on a platform this library builds for,
 * so these functions have no failure to report.
 *
 * The design and the reasoning behind it are recorded in
 * `documentation/loop.md`.
 */

#ifndef GHOTI_IO_GCU_CLOCK_H
#define GHOTI_IO_GCU_CLOCK_H

#include <stdint.h>
#include <ghoti.io/cutil/macros.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Read the monotonic clock in nanoseconds.
 *
 * Two readings in one process never decrease, whichever threads take them.
 * The resolution is the platform's (Windows reports the counter's frequency;
 * a reading is rounded down to a whole nanosecond).
 *
 * @return Nanoseconds since an unspecified, fixed point in the past.  Never
 *   negative, and never fails.
 */
GCU_API int64_t gcu_clock_monotonic_ns(void);

/**
 * Read the monotonic clock in whole milliseconds: gcu_clock_monotonic_ns()
 * divided by a million, rounded down.
 *
 * Milliseconds are the loop's timer unit, so this is the reading to add a
 * timeout to.
 *
 * @return Milliseconds since the same point as gcu_clock_monotonic_ns().
 *   Never negative, and never fails.
 */
GCU_API int64_t gcu_clock_monotonic_ms(void);

/**
 * The milliseconds left until a deadline on this clock, for
 * gcu_loop_timer_start().
 *
 * @param deadline_ms A reading of gcu_clock_monotonic_ms() plus a timeout.
 * @return `deadline_ms` minus gcu_clock_monotonic_ms(), or 0 when the
 *   deadline has been reached or has passed.  Never fails.
 */
GCU_API uint64_t gcu_clock_ms_until(int64_t deadline_ms);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCU_CLOCK_H
