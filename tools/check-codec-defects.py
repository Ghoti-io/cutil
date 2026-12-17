#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io CUtil.
"""Plant each way a codec can be wrong and require its tests to notice.

    check-codec-defects.py base64|hex

Environment: CODEC_CC, CODEC_CFLAGS (C compile of src/<codec>.c), CODEC_CXX,
CODEC_CXXFLAGS, CODEC_LIBS (gtest), CODEC_WORK (a scratch directory).

Each plant is an exact replacement in a copy of src/<codec>.c whose anchor is
asserted to occur. The copy is built with test/test-<codec>.cpp into one
program; the plant is caught when that program fails. A plant whose copy does
not build is an error, never a catch. The control (no plant) must pass.
"""
import os
import shlex
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

BASE64_PLANTS = [
    ("data after padding is accepted", "if (d->padded || d->pads) {", "if (d->pads) {"),
    ("the other alphabet is accepted", "return c == '-' ? 62 : c == '_' ? 63 : -1;",
     "return (c == '-' || c == '+') ? 62 : (c == '_' || c == '/') ? 63 : -1;"),
    ("the standard alphabet takes the URL characters", "return c == '+' ? 62 : c == '/' ? 63 : -1;",
     "return (c == '+' || c == '-') ? 62 : (c == '/' || c == '_') ? 63 : -1;"),
    ("trailing bits are ignored when they must be zero", "return !(d->rules & RULE_ZERO_BITS) ||", "return 1 ||"),
    ("whitespace is skipped inside an unfinished padding", "if (d->pads && !(d->rules & RULE_SKIP_IN_PADDING)) {",
     "if (0) {"),
    ("the decoder's padding takes no whitespace", "unsigned rules = RULE_SKIP_SPACE | RULE_SKIP_IN_PADDING;",
     "unsigned rules = RULE_SKIP_SPACE;"),
    ("padding is accepted when forbidden", "(d->rules & RULE_PADDING_FORBIDDEN) || ", ""),
    ("missing padding is accepted when required", "if (d->rules & RULE_PADDING_REQUIRED) {", "if (0) {"),
    ("a short output buffer is not noticed", "if (count > cap) {", "if (count > cap && !(cap + 1)) {"),
    ("the encoded size wraps", "if (!gcu_safe_mul_size(groups, 4, &chars)) {", "if ((chars = groups * 4), 0) {"),
    ("a lone final character is accepted", "if (d->have == 1) {", "if (0) {"),
    ("padding is accepted with fewer than two characters", "d->padded || d->have < 2", "d->padded"),
    ("the decoded size bound is too small", "return (n / 4) * 3 + 3;", "return (n / 4) * 3;"),
    ("vertical tab is skipped as whitespace", "c == '\\n' || c == '\\f'", "c == '\\n' || c == '\\f' || c == '\\v'"),
    ("the error offset is off by one", "STOP(GCU_BASE64_ERR_CHARACTER, i);", "STOP(GCU_BASE64_ERR_CHARACTER, i + 1);"),
    ("padding is always written", "if (padding == GCU_BASE64_ENCODE_PADDING_ALWAYS) {\n      out[o++] = '=';\n      out[o++] = '=';",
     "if (1) {\n      out[o++] = '=';\n      out[o++] = '=';"),
    ("the last group's bytes are miscounted", "d->written += d->have - 1u;", "d->written += d->have;"),
    ("stop-before-partial judges the partial group", "(d->rules & RULE_STOP_BEFORE_PARTIAL) && d->have", "0"),
    ("stop-before-partial reports the partial group read",
     "return settle(d, GCU_BASE64_OK, 0); /* `read` stays", "d->read = d->length;\n    return settle(d, GCU_BASE64_OK, 0); /* `read` stays"),
    ("loose judges the spare bits", "start_decoder(decoder, length, capacity, alphabet, rules);",
     "rules |= RULE_ZERO_BITS;\n  start_decoder(decoder, length, capacity, alphabet, rules);"),
    ("a full group is not reported read", "      d->read = i;\n", ""),
    ("a group that cannot fit is taken", "(room == 1 && d->have == 2) || ", ""),
    ("the target fills one group late", "if (d->written == d->capacity) {", "if (d->written > d->capacity) {"),
    ("a capacity of 0 judges the input", "if (!d->capacity) {", "if (0) {"),
    ("the budget is passed by one", "start + budget : d->length;", "start + budget + 1 : d->length;"),
    ("a held group is stored at the start of the step", "return finish(d, AT(out));", "return finish(d, out);"),
    ("a finished decoder runs again", "if (d->status != GCU_BASE64_MORE) {", "if (0) {"),
    ("only the low byte of a UTF-16 unit is read", "wide ? ((const uint16_t *) in)[i]", "wide ? (uint8_t) ((const uint16_t *) in)[i]"),
]

HEX_PLANTS = [
    ("upper case is refused", "if (c >= 'A' && c <= 'F') {", "if (0) {"),
    ("a letter past f is a digit", "c >= 'a' && c <= 'f'", "c >= 'a' && c <= 'g'"),
    ("the encoder writes upper case", '"0123456789abcdef"', '"0123456789ABCDEF"'),
    ("the encoder swaps the digits", "out[2 * i] = digits[p[i] >> 4];", "out[2 * i] = digits[p[i] & 15];"),
    ("the encoded size wraps", "if (!gcu_safe_mul_size(n, 2, &chars)) {", "if ((chars = n * 2), 0) {"),
    ("an odd length is accepted", "if (d->length & 1) {", "if (0) {"),
    ("a full target is not the end", "while (i < end && d->written < d->capacity) {", "while (i < end) {"),
    ("a short output buffer is not noticed", "if (count > cap) {", "if (count > cap && !(cap + 1)) {"),
    ("a pair is read before it is whole", "d->read = i + 1;", "d->read = i + 2;"),
    ("the error offset is the pair's start", "return settle(d, GCU_HEX_ERR_CHARACTER, i);",
     "return settle(d, GCU_HEX_ERR_CHARACTER, i & ~(size_t) 1);"),
    ("the budget is passed by one", "start + budget : d->length;", "start + budget + 1 : d->length;"),
    ("a high digit is lost between steps", "size_t i = start, stored = 0;", "size_t i = start, stored = 0;\n  d->high = 0;"),
    ("a finished decoder runs again", "if (d->status != GCU_HEX_MORE) {", "if (0) {"),
    ("only the low byte of a UTF-16 unit is read", "wide ? ((const uint16_t *) in)[i]", "wide ? (uint8_t) ((const uint16_t *) in)[i]"),
]


def build_and_run(codec, source_text, work, tag):
    src = os.path.join(work, "%s-%s.c" % (codec, tag))
    obj = os.path.join(work, "%s-%s.o" % (codec, tag))
    exe = os.path.join(work, "test-%s-%s" % (codec, tag))
    with open(src, "w", encoding="utf-8") as handle:
        handle.write(source_text)
    cc = shlex.split(os.environ["CODEC_CC"]) + shlex.split(os.environ["CODEC_CFLAGS"]) + ["-I", os.path.join(ROOT, "include"),
        "-I", os.path.join(ROOT, "build/linux/release/include"), "-c", src, "-o", obj]
    done = subprocess.run(cc, capture_output=True, text=True)
    if done.returncode != 0:
        return None, "the plant did not compile:\n" + done.stderr[-500:]
    cxx = " ".join([os.environ["CODEC_CXX"], os.environ["CODEC_CXXFLAGS"], "-I", shlex.quote(os.path.join(ROOT, "include")),
        "-I", shlex.quote(os.path.join(ROOT, "build/linux/release/include")),
        shlex.quote(os.path.join(ROOT, "test/test-%s.cpp" % codec)), shlex.quote(obj), "-o", shlex.quote(exe),
        os.environ["CODEC_LIBS"]])
    # CODEC_LIBS is the Makefile's TESTFLAGS, a backquoted pkg-config call: it needs a shell.
    done = subprocess.run(cxx, shell=True, capture_output=True, text=True, errors="replace")
    if done.returncode != 0:
        return None, "the test program did not link:\n" + done.stderr[-500:]
    try:
        run = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True, errors="replace", timeout=120)
    except subprocess.TimeoutExpired:
        return -1, ""
    return run.returncode, ""


def main():
    plants = {"base64": BASE64_PLANTS, "hex": HEX_PLANTS}
    if len(sys.argv) != 2 or sys.argv[1] not in plants:
        sys.stderr.write("usage: check-codec-defects.py base64|hex\n")
        return 2
    codec = sys.argv[1]
    name_of_gate = "check-%s-defects" % codec
    work = os.environ["CODEC_WORK"]
    os.makedirs(work, exist_ok=True)
    with open(os.path.join(ROOT, "src/%s.c" % codec), encoding="utf-8") as handle:
        original = handle.read()
    status, why = build_and_run(codec, original, work, "control")
    if status != 0:
        sys.stderr.write("%s: the control must pass (%s)\n" % (name_of_gate, why or "tests failed"))
        return 1
    bad = []
    caught = 0
    for index, (name, anchor, replacement) in enumerate(plants[codec]):
        if original.count(anchor) < 1:
            bad.append("%s: the anchor matches nowhere" % name)
            continue
        status, why = build_and_run(codec, original.replace(anchor, replacement), work, "p%d" % index)
        if status is None:
            bad.append("%s: %s" % (name, why))
        elif status == 0:
            bad.append("%s: NOT CAUGHT" % name)
        else:
            caught += 1
    for line in bad:
        sys.stderr.write("%s: %s\n" % (name_of_gate, line))
    print("%s: %d of %d planted defects caught; the control passes" % (name_of_gate, caught, len(plants[codec])))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
