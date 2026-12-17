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
 * Hexadecimal encoding and decoding. See hex.h for the contract.
 *
 * There is one decoding state machine, run(), as in base64.c.
 */

#include <ghoti.io/cutil/hex.h>

#include <ghoti.io/cutil/safemath.h>

#include <string.h>

const char * gcu_hex_status_string(GCU_Hex_Status status) {
  switch (status) {
    case GCU_HEX_OK: return "ok";
    case GCU_HEX_ERR_CHARACTER: return "not a hexadecimal digit";
    case GCU_HEX_ERR_LENGTH: return "odd length";
    case GCU_HEX_ERR_CAPACITY: return "output buffer too small";
    case GCU_HEX_ERR_OVERFLOW: return "size overflow";
    case GCU_HEX_ERR_INVALID: return "invalid argument";
    case GCU_HEX_MORE: return "more work to do";
    case GCU_HEX_STATUS_COUNT: break;
  }
  return "unknown";
}

bool gcu_hex_encoded_size(size_t n, size_t * out) {
  size_t chars;
  if (!gcu_safe_mul_size(n, 2, &chars)) {
    return false;
  }
  if (out) {
    *out = chars;
  }
  return true;
}

GCU_Hex_Status gcu_hex_encode(const void * in, size_t n, char * out, size_t cap, size_t * written) {
  static const char digits[] = "0123456789abcdef";
  if (n && !in) {
    return GCU_HEX_ERR_INVALID;
  }
  size_t need;
  if (!gcu_hex_encoded_size(n, &need)) {
    return GCU_HEX_ERR_OVERFLOW;
  }
  if (written) {
    *written = need;
  }
  if (need > cap) {
    return GCU_HEX_ERR_CAPACITY;
  }
  if (need && !out) {
    return GCU_HEX_ERR_INVALID;
  }
  const uint8_t * p = (const uint8_t *) in;
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = digits[p[i] >> 4];
    out[2 * i + 1] = digits[p[i] & 15];
  }
  return GCU_HEX_OK;
}

/** The value of a code unit as a hexadecimal digit, or -1. */
static int value_of(uint32_t c) {
  if (c >= '0' && c <= '9') {
    return (int) (c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return (int) (c - 'a') + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return (int) (c - 'A') + 10;
  }
  return -1;
}

static GCU_Hex_Status settle(GCU_Hex_Decoder * d, GCU_Hex_Status status, size_t offset) {
  d->status = (uint8_t) status;
  if (status != GCU_HEX_OK) {
    d->error_offset = offset;
  }
  return status;
}

/**
 * The state machine. Examine at most `budget` code units of `in` (of char, or of uint16_t when `wide`), storing at
 * `out` (when not NULL) the bytes this call produces. `position` is odd exactly while a high digit is held.
 */
static inline GCU_Hex_Status run(GCU_Hex_Decoder * d, const void * in, bool wide, uint8_t * out, size_t budget) {
  d->work = 0;
  if (d->status != GCU_HEX_MORE) {
    return (GCU_Hex_Status) d->status;
  }
  if (d->length & 1) {
    return settle(d, GCU_HEX_ERR_LENGTH, d->length);
  }
  const size_t start = d->position;
  const size_t end = d->length - start > budget ? start + budget : d->length;
  size_t i = start, stored = 0;
  while (i < end && d->written < d->capacity) {
    uint32_t c = wide ? ((const uint16_t *) in)[i] : (unsigned char) ((const char *) in)[i];
    int v = value_of(c);
    if (v < 0) {
      d->position = i;
      d->work = i - start + 1;
      return settle(d, GCU_HEX_ERR_CHARACTER, i);
    }
    if (i & 1) {
      if (out) {
        out[stored] = (uint8_t) ((d->high << 4) | v);
      }
      stored++;
      d->written++;
      d->read = i + 1;
    } else {
      d->high = (uint8_t) v;
    }
    i++;
  }
  d->position = i;
  d->work = i - start;
  if (i < d->length && d->written < d->capacity) {
    return GCU_HEX_MORE;
  }
  return settle(d, GCU_HEX_OK, 0);
}

GCU_Hex_Status gcu_hex_decoder_init(GCU_Hex_Decoder * decoder, size_t length, size_t capacity) {
  if (!decoder) {
    return GCU_HEX_ERR_INVALID;
  }
  memset(decoder, 0, sizeof *decoder);
  decoder->length = length;
  decoder->capacity = capacity;
  decoder->status = GCU_HEX_MORE;
  return GCU_HEX_OK;
}

GCU_Hex_Status gcu_hex_decoder_step(GCU_Hex_Decoder * decoder, const char * in, void * out, size_t max_work) {
  if (!decoder || (decoder->length && !in) || !max_work) {
    return GCU_HEX_ERR_INVALID;
  }
  return run(decoder, in, false, (uint8_t *) out, max_work);
}

GCU_Hex_Status gcu_hex_decoder_step_utf16(GCU_Hex_Decoder * decoder, const uint16_t * in, void * out,
    size_t max_work) {
  if (!decoder || (decoder->length && !in) || !max_work) {
    return GCU_HEX_ERR_INVALID;
  }
  return run(decoder, in, true, (uint8_t *) out, max_work);
}

GCU_Hex_Status gcu_hex_decode(const char * in, size_t n, void * out, size_t cap, size_t * written,
    size_t * error_offset) {
  if (n && !in) {
    return GCU_HEX_ERR_INVALID;
  }
  GCU_Hex_Decoder d;
  gcu_hex_decoder_init(&d, n, SIZE_MAX);
  GCU_Hex_Status s = run(&d, in, false, NULL, SIZE_MAX);
  if (s != GCU_HEX_OK) {
    if (error_offset) {
      *error_offset = d.error_offset;
    }
    return s;
  }
  size_t count = d.written;
  if (written) {
    *written = count;
  }
  if (!out) {
    return GCU_HEX_OK;
  }
  if (count > cap) {
    return GCU_HEX_ERR_CAPACITY;
  }
  if (count) {
    /* Judged above, so this pass cannot fail. A byte is written only after both of its characters have been read,
     * so out == in works. */
    gcu_hex_decoder_init(&d, n, SIZE_MAX);
    run(&d, in, false, (uint8_t *) out, SIZE_MAX);
  }
  return GCU_HEX_OK;
}
