# Hex

`hex.h` encodes and decodes hexadecimal (RFC 4648 section 8) in buffers the caller owns. It allocates nothing, keeps
no global state and reads no locale.

```c
#include <ghoti.io/cutil/hex.h>

char text[64];
size_t n;
gcu_hex_encode("foo", 3, text, sizeof text, &n);                /* "666f6f", n == 6 */

unsigned char bytes[16];
size_t bad;
gcu_hex_decode(text, n, bytes, sizeof bytes, &n, &bad);         /* "foo", n == 3 */
```

The encoder writes lower case. The decoders read either case and nothing else: no whitespace, no `0x`, no
separators, and an even number of characters.

`gcu_hex_decode` is all or nothing, like `gcu_base64_decode`: the whole input is checked before anything is written,
`out == NULL` measures, and it may decode in place.

## Partial results and bounded work

`GCU_Hex_Decoder` follows ECMAScript's `Uint8Array.fromHex` and `setFromHex` (ECMA-262, 17th edition):

- An odd length is an error whatever the target's size, and stores nothing.
- A full target ends the decode successfully, and the rest of the input is not examined.
- On an error, the bytes of the pairs before it are stored; `read` and `written` say how far it got.

```c
GCU_Hex_Decoder d;
gcu_hex_decoder_init(&d, length, capacity);
GCU_Hex_Status s;
do {
  s = gcu_hex_decoder_step(&d, text, target + d.written, 4096);
} while (s == GCU_HEX_MORE);
```

A step examines at most the budget given (`d.work`), and the result is the same for every choice of budgets. `out`
receives only what the step stores, at most `budget / 2 + 1` bytes. The state holds no pointer, so the input and the
target may move between steps. `gcu_hex_decoder_step_utf16` takes UTF-16.

Encoding needs no resumable form: the encodings of consecutive slices, of any lengths, are the encoding of the whole.

## Testing

`test/test-hex.cpp` runs every byte both ways, the all-or-nothing and argument cases, the resumable decoder against
the edition's FromHex transcribed in the test (every string of up to six characters of a small alphabet, and every
UTF-16 code unit), and the step counts of a large input. `make check-hex-defects` plants fourteen ways the codec can
be wrong and requires the tests to notice each one. `make check-oracle-codec` judges it against three engines
([base64.md](base64.md), "Testing").
