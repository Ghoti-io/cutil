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
 * UTF-8 and UTF-16 conversion.  See utf.h for the contract, and for why this
 * file has no platform branches.
 */

#include <ghoti.io/cutil/macros.h>
#include <ghoti.io/cutil/utf.h>

// A code point, or this, which no valid input can produce.
#define GCU_UTF_INVALID 0xFFFFFFFFu

#define GCU_UTF_MAX          0x10FFFFu
#define GCU_UTF_SURROGATE_LO 0xD800u
#define GCU_UTF_SURROGATE_HI 0xDFFFu

//
// Decode one code point, advancing *index past it.
//
// The length checks are written as explicit lower bounds per length rather
// than as a "shortest form" test afterwards, because the bound is what makes
// an overlong encoding unrepresentable rather than merely detected: C0 80
// cannot reach 0x80, so it never becomes a NUL that a later strlen believes.
//
static uint32_t decode_utf8(const unsigned char * s, size_t * index) {
  uint32_t first = s[*index];

  if (first < 0x80u) {
    *index += 1;
    return first;
  }

  // A continuation byte cannot start a sequence, and 0xFE/0xFF never appear.
  if (first < 0xC2u || first > 0xF4u) {
    return GCU_UTF_INVALID;
  }

  size_t length;
  uint32_t code;
  if (first < 0xE0u) {
    length = 2;
    code = first & 0x1Fu;
  }
  else if (first < 0xF0u) {
    length = 3;
    code = first & 0x0Fu;
  }
  else {
    length = 4;
    code = first & 0x07u;
  }

  for (size_t i = 1; i < length; ++i) {
    unsigned char next = s[*index + i];
    // Reaching the terminator mid-sequence is a truncated string, and is
    // caught here because the NUL is not a continuation byte.
    if ((next & 0xC0u) != 0x80u) {
      return GCU_UTF_INVALID;
    }
    code = (code << 6) | (next & 0x3Fu);
  }

  // Shortest form: 0xC2 above already excludes the 2-byte overlongs, so only
  // the 3- and 4-byte cases need a bound here.
  if ((length == 3 && code < 0x800u) || (length == 4 && code < 0x10000u)) {
    return GCU_UTF_INVALID;
  }
  if (code > GCU_UTF_MAX) {
    return GCU_UTF_INVALID;
  }
  // A surrogate encoded in UTF-8 is not UTF-8.  Accepting it is what makes a
  // converter round-trip WTF-8 and hand a lone surrogate to an API that
  // cannot represent one.
  if (code >= GCU_UTF_SURROGATE_LO && code <= GCU_UTF_SURROGATE_HI) {
    return GCU_UTF_INVALID;
  }

  *index += length;
  return code;
}

// How many bytes this code point needs in UTF-8.  Caller has validated it.
static size_t utf8_length_of(uint32_t code) {
  if (code < 0x80u) {
    return 1;
  }
  if (code < 0x800u) {
    return 2;
  }
  if (code < 0x10000u) {
    return 3;
  }
  return 4;
}

static void encode_utf8(uint32_t code, char * out, size_t * index) {
  if (code < 0x80u) {
    out[(*index)++] = (char)code;
  }
  else if (code < 0x800u) {
    out[(*index)++] = (char)(0xC0u | (code >> 6));
    out[(*index)++] = (char)(0x80u | (code & 0x3Fu));
  }
  else if (code < 0x10000u) {
    out[(*index)++] = (char)(0xE0u | (code >> 12));
    out[(*index)++] = (char)(0x80u | ((code >> 6) & 0x3Fu));
    out[(*index)++] = (char)(0x80u | (code & 0x3Fu));
  }
  else {
    out[(*index)++] = (char)(0xF0u | (code >> 18));
    out[(*index)++] = (char)(0x80u | ((code >> 12) & 0x3Fu));
    out[(*index)++] = (char)(0x80u | ((code >> 6) & 0x3Fu));
    out[(*index)++] = (char)(0x80u | (code & 0x3Fu));
  }
}

bool gcu_utf8_is_valid(const char * utf8) {
  if (!utf8) {
    return false;
  }
  const unsigned char * s = (const unsigned char *)utf8;
  size_t i = 0;
  while (s[i]) {
    if (decode_utf8(s, &i) == GCU_UTF_INVALID) {
      return false;
    }
  }
  return true;
}

size_t gcu_utf8_to_utf16(const char * utf8, GCU_Char16 * out,
    size_t out_units) {
  if (!utf8) {
    return 0;
  }

  const unsigned char * s = (const unsigned char *)utf8;

  // Measure first, always, even when converting.  The alternative -- writing
  // as we go and stopping on an error -- leaves the caller's buffer holding a
  // prefix of a string that was never valid.
  size_t units = 0;
  size_t i = 0;
  while (s[i]) {
    uint32_t code = decode_utf8(s, &i);
    if (code == GCU_UTF_INVALID) {
      return 0;
    }
    units += code < 0x10000u ? 1 : 2;
  }
  ++units; // terminator

  if (!out || out_units < units) {
    return units;
  }

  size_t o = 0;
  i = 0;
  while (s[i]) {
    uint32_t code = decode_utf8(s, &i);
    if (code < 0x10000u) {
      out[o++] = (GCU_Char16)code;
    }
    else {
      code -= 0x10000u;
      out[o++] = (GCU_Char16)(GCU_UTF_SURROGATE_LO + (code >> 10));
      out[o++] = (GCU_Char16)(0xDC00u + (code & 0x3FFu));
    }
  }
  out[o] = 0;
  return units;
}

size_t gcu_utf16_to_utf8(const GCU_Char16 * utf16, char * out,
    size_t out_bytes) {
  if (!utf16) {
    return 0;
  }

  size_t bytes = 0;
  size_t i = 0;
  while (utf16[i]) {
    uint32_t unit = utf16[i];

    if (unit >= GCU_UTF_SURROGATE_LO && unit <= 0xDBFFu) {
      uint32_t low = utf16[i + 1];
      if (low < 0xDC00u || low > GCU_UTF_SURROGATE_HI) {
        return 0; // high surrogate not followed by a low one
      }
      bytes += 4;
      i += 2;
      continue;
    }
    if (unit >= 0xDC00u && unit <= GCU_UTF_SURROGATE_HI) {
      return 0; // low surrogate with no high one before it
    }

    bytes += utf8_length_of(unit);
    ++i;
  }
  ++bytes; // terminator

  if (!out || out_bytes < bytes) {
    return bytes;
  }

  size_t o = 0;
  i = 0;
  while (utf16[i]) {
    uint32_t unit = utf16[i];
    if (unit >= GCU_UTF_SURROGATE_LO && unit <= 0xDBFFu) {
      uint32_t low = utf16[i + 1];
      uint32_t code = 0x10000u + ((unit - GCU_UTF_SURROGATE_LO) << 10)
          + (low - 0xDC00u);
      encode_utf8(code, out, &o);
      i += 2;
    }
    else {
      encode_utf8(unit, out, &o);
      ++i;
    }
  }
  out[o] = '\0';
  return bytes;
}

//
// The length-delimited family.  See utf.h, "Strings, not paths".
//
// Each direction is one walk that both measures and, when given a
// destination, writes.  The measuring call and the writing call therefore run
// the same predicate over the same bytes and cannot disagree about where a
// sequence ends or what it becomes; a separate counting loop is the usual way
// a converter reports one size and writes another.
//

#define GCU_UTF_REPLACEMENT 0xFFFDu

// No object is larger than PTRDIFF_MAX bytes, so an input length beyond that
// is a caller's arithmetic gone wrong, not a string.  Within that bound the
// largest result, three UTF-8 bytes per UTF-16 unit, is at most
// 3 * PTRDIFF_MAX / 2, and the static assertion is what makes that a proof
// rather than a hope: no size below can wrap.
#define GCU_UTF_MAX_BYTES ((size_t)PTRDIFF_MAX)
_Static_assert((size_t)PTRDIFF_MAX / 2 <= SIZE_MAX / 3,
    "three bytes per UTF-16 unit must fit size_t for every object");

const char * gcu_utf_status_string(GCU_Utf_Status status) {
  switch (status) {
    case GCU_UTF_OK: return "ok";
    case GCU_UTF_ERR_MALFORMED: return "malformed input";
    case GCU_UTF_ERR_CAPACITY: return "destination too small";
    case GCU_UTF_ERR_OVERFLOW: return "length too large";
    case GCU_UTF_ERR_INVALID: return "invalid argument";
    case GCU_UTF_STATUS_COUNT: break;
  }
  return "unknown";
}

//
// Read one sequence of at most n - i bytes starting at s[i].
//
// Returns its length and stores the code point, or stores GCU_UTF_INVALID and
// returns the length of the *maximal subpart*: the longest prefix of some
// well-formed sequence found there, at least one byte.  That length is what
// U+FFFD replacement consumes, so it is computed here, by the same bounds
// that decide validity, rather than by a second scan afterwards.
//
// The bounds are the Unicode Standard's table of well-formed byte sequences
// (chapter 3, "Well-Formed UTF-8 Byte Sequences"): the second byte's range
// depends on the first, which is what excludes overlong forms (E0, F0), values
// above U+10FFFF (F4) and encoded surrogates (ED) at the earliest byte where
// they can be seen.  With `surrogates`, ED takes the full continuation range,
// which admits exactly the three-byte forms of U+D800-U+DFFF and nothing else.
//
static size_t scan_utf8(const unsigned char * s, size_t i, size_t n,
    bool surrogates, uint32_t * code) {
  uint32_t first = s[i];
  if (first < 0x80u) {
    *code = first;
    return 1;
  }

  size_t length;
  uint32_t value;
  uint32_t low = 0x80u;
  uint32_t high = 0xBFu;
  if (first >= 0xC2u && first <= 0xDFu) {
    length = 2;
    value = first & 0x1Fu;
  }
  else if (first >= 0xE0u && first <= 0xEFu) {
    length = 3;
    value = first & 0x0Fu;
    if (first == 0xE0u) {
      low = 0xA0u;
    }
    else if (first == 0xEDu && !surrogates) {
      high = 0x9Fu;
    }
  }
  else if (first >= 0xF0u && first <= 0xF4u) {
    length = 4;
    value = first & 0x07u;
    if (first == 0xF0u) {
      low = 0x90u;
    }
    else if (first == 0xF4u) {
      high = 0x8Fu;
    }
  }
  else {
    // A continuation byte, C0 or C1 (only ever overlong), or F5-FF.
    *code = GCU_UTF_INVALID;
    return 1;
  }

  for (size_t k = 1; k < length; ++k) {
    if (n - i <= k) {
      *code = GCU_UTF_INVALID; // truncated by the end of the input
      return k;
    }
    uint32_t next = s[i + k];
    if (next < low || next > high) {
      *code = GCU_UTF_INVALID;
      return k;
    }
    value = (value << 6) | (next & 0x3Fu);
    low = 0x80u;
    high = 0xBFu;
  }
  *code = value;
  return length;
}

static bool is_high_surrogate(uint32_t code) {
  return code >= 0xD800u && code <= 0xDBFFu;
}

static bool is_low_surrogate(uint32_t code) {
  return code >= 0xDC00u && code <= 0xDFFFu;
}

// The argument checks both directions share.  `unit` is the input's element
// size, so the bound is in bytes whatever the encoding.
static GCU_Utf_Status check_arguments(const void * in, size_t n, size_t unit,
    const void * out, size_t cap, GCU_Utf_Rule rule) {
  if ((!in && n) || (!out && cap) || (unsigned)rule >= GCU_UTF_RULE_COUNT) {
    return GCU_UTF_ERR_INVALID;
  }
  if (n > GCU_UTF_MAX_BYTES / unit) {
    return GCU_UTF_ERR_OVERFLOW;
  }
  return GCU_UTF_OK;
}

// One walk over UTF-8.  With out NULL it only measures; otherwise the caller
// has already measured and out holds the whole result, so it cannot fail.
static GCU_Utf_Status walk_utf8(const unsigned char * s, size_t n,
    GCU_Utf_Rule rule, GCU_Char16 * out, size_t * units, size_t * bad) {
  bool carry = rule == GCU_UTF_CARRY;
  size_t o = 0;
  size_t i = 0;
  // Where the previous sequence began, if it was a carried high surrogate:
  // the first half of a possible CESU-8 pair.
  bool after_high = false;
  size_t high_at = 0;

  while (i < n) {
    uint32_t code;
    size_t length = scan_utf8(s, i, n, carry, &code);

    if (code == GCU_UTF_INVALID) {
      if (rule != GCU_UTF_REPLACE) {
        *bad = i;
        return GCU_UTF_ERR_MALFORMED;
      }
      code = GCU_UTF_REPLACEMENT;
    }
    else if (carry && after_high && is_low_surrogate(code)) {
      *bad = high_at;
      return GCU_UTF_ERR_MALFORMED;
    }
    after_high = carry && is_high_surrogate(code);
    high_at = i;
    i += length;

    if (code < 0x10000u) {
      if (out) {
        out[o] = (GCU_Char16)code;
      }
      o += 1;
    }
    else {
      if (out) {
        code -= 0x10000u;
        out[o] = (GCU_Char16)(0xD800u + (code >> 10));
        out[o + 1] = (GCU_Char16)(0xDC00u + (code & 0x3FFu));
      }
      o += 2;
    }
  }
  *units = o;
  return GCU_UTF_OK;
}

GCU_Utf_Status gcu_utf8_to_utf16_n(const char * in, size_t n,
    GCU_Char16 * out, size_t cap, GCU_Utf_Rule rule, size_t * written,
    size_t * error_offset) {
  GCU_Utf_Status status = check_arguments(in, n, 1, out, cap, rule);
  if (status != GCU_UTF_OK) {
    return status;
  }

  const unsigned char * s = (const unsigned char *)in;
  size_t units = 0;
  size_t bad = 0;
  status = walk_utf8(s, n, rule, NULL, &units, &bad);
  if (status != GCU_UTF_OK) {
    if (error_offset) {
      *error_offset = bad;
    }
    return status;
  }
  if (written) {
    *written = units;
  }
  if (!out) {
    return GCU_UTF_OK;
  }
  if (cap < units) {
    return GCU_UTF_ERR_CAPACITY;
  }
  walk_utf8(s, n, rule, out, &units, &bad);
  return GCU_UTF_OK;
}

// One walk over UTF-16, as walk_utf8.
static GCU_Utf_Status walk_utf16(const GCU_Char16 * s, size_t n,
    GCU_Utf_Rule rule, char * out, size_t * bytes, size_t * bad) {
  size_t o = 0;
  size_t i = 0;
  while (i < n) {
    uint32_t code = s[i];
    size_t length = 1;

    if (is_high_surrogate(code) && n - i > 1 && is_low_surrogate(s[i + 1])) {
      code = 0x10000u + ((code - 0xD800u) << 10) + (s[i + 1] - 0xDC00u);
      length = 2;
    }
    else if (code >= GCU_UTF_SURROGATE_LO && code <= GCU_UTF_SURROGATE_HI) {
      if (rule == GCU_UTF_REFUSE) {
        *bad = i;
        return GCU_UTF_ERR_MALFORMED;
      }
      if (rule == GCU_UTF_REPLACE) {
        code = GCU_UTF_REPLACEMENT;
      }
      // GCU_UTF_CARRY: the unit itself, which encode_utf8 writes as its
      // three-byte form like any other code below U+10000.
    }
    i += length;

    if (out) {
      encode_utf8(code, out, &o);
    }
    else {
      o += utf8_length_of(code);
    }
  }
  *bytes = o;
  return GCU_UTF_OK;
}

GCU_Utf_Status gcu_utf16_to_utf8_n(const GCU_Char16 * in, size_t n,
    char * out, size_t cap, GCU_Utf_Rule rule, size_t * written,
    size_t * error_offset) {
  GCU_Utf_Status status = check_arguments(in, n, sizeof(GCU_Char16), out, cap,
      rule);
  if (status != GCU_UTF_OK) {
    return status;
  }

  size_t bytes = 0;
  size_t bad = 0;
  status = walk_utf16(in, n, rule, NULL, &bytes, &bad);
  if (status != GCU_UTF_OK) {
    if (error_offset) {
      *error_offset = bad;
    }
    return status;
  }
  if (written) {
    *written = bytes;
  }
  if (!out) {
    return GCU_UTF_OK;
  }
  if (cap < bytes) {
    return GCU_UTF_ERR_CAPACITY;
  }
  walk_utf16(in, n, rule, out, &bytes, &bad);
  return GCU_UTF_OK;
}
