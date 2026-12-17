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
 * Hexadecimal (RFC 4648 section 8, "base16"): encoding, strict decoding, and a
 * resumable decoder with the rules of ECMAScript's `Uint8Array` methods.
 *
 * The encoder writes lower case. Both decoders read either case, and nothing
 * else: no whitespace, no `0x`, no separators. The input must have an even
 * number of characters.
 *
 * Nothing here allocates, holds state or reads the locale. ::gcu_hex_decode
 * writes nothing unless the whole input is valid and fits;
 * ::GCU_Hex_Decoder is for a caller that wants the partial result, or a
 * bounded amount of work at a time. Decoding may be done in place
 * (`out == in`); encoding may not (the buffers must not overlap).
 *
 * Encoding needs no resumable form: the encodings of consecutive slices, of any
 * lengths, one after another are the encoding of the whole, and the slice at
 * input offset `k` starts at output offset `2 * k`.
 */

#ifndef GHOTI_IO_GCU_HEX_H
#define GHOTI_IO_GCU_HEX_H

#include <ghoti.io/cutil/macros.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The result of an encode or a decode. */
typedef enum GCU_Hex_Status {
  GCU_HEX_OK = 0,
  GCU_HEX_ERR_CHARACTER, ///< A character that is not a hexadecimal digit.
  GCU_HEX_ERR_LENGTH,    ///< An odd number of characters.
  GCU_HEX_ERR_CAPACITY,  ///< The output buffer is too small; the size needed is reported.
  GCU_HEX_ERR_OVERFLOW,  ///< The size of the result does not fit in `size_t`.
  GCU_HEX_ERR_INVALID,   ///< A NULL argument that must not be.
  GCU_HEX_MORE,          ///< ::GCU_Hex_Decoder used up its budget; call the step again.
  GCU_HEX_STATUS_COUNT   ///< Closes the enum.
} GCU_Hex_Status;

/** A short name for a status, or "unknown". */
GCU_API const char * gcu_hex_status_string(GCU_Hex_Status status);

/**
 * The number of characters the encoding of @p n bytes takes, `2 * n`.
 *
 * @return false (and @p out untouched) if the size does not fit in `size_t`.
 */
GCU_API bool gcu_hex_encoded_size(size_t n, size_t * out);

/**
 * Encode @p n bytes into @p out, which has room for @p cap characters.
 *
 * Writes `2 * n` lower-case characters and no terminator. Nothing is written
 * when @p cap is short.
 *
 * @param written Receives the characters written, or the characters needed
 *   when the result is ::GCU_HEX_ERR_CAPACITY; may be NULL.
 * @return ::GCU_HEX_OK, ::GCU_HEX_ERR_CAPACITY, ::GCU_HEX_ERR_OVERFLOW or
 *   ::GCU_HEX_ERR_INVALID (NULL `out` with a non-zero `cap`, or NULL `in` with
 *   a non-zero `n`).
 */
GCU_API GCU_Hex_Status gcu_hex_encode(const void * in, size_t n, char * out, size_t cap, size_t * written);

/**
 * Decode @p n characters into @p out, which has room for @p cap bytes.
 *
 * The whole input is checked first; nothing is written unless it is valid and
 * fits. Pass `out == NULL` to measure: @p written receives the size.
 *
 * @param written Receives the bytes decoded, or the bytes needed on
 *   ::GCU_HEX_ERR_CAPACITY; may be NULL.
 * @param error_offset Receives the offset of the first character refused (or
 *   `n` for an odd length); may be NULL.
 * @return ::GCU_HEX_OK or the first error found.
 */
GCU_API GCU_Hex_Status gcu_hex_decode(const char * in, size_t n, void * out, size_t cap, size_t * written,
    size_t * error_offset);

/**
 * One decode, in progress, with the rules of `Uint8Array.fromHex` and
 * `setFromHex` (ECMA-262, 17th edition, FromHex).
 *
 * The caller owns it. It holds no pointer, so it may be copied or moved, the
 * input and the target may be at a different address at each step, and there
 * is nothing to free. Read `read`, `written`, `work` and `error_offset`; the
 * other members are the library's.
 */
typedef struct GCU_Hex_Decoder {
  size_t read;         ///< Characters consumed: two for every byte stored. The `read` of `setFromHex`.
  size_t written;      ///< Bytes stored (or counted) so far, over all steps.
  size_t work;         ///< Code units the last step examined.
  size_t error_offset; ///< After an error, the code unit refused, or the length for an odd one.
  size_t length;       ///< Private: the input's length in code units.
  size_t capacity;     ///< Private: the target's size in bytes.
  size_t position;     ///< Private: the next code unit to examine.
  uint8_t high;        ///< Private.
  uint8_t status;      ///< Private.
} GCU_Hex_Decoder;

/**
 * Begin decoding @p length code units into a target of @p capacity bytes.
 *
 * An odd length is an error whatever the capacity: the first step reports it
 * and stores nothing. Otherwise decoding stops, successfully, when the target
 * is full, and nothing after that point is examined. Where the result is to be
 * allocated, the capacity is `length / 2`.
 *
 * @return ::GCU_HEX_OK, or ::GCU_HEX_ERR_INVALID for a NULL @p decoder.
 */
GCU_API GCU_Hex_Status gcu_hex_decoder_init(GCU_Hex_Decoder * decoder, size_t length, size_t capacity);

/**
 * Examine at most @p max_work more characters.
 *
 * Call until the result is not ::GCU_HEX_MORE. Whatever the budgets, the
 * result, `read`, `written`, `error_offset` and the bytes stored are the same.
 *
 * @p out receives only the bytes this step stores: pass the target plus
 * `decoder->written` (as it is before the call), or a buffer of
 * `max_work / 2 + 1` bytes to be copied on. A NULL @p out stores nothing and
 * only counts. On an error the bytes of the pairs before it have been stored
 * and are counted in `written`. Decoding may be done in place.
 *
 * @param in The same `length` characters at every step.
 * @param max_work The budget, in code units, at least 1; `work` never exceeds
 *   it.
 * @return ::GCU_HEX_MORE, ::GCU_HEX_OK, ::GCU_HEX_ERR_CHARACTER,
 *   ::GCU_HEX_ERR_LENGTH, or ::GCU_HEX_ERR_INVALID (NULL @p decoder, NULL
 *   @p in with a non-zero length, or a zero budget), which changes nothing.
 *   Once the result is OK or an input error, further steps return it again and
 *   do nothing.
 */
GCU_API GCU_Hex_Status gcu_hex_decoder_step(GCU_Hex_Decoder * decoder, const char * in, void * out, size_t max_work);

/**
 * ::gcu_hex_decoder_step over UTF-16. A unit above 0x7F is not a digit.
 * Offsets and lengths are in code units.
 */
GCU_API GCU_Hex_Status gcu_hex_decoder_step_utf16(GCU_Hex_Decoder * decoder, const uint16_t * in, void * out,
    size_t max_work);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCU_HEX_H
