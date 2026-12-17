# Base64

`base64.h` encodes and decodes RFC 4648 base64 (sections 4 and 5) in buffers the caller owns. It allocates nothing,
holds no state, reads no locale, and gives the same bytes on every target.

```c
#include <ghoti.io/cutil/base64.h>

char text[64];
size_t n;
gcu_base64_encode("foobar", 6, text, sizeof text,
    GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_ALWAYS, &n);      /* "Zm9vYmFy", n == 8 */

unsigned char bytes[16];
size_t bad;
GCU_Base64_Status s = gcu_base64_decode(text, n, bytes, sizeof bytes, NULL, &n, &bad);
```

## Strictness is a choice you make at the call

Two decoders can disagree about one string. So every choice is a field of `GCU_Base64_Decode_Options`, and passing
`NULL` (or a zero-filled struct) selects the strictest reading, RFC 4648 section 3.5's canonical form:

| Field | Zero value | Other values |
| --- | --- | --- |
| `alphabet` | standard (`+` `/`) | URL (`-` `_`); the other alphabet's two characters are errors |
| `padding` | required | optional (accepted when complete, may be left out); forbidden |
| `whitespace` | rejected | skip ASCII (space, tab, CR, LF, FF), never inside an unfinished padding |
| `trailing_bits` | the spare bits of the last character must be zero | ignored |

`=` is accepted only as the last one or two characters and only to complete a group of four; data after padding is an
error, and so is a final group of one character, which carries no whole byte. A `data:` URI wants whitespace
skipping and optional padding, and says so:

```c
GCU_Base64_Decode_Options o = {GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_PADDING_OPTIONAL,
    GCU_BASE64_WHITESPACE_SKIP_ASCII, GCU_BASE64_TRAILING_BITS_MUST_BE_ZERO};
```

## Results and sizes

`gcu_base64_decode` checks the whole input before it writes anything, so a caller can never mistake a partial result
for a whole one. On an error it reports the offset of the first byte refused (`n` for an error at the end of the
input). Pass `out == NULL` to measure. When the buffer is too small the result is `GCU_BASE64_ERR_CAPACITY` and the
size needed is in `written`. Decoding may be done in place (`out == in`); encoding may not.

`gcu_base64_encoded_size` is exact and reports overflow instead of wrapping; `gcu_base64_decoded_size_max` is an
upper bound that cannot overflow.

## Partial results and bounded work

`GCU_Base64_Decoder` decodes into a target of a fixed size a bounded amount at a time. Its rules are those of
ECMAScript's `Uint8Array.fromBase64` and `setFromBase64` (ECMA-262, 17th edition): space, tab, LF, FF and CR are
skipped anywhere, between the two `=` included, and `GCU_Base64_Last_Chunk` says what to do with the last group.

| Last chunk | A group of 2 or 3 without `=` | Non-zero spare bits |
| --- | --- | --- |
| `STRICT` (zero) | error | error |
| `LOOSE` | decoded | discarded |
| `STOP_BEFORE_PARTIAL` | left unread, no error | discarded |

A group of one character is an error in the first two and left unread in the third. Half a padding (`Zg=`) is an
error except under `STOP_BEFORE_PARTIAL`.

```c
GCU_Base64_Decoder d;
gcu_base64_decoder_init(&d, length, capacity, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_LAST_CHUNK_LOOSE);
GCU_Base64_Status s;
do {
  s = gcu_base64_decoder_step(&d, text, target + d.written, 4096);
  /* Between calls: charge d.work, poll, pause. The text and the target may move. */
} while (s == GCU_BASE64_MORE);
/* d.read characters were consumed and d.written bytes stored, also when s is an error. */
```

- The target being full, or too small for the next group, ends the decode successfully, and nothing after that point
  is examined.
- On an error, the bytes of the whole groups before it are stored and counted.
- A step examines at most the budget given (`d.work`), whitespace and `=` included, and the result is the same for
  every choice of budgets.
- `out` receives only what the step stores, at most `budget + 2` bytes, so a target another thread can see may be
  filled through a scratch buffer. A NULL `out` counts without storing.
- `gcu_base64_decoder_step_utf16` takes UTF-16, for a host whose strings are code units.

The state holds no pointer and nothing needs freeing.

Encoding needs no resumable form. Encode in slices whose length is a multiple of three, the last one whatever is
left: the outputs joined are the encoding of the whole, with either padding choice.

## Testing

`test/test-base64.cpp` runs RFC 4648's vectors, a matrix of malformed inputs with their expected statuses and
offsets, the overflow boundaries, 20,000 random buffers against a bit-at-a-time reference encoder written for the
test, and `test/data/base64-vectors.txt`, 224 encodings made by Python's `base64` module
(`tools/gen-base64-vectors.py` writes the file and `--check` verifies it). The resumable decoder is judged against
the edition's FromBase64 transcribed step by step in the test, over every string of up to six characters of a small
alphabet at six target sizes and 60,000 random ones. `make check-base64-defects` plants twenty-eight ways the codec
can be wrong and requires the tests to notice each one.

`make check-oracle-codec` asks three engines, V8, SpiderMonkey and JavaScriptCore, the same 352,230 calls of the
`Uint8Array` base64 and hex methods (`make oracle-build` builds two of their images; the third is pulled by digest).
SpiderMonkey answers as the library does on every one. V8 and JavaScriptCore store the same bytes on every one, and
differ in one respect that `tools/oracle/codec_diff.py` allows and counts: when `setFromBase64` has filled its
target, they go on to judge or consume text that the edition never examines.
