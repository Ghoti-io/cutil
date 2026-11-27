# UTF-8 and UTF-16

`utf.h` holds two pairs of conversions, for two different jobs.

**Paths and operating-system arguments** use the NUL-terminated pair, `gcu_utf8_to_utf16` and `gcu_utf16_to_utf8`.
They are strict and have no options: a byte they do not understand is refused, never replaced, because a path with a
substituted character names a different file. The header's file comment has the full argument.

**Strings** use the length-delimited pair, `gcu_utf8_to_utf16_n` and `gcu_utf16_to_utf8_n`. A script engine's string
is any sequence of 16-bit code units (ECMA-262 section 6.1.4), so it may hold NUL and unpaired surrogates, and what to
do with an ill-formed piece depends on what the text is for. The caller says, with a `GCU_Utf_Rule`:

| Rule | UTF-8 to UTF-16 | UTF-16 to UTF-8 | Right for |
| --- | --- | --- | --- |
| `GCU_UTF_REFUSE` (zero) | any ill-formed sequence is `GCU_UTF_ERR_MALFORMED`, with its byte offset | an unpaired surrogate is `GCU_UTF_ERR_MALFORMED`, with its index | keys, identifiers, anything compared after conversion |
| `GCU_UTF_REPLACE` | each maximal subpart becomes U+FFFD | each unpaired surrogate becomes U+FFFD | display, logging, a consumer that needs well-formed text |
| `GCU_UTF_CARRY` | an unpaired surrogate's three-byte form is accepted; everything else ill-formed is refused | an unpaired surrogate is written as its three-byte form (WTF-8) | a UTF-8 form of a UTF-16 string that must come back unchanged |

```c
#include <ghoti.io/cutil/utf.h>

const GCU_Char16 units[] = {'a', 0xD800, 0, 'b'};   /* a lone surrogate and a NUL */
char bytes[16];
size_t n;
gcu_utf16_to_utf8_n(units, 4, bytes, sizeof bytes, GCU_UTF_CARRY, &n, NULL);
/* n == 6: 61 ED A0 80 00 62 */
```

## Replacement follows the maximal-subpart practice

From UTF-8, `GCU_UTF_REPLACE` replaces each *maximal subpart* with one U+FFFD (Unicode Standard, chapter 3, "U+FFFD
Substitution of Maximal Subparts"; the WHATWG Encoding Standard requires the same). A maximal subpart is the longest
prefix of a well-formed sequence found at the point of failure, or one byte when no well-formed sequence starts
there. So `E1 80 41` becomes U+FFFD `A`, while `C0 AF` (an overlong) and `ED A0 80` (an encoded surrogate) become one
U+FFFD per byte, since no well-formed sequence begins `C0` or `ED A0`. From UTF-16 each unpaired surrogate is one
U+FFFD, which is ECMA-262's lossy rule (`String.prototype.toWellFormed`).

## Carry carries surrogates and nothing else

Under `GCU_UTF_CARRY`, overlong forms, values above U+10FFFF, truncated sequences, stray continuation bytes and bytes
that are never UTF-8 are refused exactly as `GCU_UTF_REFUSE` refuses them: none of them is a code unit anyone could
have meant. A high surrogate's three-byte form followed directly by a low surrogate's (the CESU-8 spelling of a pair)
is refused too, reported where the pair begins: WTF-8 spells a pair as the four-byte scalar, and accepting both
spellings would give one string two encodings. With that rule, UTF-16 to UTF-8 to UTF-16 is the identity on every
input, and UTF-8 to UTF-16 to UTF-8 is the identity on every input carry accepts.

## The contract

- `out == NULL` (with `cap == 0`) measures; `written` receives the size.
- The whole input is checked before anything is written. A short destination is `GCU_UTF_ERR_CAPACITY`, nothing is
  written, and `written` receives the size needed. Malformed input is reported ahead of a short destination.
- No terminator is read or written. A NULL `in` is allowed with `n == 0`.
- A length above `PTRDIFF_MAX` bytes is `GCU_UTF_ERR_OVERFLOW` before anything is read; below it no size can wrap.
- Code units are in host order. Nothing is allocated and nothing is kept between calls.
- Measuring a prefix that ends on a code point boundary gives the other encoding's offset for it, which maps a UTF-8
  byte offset to a UTF-16 index and back.

## Testing

`test/test-utf-n.cpp` checks both directions under all three rules against a reference written in the test from the
definitions: a `std::u16string` of code units, UTF-8 as bit layout, and the maximal subpart as the longest prefix
found in the set of every prefix of every well-formed encoding. It runs 20,000 generated strings each way, every lone
surrogate alone and in context, every surrogate pair, reversed pairs and CESU-8 pairs, every one- and two-byte input,
every three-byte input after the lead bytes whose ranges are special, the four-byte boundaries, every substring of a
mixed string, and the round trips under carry. `make check-utf-defects` plants twenty-six ways the conversions can be
wrong (a surrogate range off by one, an overlong or out-of-range lead admitted, a subpart miscounted, a CESU-8 pair
accepted, a short buffer or an overlong length not noticed, ...) and requires the tests to notice each one.
