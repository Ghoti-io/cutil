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
 * Base64 encoding and decoding. See base64.h for the contract.
 *
 * There is one decoding state machine, run(). gcu_base64_decode() runs it with an unlimited budget and capacity,
 * once to judge and once to write; GCU_Base64_Decoder runs it a step at a time.
 */

#include <ghoti.io/cutil/base64.h>

#include <ghoti.io/cutil/safemath.h>

#include <stdint.h>
#include <string.h>

static const char k_standard[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char k_url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

const char * gcu_base64_status_string(GCU_Base64_Status status) {
  switch (status) {
    case GCU_BASE64_OK: return "ok";
    case GCU_BASE64_ERR_CHARACTER: return "character outside the alphabet";
    case GCU_BASE64_ERR_PADDING: return "bad padding";
    case GCU_BASE64_ERR_LENGTH: return "impossible length";
    case GCU_BASE64_ERR_TRAILING_BITS: return "non-zero trailing bits";
    case GCU_BASE64_ERR_CAPACITY: return "output buffer too small";
    case GCU_BASE64_ERR_OVERFLOW: return "size overflow";
    case GCU_BASE64_ERR_INVALID: return "invalid argument";
    case GCU_BASE64_MORE: return "more work to do";
    case GCU_BASE64_STATUS_COUNT: break;
  }
  return "unknown";
}

bool gcu_base64_encoded_size(size_t n, GCU_Base64_Encode_Padding padding, size_t * out) {
  size_t whole = n / 3, rest = n % 3, groups = whole, chars;
  if (padding == GCU_BASE64_ENCODE_PADDING_ALWAYS) {
    groups += rest ? 1 : 0;
    if (!gcu_safe_mul_size(groups, 4, &chars)) {
      return false;
    }
  } else {
    if (!gcu_safe_mul_size(whole, 4, &chars)) {
      return false;
    }
    if (rest && !gcu_safe_add_size(chars, rest + 1, &chars)) {
      return false;
    }
  }
  if (out) {
    *out = chars;
  }
  return true;
}

size_t gcu_base64_decoded_size_max(size_t n) {
  /* ceil(3n / 4) without forming 3n: n/4 groups of three bytes, and up to three more. */
  return (n / 4) * 3 + 3;
}

GCU_Base64_Status gcu_base64_encode(const void * in, size_t n, char * out, size_t cap,
    GCU_Base64_Alphabet alphabet, GCU_Base64_Encode_Padding padding, size_t * written) {
  if ((n && !in) || alphabet >= GCU_BASE64_ALPHABET_COUNT || padding >= GCU_BASE64_ENCODE_PADDING_COUNT) {
    return GCU_BASE64_ERR_INVALID;
  }
  size_t need;
  if (!gcu_base64_encoded_size(n, padding, &need)) {
    return GCU_BASE64_ERR_OVERFLOW;
  }
  if (written) {
    *written = need;
  }
  if (need > cap) {
    return GCU_BASE64_ERR_CAPACITY;
  }
  if (need && !out) {
    return GCU_BASE64_ERR_INVALID;
  }
  const char * table = alphabet == GCU_BASE64_ALPHABET_URL ? k_url : k_standard;
  const uint8_t * p = (const uint8_t *) in;
  size_t o = 0, i = 0;
  for (; n - i >= 3; i += 3) {
    uint32_t v = ((uint32_t) p[i] << 16) | ((uint32_t) p[i + 1] << 8) | p[i + 2];
    out[o++] = table[(v >> 18) & 63];
    out[o++] = table[(v >> 12) & 63];
    out[o++] = table[(v >> 6) & 63];
    out[o++] = table[v & 63];
  }
  size_t rest = n - i;
  if (rest == 1) {
    uint32_t v = (uint32_t) p[i] << 16;
    out[o++] = table[(v >> 18) & 63];
    out[o++] = table[(v >> 12) & 63];
    if (padding == GCU_BASE64_ENCODE_PADDING_ALWAYS) {
      out[o++] = '=';
      out[o++] = '=';
    }
  } else if (rest == 2) {
    uint32_t v = ((uint32_t) p[i] << 16) | ((uint32_t) p[i + 1] << 8);
    out[o++] = table[(v >> 18) & 63];
    out[o++] = table[(v >> 12) & 63];
    out[o++] = table[(v >> 6) & 63];
    if (padding == GCU_BASE64_ENCODE_PADDING_ALWAYS) {
      out[o++] = '=';
    }
  }
  return GCU_BASE64_OK;
}

/** The value of a code unit in an alphabet, or -1. */
static int value_of(uint32_t c, unsigned alphabet) {
  if (c >= 'A' && c <= 'Z') {
    return (int) (c - 'A');
  }
  if (c >= 'a' && c <= 'z') {
    return (int) (c - 'a') + 26;
  }
  if (c >= '0' && c <= '9') {
    return (int) (c - '0') + 52;
  }
  if (alphabet == GCU_BASE64_ALPHABET_STANDARD) {
    return c == '+' ? 62 : c == '/' ? 63 : -1;
  }
  return c == '-' ? 62 : c == '_' ? 63 : -1;
}

static bool is_space(uint32_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

/* The rules a decode follows, as GCU_Base64_Decoder.rules holds them. */
enum {
  RULE_PADDING_REQUIRED = 1u << 0,    /* a partial group at the end is an error */
  RULE_PADDING_FORBIDDEN = 1u << 1,   /* `=` is an error */
  RULE_SKIP_SPACE = 1u << 2,          /* whitespace between characters */
  RULE_SKIP_IN_PADDING = 1u << 3,     /* and between the two `=` */
  RULE_ZERO_BITS = 1u << 4,           /* the spare bits must be zero */
  RULE_STOP_BEFORE_PARTIAL = 1u << 5  /* leave a partial last group unread */
};

/** Whether the spare bits of the held partial group are acceptable. */
static bool spare_bits_ok(const GCU_Base64_Decoder * d) {
  return !(d->rules & RULE_ZERO_BITS) || !(d->bits & (d->have == 2 ? 0x0fu : 0x03u));
}

/** Store the bytes of the held partial group, which has two or three characters. */
static void emit_partial(GCU_Base64_Decoder * d, uint8_t * out) {
  if (out) {
    if (d->have == 2) {
      out[0] = (uint8_t) (d->bits >> 4);
    } else {
      out[0] = (uint8_t) (d->bits >> 10);
      out[1] = (uint8_t) (d->bits >> 2);
    }
  }
  d->written += d->have - 1u;
}

static GCU_Base64_Status settle(GCU_Base64_Decoder * d, GCU_Base64_Status status, size_t offset) {
  d->status = (uint8_t) status;
  if (status != GCU_BASE64_OK) {
    d->error_offset = offset;
  }
  return status;
}

/** What the end of the input means for what is held. */
static GCU_Base64_Status finish(GCU_Base64_Decoder * d, uint8_t * out) {
  if (d->padded) {
    /* The padding was complete and nothing but whitespace followed it. */
    emit_partial(d, out);
  } else if ((d->rules & RULE_STOP_BEFORE_PARTIAL) && d->have) {
    return settle(d, GCU_BASE64_OK, 0); /* `read` stays after the last whole group */
  } else if (d->pads) {
    return settle(d, GCU_BASE64_ERR_PADDING, d->length); /* an unfinished padding */
  } else if (d->have) {
    if (d->have == 1) {
      return settle(d, GCU_BASE64_ERR_LENGTH, d->length);
    }
    if (d->rules & RULE_PADDING_REQUIRED) {
      return settle(d, GCU_BASE64_ERR_PADDING, d->length);
    }
    if (!spare_bits_ok(d)) {
      return settle(d, GCU_BASE64_ERR_TRAILING_BITS, d->last_data);
    }
    emit_partial(d, out);
  }
  d->read = d->length;
  return settle(d, GCU_BASE64_OK, 0);
}

/**
 * The state machine. Examine at most `budget` code units of `in` (of char, or of uint16_t when `wide`), storing at
 * `out` (when not NULL) the bytes this call produces.
 */
static inline GCU_Base64_Status run(GCU_Base64_Decoder * d, const void * in, bool wide, uint8_t * out,
    size_t budget) {
  d->work = 0;
  if (d->status != GCU_BASE64_MORE) {
    return (GCU_Base64_Status) d->status;
  }
  if (!d->capacity) {
    return settle(d, GCU_BASE64_OK, 0);
  }
  const size_t start = d->position, produced_before = d->written;
  const size_t end = d->length - start > budget ? start + budget : d->length;
  size_t i = start;
#define AT(store) (out ? (store) + (d->written - produced_before) : NULL)
#define STOP(status, offset) \
  do { \
    d->position = i; \
    d->work = i - start + 1; \
    return settle(d, (status), (offset)); \
  } while (0)
  while (i < end) {
    uint32_t c = wide ? ((const uint16_t *) in)[i] : (unsigned char) ((const char *) in)[i];
    if (c == '=') {
      if ((d->rules & RULE_PADDING_FORBIDDEN) || d->padded || d->have < 2) {
        STOP(GCU_BASE64_ERR_PADDING, i);
      }
      d->pads++;
      if (d->have + d->pads == 4) {
        if (!spare_bits_ok(d)) {
          STOP(GCU_BASE64_ERR_TRAILING_BITS, d->last_data);
        }
        d->padded = 1; /* its bytes wait: nothing but whitespace may follow */
        d->pads = 0;
      }
      i++;
      continue;
    }
    if ((d->rules & RULE_SKIP_SPACE) && is_space(c)) {
      if (d->pads && !(d->rules & RULE_SKIP_IN_PADDING)) {
        STOP(GCU_BASE64_ERR_PADDING, i); /* whitespace inside an unfinished padding */
      }
      i++;
      continue;
    }
    int v = value_of(c, d->alphabet);
    if (v < 0) {
      STOP(GCU_BASE64_ERR_CHARACTER, i);
    }
    if (d->padded || d->pads) {
      STOP(GCU_BASE64_ERR_PADDING, i); /* data after padding */
    }
    size_t room = d->capacity - d->written;
    if ((room == 1 && d->have == 2) || (room == 2 && d->have == 3)) {
      /* The group this character belongs to would not fit. */
      d->position = i;
      d->work = i - start + 1;
      return settle(d, GCU_BASE64_OK, 0);
    }
    d->bits = (d->bits << 6) | (uint32_t) v;
    d->have++;
    d->last_data = i;
    i++;
    if (d->have == 4) {
      uint8_t * to = AT(out);
      if (to) {
        to[0] = (uint8_t) (d->bits >> 16);
        to[1] = (uint8_t) (d->bits >> 8);
        to[2] = (uint8_t) d->bits;
      }
      d->written += 3;
      d->bits = 0;
      d->have = 0;
      d->read = i;
      if (d->written == d->capacity) {
        d->position = i;
        d->work = i - start;
        return settle(d, GCU_BASE64_OK, 0);
      }
    }
  }
  d->position = i;
  d->work = i - start;
  if (i < d->length) {
    return GCU_BASE64_MORE;
  }
  return finish(d, AT(out));
#undef AT
#undef STOP
}

/** A decoder that has examined nothing. */
static void start_decoder(GCU_Base64_Decoder * d, size_t length, size_t capacity, unsigned alphabet, unsigned rules) {
  memset(d, 0, sizeof *d);
  d->length = length;
  d->capacity = capacity;
  d->alphabet = (uint8_t) alphabet;
  d->rules = (uint8_t) rules;
  d->status = GCU_BASE64_MORE;
}

GCU_Base64_Status gcu_base64_decoder_init(GCU_Base64_Decoder * decoder, size_t length, size_t capacity,
    GCU_Base64_Alphabet alphabet, GCU_Base64_Last_Chunk last_chunk) {
  if (!decoder || (unsigned) alphabet >= GCU_BASE64_ALPHABET_COUNT ||
      (unsigned) last_chunk >= GCU_BASE64_LAST_CHUNK_COUNT) {
    return GCU_BASE64_ERR_INVALID;
  }
  unsigned rules = RULE_SKIP_SPACE | RULE_SKIP_IN_PADDING;
  if (last_chunk == GCU_BASE64_LAST_CHUNK_STRICT) {
    rules |= RULE_PADDING_REQUIRED | RULE_ZERO_BITS;
  } else if (last_chunk == GCU_BASE64_LAST_CHUNK_STOP_BEFORE_PARTIAL) {
    rules |= RULE_STOP_BEFORE_PARTIAL;
  }
  start_decoder(decoder, length, capacity, alphabet, rules);
  return GCU_BASE64_OK;
}

GCU_Base64_Status gcu_base64_decoder_step(GCU_Base64_Decoder * decoder, const char * in, void * out,
    size_t max_work) {
  if (!decoder || (decoder->length && !in) || !max_work) {
    return GCU_BASE64_ERR_INVALID;
  }
  return run(decoder, in, false, (uint8_t *) out, max_work);
}

GCU_Base64_Status gcu_base64_decoder_step_utf16(GCU_Base64_Decoder * decoder, const uint16_t * in, void * out,
    size_t max_work) {
  if (!decoder || (decoder->length && !in) || !max_work) {
    return GCU_BASE64_ERR_INVALID;
  }
  return run(decoder, in, true, (uint8_t *) out, max_work);
}

GCU_Base64_Status gcu_base64_decode(const char * in, size_t n, void * out, size_t cap,
    const GCU_Base64_Decode_Options * options, size_t * written, size_t * error_offset) {
  static const GCU_Base64_Decode_Options strictest = {GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_PADDING_REQUIRED,
      GCU_BASE64_WHITESPACE_REJECT, GCU_BASE64_TRAILING_BITS_MUST_BE_ZERO};
  const GCU_Base64_Decode_Options * o = options ? options : &strictest;
  if ((n && !in) || o->alphabet >= GCU_BASE64_ALPHABET_COUNT || o->padding >= GCU_BASE64_PADDING_COUNT ||
      o->whitespace >= GCU_BASE64_WHITESPACE_COUNT || o->trailing_bits >= GCU_BASE64_TRAILING_BITS_COUNT) {
    return GCU_BASE64_ERR_INVALID;
  }
  unsigned rules = 0;
  if (o->padding == GCU_BASE64_PADDING_REQUIRED) {
    rules |= RULE_PADDING_REQUIRED;
  } else if (o->padding == GCU_BASE64_PADDING_FORBIDDEN) {
    rules |= RULE_PADDING_FORBIDDEN;
  }
  if (o->whitespace == GCU_BASE64_WHITESPACE_SKIP_ASCII) {
    rules |= RULE_SKIP_SPACE;
  }
  if (o->trailing_bits == GCU_BASE64_TRAILING_BITS_MUST_BE_ZERO) {
    rules |= RULE_ZERO_BITS;
  }
  /* SIZE_MAX is a capacity no input can fill: n characters make fewer than n bytes. */
  GCU_Base64_Decoder d;
  start_decoder(&d, n, SIZE_MAX, o->alphabet, rules);
  GCU_Base64_Status s = run(&d, in, false, NULL, SIZE_MAX);
  if (s != GCU_BASE64_OK) {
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
    return GCU_BASE64_OK;
  }
  if (count > cap) {
    return GCU_BASE64_ERR_CAPACITY;
  }
  if (count) {
    /* Judged above, so this pass cannot fail. A byte is written only after the characters that make it have been
     * read, so out == in works. */
    start_decoder(&d, n, SIZE_MAX, o->alphabet, rules);
    run(&d, in, false, (uint8_t *) out, SIZE_MAX);
  }
  return GCU_BASE64_OK;
}
