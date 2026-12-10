/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io HTTP Server.
 *
 * Ghoti.io HTTP Server is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io HTTP Server is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * What other parts of the library need to ask the loop.  Never installed.
 */

#ifndef GHOTI_IO_GCU_SRC_LOOP_INTERNAL_H
#define GHOTI_IO_GCU_SRC_LOOP_INTERNAL_H

#include <stdbool.h>
#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/loop.h>

/**
 * Whether the calling thread is the one that owns @p loop.
 *
 * @param loop The loop.
 * @return `true` on the owner's thread; `false` for NULL, on any other
 *   thread, and in a build with no loop.
 */
bool gcu_loop_is_owner_(const GCU_Loop * loop);

#endif // GHOTI_IO_GCU_SRC_LOOP_INTERNAL_H
