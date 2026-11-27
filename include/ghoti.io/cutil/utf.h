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
 * Conversion between UTF-8 and UTF-16, and validation of both.
 *
 * This library treats text as UTF-8 everywhere, which is the right choice on
 * POSIX and not a choice Windows offers: its `W` APIs take UTF-16, and its
 * `A` APIs take the process's ANSI code page, which is not UTF-8 by default
 * and cannot represent most of it. `file.c`, `path.c` and `dir.c` already do
 * the right thing privately -- they call `_wfopen`, `CreateFileW` and
 * `FindFirstFileW` -- but the conversion was not exported, so a consumer
 * calling any Windows API of their own had to write it again.
 *
 * ## One implementation, not two
 *
 * There is no `#ifdef _WIN32` in this module. `MultiByteToWideChar` would
 * have done the Windows half, and then the two platforms would disagree
 * about every edge case -- which malformed sequences are rejected, whether a
 * lone surrogate survives a round trip -- and only one of the two arms would
 * ever be compiled here. A hand-written converter is about a hundred lines,
 * behaves identically everywhere, and is testable on the machine you are
 * sitting at. On Windows a `char16_t *` and a `wchar_t *` are the same
 * sixteen-bit code units, so the result feeds a `W` API after a cast.
 *
 * ## Strict, and why
 *
 * Both directions **reject** malformed input rather than substituting
 * U+FFFD:
 *
 *   - overlong encodings (`C0 80` for NUL, and longer forms generally)
 *   - surrogate code points encoded in UTF-8 (`ED A0 80`, sometimes called
 *     CESU-8 or WTF-8)
 *   - anything above U+10FFFF
 *   - truncated or orphaned continuation bytes
 *   - unpaired surrogates in UTF-16
 *
 * Substitution is right for a text renderer and wrong here. These conversions
 * exist to build filesystem paths and OS arguments, where silently replacing
 * a byte you did not understand means operating on a *different path* than
 * the caller named. An overlong encoding in particular is a classic way to
 * smuggle a `/` past a validator that ran before the conversion.
 *
 * ## Measuring and converting
 *
 * Both functions return the space the result needs, **including the
 * terminator**, and return 0 for invalid input. Pass a NULL destination to
 * measure without converting; pass a destination too small and nothing is
 * written, so a caller cannot mistake a partial result for a whole one:
 *
 *     size_t units = gcu_utf8_to_utf16(path, NULL, 0);
 *     if (!units) { ... invalid UTF-8 ... }
 *     char16_t * wide = malloc(units * sizeof(char16_t));
 *     gcu_utf8_to_utf16(path, wide, units);
 *
 * ## Strings, not paths: the length-delimited family
 *
 * Everything above is about the NUL-terminated pair, and stays as it is. A
 * second pair, gcu_utf8_to_utf16_n() and gcu_utf16_to_utf8_n(), exists for
 * text that is not a path: a script engine's strings (ECMA-262 section 6.1.4
 * makes a String any sequence of 16-bit code units, NUL and unpaired
 * surrogates included), a document's contents, a DOM string. Two things
 * differ, and each is a reason the strict pair cannot serve:
 *
 *   - **Length-delimited.** Input is a pointer and a length, either may hold
 *     NUL, and no terminator is read or written.
 *   - **The caller chooses what an ill-formed input means** (::GCU_Utf_Rule),
 *     because the right answer depends on what the text is for and the
 *     converter cannot know that. There is no default that is right for
 *     everyone, so zero is the one that loses nothing silently: refusal.
 *
 * The three rules:
 *
 *   - ::GCU_UTF_REFUSE: any ill-formed input is ::GCU_UTF_ERR_MALFORMED, with
 *     the offset of the first ill-formed sequence. The same acceptance as the
 *     strict pair. Right when the text is an identifier, a key, or anything
 *     compared or looked up after conversion, where two different inputs
 *     must never become one output.
 *   - ::GCU_UTF_REPLACE: each ill-formed piece becomes U+FFFD. From UTF-8,
 *     the pieces are the Unicode Standard's *maximal subparts* (chapter 3,
 *     "U+FFFD Substitution of Maximal Subparts", the practice the WHATWG
 *     Encoding Standard also requires): the longest prefix of a well-formed
 *     sequence at that point is one U+FFFD, and a byte that starts no
 *     well-formed sequence is one U+FFFD. So `E1 80 41` is U+FFFD then `A`,
 *     and `ED A0 80` (an encoded surrogate) is three. From UTF-16, each
 *     unpaired surrogate is one U+FFFD, which is ECMA-262's own lossy rule
 *     (`String.prototype.toWellFormed`) and the Encoding Standard's UTF-8
 *     encoder. Right for display, for logging, and for handing text to
 *     something that requires well-formed Unicode when losing an unpaired
 *     surrogate is acceptable. The result is always well-formed.
 *   - ::GCU_UTF_CARRY: an unpaired surrogate survives. To UTF-8 it is
 *     written as its three-byte generalized-UTF-8 form (`ED A0 80` for
 *     U+D800), which is the WTF-8 encoding; from UTF-8 that form is accepted
 *     back as the one code unit. Right when the UTF-8 is an internal or
 *     transport form of a UTF-16 string that must come back unchanged: an
 *     engine handing a string to a UTF-8 library and back, or a JSON or DOM
 *     string that legally holds a lone surrogate. UTF-16 to UTF-8 to UTF-16
 *     is then the identity on every input.
 *
 * **Carry carries surrogates and nothing else.** Under ::GCU_UTF_CARRY every
 * other ill-formed UTF-8 - a stray continuation byte, a truncated sequence,
 * a byte that is never UTF-8, an overlong form, a value above U+10FFFF - is
 * still refused, exactly as ::GCU_UTF_REFUSE refuses it. An overlong form or
 * an out-of-range value is not a code unit anyone could have meant, so
 * nothing could be carried; replacing it instead would make the rule do two
 * different things and hide which one happened. And a high surrogate's
 * three-byte form followed directly by a low surrogate's (CESU-8's spelling
 * of a supplementary character) is refused: WTF-8 writes that pair as the
 * one four-byte scalar, and accepting both spellings would give one UTF-16
 * string two UTF-8 forms, so byte equality would stop meaning string
 * equality. The offset reported is where the pair began. The three-byte form
 * is accepted only for a surrogate that really is unpaired.
 *
 * Under ::GCU_UTF_REFUSE and ::GCU_UTF_REPLACE an encoded surrogate in UTF-8
 * is ill-formed like any other sequence, refused or replaced.
 *
 * The contract otherwise follows the strict pair and `base64.h`: a NULL
 * destination measures; a destination too small writes nothing and reports
 * the size needed, with ::GCU_UTF_ERR_CAPACITY kept apart from
 * ::GCU_UTF_ERR_MALFORMED; the whole input is checked before anything is
 * written. Nothing is allocated, nothing is held between calls, and the
 * buffers must not overlap. Measuring a prefix that ends on a code point
 * boundary gives the other encoding's offset for it, which is how a caller
 * maps a UTF-8 byte offset to a UTF-16 index and back.
 *
 *     size_t units;
 *     GCU_Utf_Status s = gcu_utf8_to_utf16_n(text, len, NULL, 0,
 *         GCU_UTF_CARRY, &units, NULL);
 *     ...
 *     s = gcu_utf8_to_utf16_n(text, len, wide, units, GCU_UTF_CARRY,
 *         &units, NULL);
 *
 * Lengths are checked, not trusted: a length larger than any object can be
 * (above `PTRDIFF_MAX` bytes) is ::GCU_UTF_ERR_OVERFLOW before a byte is
 * read, and below that bound no result's size can wrap `size_t`, nor can
 * `units * sizeof(GCU_Char16)`.
 */

#ifndef GHOTI_IO_GCU_UTF_H
#define GHOTI_IO_GCU_UTF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ghoti.io/cutil/macros.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A UTF-16 code unit.
 *
 * Spelled as a fixed-width integer rather than `wchar_t`, which is 16 bits on
 * Windows and 32 on Linux, so a `wchar_t` buffer means two different things.
 * On Windows this is layout-compatible with `wchar_t` and may be cast.
 */
typedef uint16_t GCU_Char16;

/**
 * Convert a NUL-terminated UTF-8 string to UTF-16.
 *
 * @param utf8 The input.  Must be valid, strictly -- see the file comment.
 * @param out Destination, or NULL to measure only.
 * @param out_units Units available in @p out, including the terminator.
 * @return Units required including the terminator, or 0 if @p utf8 is NULL or
 *   not valid UTF-8.  Nothing is written unless @p out is non-NULL and
 *   @p out_units is at least the returned value.
 */
GCU_API size_t gcu_utf8_to_utf16(const char * utf8, GCU_Char16 * out,
    size_t out_units);

/**
 * Convert a NUL-terminated UTF-16 string to UTF-8.
 *
 * @param utf16 The input.  Unpaired surrogates are rejected.
 * @param out Destination, or NULL to measure only.
 * @param out_bytes Bytes available in @p out, including the terminator.
 * @return Bytes required including the terminator, or 0 if @p utf16 is NULL
 *   or contains an unpaired surrogate.  Nothing is written unless @p out is
 *   non-NULL and @p out_bytes is at least the returned value.
 */
GCU_API size_t gcu_utf16_to_utf8(const GCU_Char16 * utf16, char * out,
    size_t out_bytes);

/**
 * Whether a NUL-terminated string is valid UTF-8 by the strict rules above.
 *
 * @param utf8 The string to check.
 * @return true if valid; false if NULL or malformed.
 */
GCU_API bool gcu_utf8_is_valid(const char * utf8);

/**
 * What the length-delimited conversions do with ill-formed input.
 *
 * The file comment says why each exists and when each is right. Zero
 * refuses.
 */
typedef enum GCU_Utf_Rule {
  /** Ill-formed input is ::GCU_UTF_ERR_MALFORMED; nothing is written. */
  GCU_UTF_REFUSE = 0,
  /** Each maximal ill-formed subpart of UTF-8, and each unpaired surrogate
   * of UTF-16, becomes U+FFFD. */
  GCU_UTF_REPLACE,
  /** An unpaired surrogate is carried in its three-byte (WTF-8) form; every
   * other ill-formed UTF-8, and a CESU-8 pair, is refused. */
  GCU_UTF_CARRY,
  GCU_UTF_RULE_COUNT ///< Closes the enum.
} GCU_Utf_Rule;

/** The result of a length-delimited conversion. */
typedef enum GCU_Utf_Status {
  GCU_UTF_OK = 0,
  /** The input is ill-formed under the rule chosen; the offset is reported. */
  GCU_UTF_ERR_MALFORMED,
  /** The destination is too small; nothing was written, and the size
   * needed is reported. */
  GCU_UTF_ERR_CAPACITY,
  /** The input length is larger than any object can be (above
   * `PTRDIFF_MAX` bytes); nothing was read. */
  GCU_UTF_ERR_OVERFLOW,
  /** A NULL pointer with a non-zero length, or a rule out of range. */
  GCU_UTF_ERR_INVALID,
  GCU_UTF_STATUS_COUNT ///< Closes the enum.
} GCU_Utf_Status;

/** A short name for a status, or "unknown". */
GCU_API const char * gcu_utf_status_string(GCU_Utf_Status status);

/**
 * Convert @p n bytes of UTF-8 to UTF-16, by @p rule.
 *
 * NUL is an ordinary character in either direction and no terminator is
 * written. The whole input is checked first; nothing is written unless it is
 * accepted and fits.
 *
 * @param in The input; may be NULL when @p n is 0.
 * @param n Bytes of input.
 * @param out Destination, or NULL to measure (then @p cap must be 0).
 * @param cap Code units available in @p out.
 * @param rule What ill-formed input means; see ::GCU_Utf_Rule.
 * @param written Receives the code units written, or needed when measuring
 *   or on ::GCU_UTF_ERR_CAPACITY; untouched on any other error. May be NULL.
 *   Never more than @p n.
 * @param error_offset On ::GCU_UTF_ERR_MALFORMED, receives the byte offset
 *   where the first refused sequence starts (for a CESU-8 pair under
 *   ::GCU_UTF_CARRY, where the pair starts); untouched otherwise. May be
 *   NULL.
 * @return ::GCU_UTF_OK, or the first problem found, checked in this order:
 *   ::GCU_UTF_ERR_INVALID, ::GCU_UTF_ERR_OVERFLOW, ::GCU_UTF_ERR_MALFORMED,
 *   ::GCU_UTF_ERR_CAPACITY.
 */
GCU_API GCU_Utf_Status gcu_utf8_to_utf16_n(const char * in, size_t n,
    GCU_Char16 * out, size_t cap, GCU_Utf_Rule rule, size_t * written,
    size_t * error_offset);

/**
 * Convert @p n code units of UTF-16 to UTF-8, by @p rule.
 *
 * A high surrogate followed by a low one is a pair, and becomes the one
 * four-byte scalar under every rule. Any other surrogate is unpaired: one
 * U+FFFD under ::GCU_UTF_REPLACE, its three-byte form under
 * ::GCU_UTF_CARRY. Code units are in host order. NUL is an ordinary
 * character and no terminator is written. Nothing is written unless the
 * input is accepted and fits.
 *
 * @param in The input; may be NULL when @p n is 0.
 * @param n Code units of input.
 * @param out Destination, or NULL to measure (then @p cap must be 0).
 * @param cap Bytes available in @p out.
 * @param rule What an unpaired surrogate means; see ::GCU_Utf_Rule.
 * @param written Receives the bytes written, or needed when measuring or on
 *   ::GCU_UTF_ERR_CAPACITY; untouched on any other error. May be NULL. Never
 *   more than `3 * n`.
 * @param error_offset On ::GCU_UTF_ERR_MALFORMED, receives the index of the
 *   first unpaired surrogate; untouched otherwise. May be NULL.
 * @return As gcu_utf8_to_utf16_n(); ::GCU_UTF_ERR_MALFORMED only under
 *   ::GCU_UTF_REFUSE, since every code unit sequence is accepted by the
 *   other two rules.
 */
GCU_API GCU_Utf_Status gcu_utf16_to_utf8_n(const GCU_Char16 * in, size_t n,
    char * out, size_t cap, GCU_Utf_Rule rule, size_t * written,
    size_t * error_offset);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GCU_UTF_H
