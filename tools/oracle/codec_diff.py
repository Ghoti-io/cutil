#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io CUtil.
#
# Ghoti.io CUtil is free software: you can redistribute it and/or modify
# it under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Judge the base64 and hex codecs against three ECMAScript engines.

    codec_diff.py <codec-probe>

Every case is a call of `Uint8Array.fromBase64`, `setFromBase64`, `toBase64`,
`fromHex`, `setFromHex` or `toHex`. The same list is answered by V8 (node),
SpiderMonkey and JavaScriptCore, each in its pinned image, and by the probe
(codec_probe.c), which answers through the library. All four answers must be
the same line. For a `set` call the line holds the whole target, filled with
0xaa beforehand, so what an error left written is compared too.

One departure is allowed, in V8 and JavaScriptCore and in `setFromBase64`
only. FromBase64 (ECMA-262, 17th edition) returns as soon as the target is
full or the next group would not fit, and at once for a target of no bytes.
Those two engines go on past that point: they report a SyntaxError for text
the edition never examines, or count trailing whitespace as read. They store
the same bytes. Such a case is allowed only where the library stopped for
the target, the two targets are equal, and the number of such cases is
exactly the one recorded in STOPS_PAST_A_FULL_TARGET. SpiderMonkey follows the
edition and is allowed nothing, so every case is judged.

A case is `<operation> <arguments> <text>`, the text as four hex digits a
UTF-16 code unit (two a byte for the encoders), `-` when empty.
"""

import itertools
import os
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oracle_env

ENGINES = {"node": "node", "spidermonkey": "js", "jsc": "jsc"}
MODES = 3
# How many cases each engine answers differently for the reason in the module's description.
STOPS_PAST_A_FULL_TARGET = {"node": 3550, "spidermonkey": 0, "jsc": 27424}
# Strings whose answers have been argued about: padding, whitespace and partial groups.
NAMED = ["", "=", "==", "A", "A=", "AA", "AA=", "AA==", "AA===", "AAA", "AAA=", "AAA==", "AAAA", "AAAA=",
         "AAAAA", "ZXhhZg", "ZXhhZg=", "ZXhhZg==", "ZXhhZg===", "ZXhhZh", "ZXhhZh==", "ZXhhZg = =",
         "Zg= ", "Zg ==\t", "MjYyZm.9v", "MjYyZg", "MjYyZg===", "x+/y", "x-_y", "Zm9vYmFy", "Zm9v YmFy Zg==",
         "ABCDAA=", "aQ=", "a\ta", "a\na", "a\fa", "a\ra", "a\va", "a\u00a0a", "a\u2028a"]
NAMED_HEX = ["", "0", "00", "000", "aabbcc", "AaBbCc", "aabbzz", "aa bb", "zz", "0x11", "11\u00e9", "1\u0130"]


def units(text):
    return "".join("%04x" % ord(c) for c in text) or "-"


def cases():
    rng = random.Random(0x7E57)

    def strings(alphabet, longest):
        for length in range(longest + 1):
            for chars in itertools.product(alphabet, repeat=length):
                yield "".join(chars)

    def base64_of(text, alphabet, caps):
        for mode in range(MODES):
            yield "F %d %d %s" % (alphabet, mode, units(text))
            for cap in caps:
                yield "D %d %d %d %s" % (alphabet, mode, cap, units(text))

    def hex_of(text, caps):
        yield "G %s" % units(text)
        for cap in caps:
            yield "H %d %s" % (cap, units(text))

    for text in NAMED:
        for alphabet in (0, 1):
            yield from base64_of(text, alphabet, range(12))
    for text in strings("AB/= !", 5):
        yield from base64_of(text, 0, (0, 1, 2, 3, 4, 99))
    for text in strings("A-_+/=", 4):
        yield from base64_of(text, 1, (2, 99))
    pool = "+/-_==  \t\n\v\f\r.\x00\x80\u00a0\u0141\u2028\ud800"
    for _ in range(30000):
        text = "".join(rng.choice("ABQgz09Zm") if rng.random() < 0.8 else rng.choice(pool)
                       for _ in range(rng.randrange(40)))
        yield "D %d %d %d %s" % (rng.randrange(2), rng.randrange(MODES), rng.randrange(36), units(text))

    for text in NAMED_HEX:
        yield from hex_of(text, range(6))
    for text in strings("09aFg \u00e9", 5):
        yield from hex_of(text, (0, 1, 2, 9))
    for _ in range(10000):
        text = "".join(rng.choice("0123456789abcdefABCDEF") if rng.random() < 0.95 else rng.choice(" gG\u0141\u0030x")
                       for _ in range(rng.randrange(40)))
        yield "H %d %s" % (rng.randrange(24), units(text))

    for length in list(range(48)) + [255, 256, 257, 1000]:
        for _ in range(4):
            data = bytes(rng.randrange(256) for _ in range(length)).hex() or "-"
            yield "X %s" % data
            for alphabet in (0, 1):
                for omit in (0, 1):
                    yield "E %d %d %s" % (alphabet, omit, data)


# Run by each engine after `const CASES = [...]`. It uses nothing but the language.
DRIVER = r"""
var emit = typeof print === "function" ? print : console.log;
var MODES = ["strict", "loose", "stop-before-partial"];
var ALPHABETS = ["base64", "base64url"];
function hex2(b) { var s = ""; for (var i = 0; i < b.length; i++) s += (256 + b[i]).toString(16).slice(1); return s || "-"; }
function bytes(h) { if (h === "-") h = ""; var b = new Uint8Array(h.length / 2);
  for (var i = 0; i < b.length; i++) b[i] = parseInt(h.substr(2 * i, 2), 16); return b; }
function text(u) { if (u === "-") return ""; var s = "";
  for (var i = 0; i < u.length; i += 4) s += String.fromCharCode(parseInt(u.substr(i, 4), 16)); return s; }
function set(cap, call) {
  var target = new Uint8Array(cap).fill(0xaa);
  try { var r = call(target); return "ok " + r.read + " " + r.written + " " + hex2(target); }
  catch (e) { if (!(e instanceof SyntaxError)) throw e; return "err " + hex2(target); }
}
function from(call) {
  try { return "ok " + hex2(call()); }
  catch (e) { if (!(e instanceof SyntaxError)) throw e; return "err"; }
}
function answer(line) {
  var f = line.split(" ");
  var options = function () { return { alphabet: ALPHABETS[+f[1]], lastChunkHandling: MODES[+f[2]] }; };
  switch (f[0]) {
    case "D": return set(+f[3], function (t) { return t.setFromBase64(text(f[4]), options()); });
    case "F": return from(function () { return Uint8Array.fromBase64(text(f[3]), options()); });
    case "H": return set(+f[1], function (t) { return t.setFromHex(text(f[2])); });
    case "G": return from(function () { return Uint8Array.fromHex(text(f[1])); });
    case "X": return "=" + bytes(f[1]).toHex();
    case "E": return "=" + bytes(f[3]).toBase64({ alphabet: ALPHABETS[+f[1]], omitPadding: f[2] === "1" });
  }
}
for (var i = 0; i < CASES.length; i += 1000) emit(CASES.slice(i, i + 1000).map(answer).join("\n"));
"""


def stopped_for_the_target(case, ours, theirs):
    """Whether a difference is the one the module's description allows."""
    fields = case.split()
    mine, other = ours.split(), theirs.split()
    if fields[0] != "D" or mine[0] != "ok" or mine[-1] != other[-1]:
        return False
    capacity, read, written = int(fields[3]), int(mine[1]), int(mine[2])
    length = 0 if fields[4] == "-" else len(fields[4]) // 4
    return read < length and capacity - written <= 2


def answers(argv, stdin=None):
    done = subprocess.run(argv, input=stdin, capture_output=True, text=True)
    if done.returncode != 0:
        sys.stderr.write("codec_diff: %s exited %d\n%s\n" % (" ".join(argv[:6]), done.returncode, done.stderr[-2000:]))
        sys.exit(1)
    return done.stdout.splitlines()


def main(argv):
    if len(argv) != 2:
        sys.stderr.write("usage: codec_diff.py <codec-probe>\n")
        return 2
    every = list(cases())
    ours = answers([argv[1]], "\n".join(every) + "\n")
    failures = 0
    if len(ours) != len(every):
        sys.stderr.write("codec_diff: %d cases, %d answers from the probe\n" % (len(every), len(ours)))
        return 1
    with tempfile.TemporaryDirectory() as work:
        script = os.path.join(work, "cases.js")
        with open(script, "w", encoding="utf-8") as handle:
            handle.write('const CASES = [\n%s];\n' % "".join('"%s",\n' % c for c in every))
            handle.write(DRIVER)
        for name, binary in ENGINES.items():
            theirs = answers(oracle_env.command(name, [binary, script], scratch=work))
            if len(theirs) != len(every):
                sys.stderr.write("codec_diff: %s answered %d of %d\n" % (name, len(theirs), len(every)))
                failures += 1
            differ = [i for i, (a, b) in enumerate(zip(ours, theirs)) if a != b]
            allowed = [i for i in differ
                       if STOPS_PAST_A_FULL_TARGET[name] and stopped_for_the_target(every[i], ours[i], theirs[i])]
            wrong = sorted(set(differ) - set(allowed))
            for i in wrong[:10]:
                sys.stderr.write("codec_diff: %s: %r: library %r, engine %r\n" % (name, every[i], ours[i], theirs[i]))
            failures += len(wrong)
            if len(allowed) != STOPS_PAST_A_FULL_TARGET[name]:
                sys.stderr.write("codec_diff: %s: %d cases past a full target, %d recorded\n"
                                 % (name, len(allowed), STOPS_PAST_A_FULL_TARGET[name]))
                failures += 1
            print("codec_diff: %s: %d cases, %d differ unexpectedly, %d past a full target"
                  % (name, len(every), len(wrong), len(allowed)))
    errors = sum(1 for line in ours if line.startswith("err"))
    print("codec_diff: %d of the cases are refusals" % errors)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
