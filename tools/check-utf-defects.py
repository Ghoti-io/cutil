#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io CUtil.
"""Plant each way the length-delimited UTF conversions can be wrong and require the tests to notice.

    check-utf-defects.py

Environment: UTF_CC, UTF_CFLAGS (C compile of src/utf.c), UTF_CXX,
UTF_CXXFLAGS (C++ compile of the test), UTF_TEST_CFLAGS (gtest, to compile),
UTF_LIBS (gtest, to link: clang rejects them on a compile), UTF_WORK (a scratch
directory).

Each plant is an exact replacement in a copy of src/utf.c whose anchor is
asserted to match exactly once, so a plant cannot silently land somewhere
else or nowhere. test/test-utf-n.cpp is compiled once and linked with each
copy; the plant is caught when that program fails. A plant whose copy does not
build is an error, never a catch. The control (no plant) must pass.
"""
import os
import shlex
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

PLANTS = [
    ("the high-surrogate range is one short", "return code >= 0xD800u && code <= 0xDBFFu;",
     "return code >= 0xD800u && code <= 0xDBFEu;"),
    ("the low-surrogate range starts one late", "return code >= 0xDC00u && code <= 0xDFFFu;",
     "return code >= 0xDC01u && code <= 0xDFFFu;"),
    ("ED admits one encoded surrogate byte outside carry", "high = 0x9Fu;", "high = 0xA0u;"),
    ("E0 admits a three-byte overlong", "low = 0xA0u;", "low = 0x9Fu;"),
    ("F0 admits a four-byte overlong", "low = 0x90u;", "low = 0x8Fu;"),
    ("F4 admits a value above U+10FFFF", "high = 0x8Fu;", "high = 0x90u;"),
    ("C1 starts a two-byte sequence", "if (first >= 0xC2u && first <= 0xDFu) {",
     "if (first >= 0xC1u && first <= 0xDFu) {"),
    ("F5 starts a four-byte sequence", "else if (first >= 0xF0u && first <= 0xF4u) {",
     "else if (first >= 0xF0u && first <= 0xF5u) {"),
    ("a truncated sequence is one subpart per byte", "// truncated by the end of the input\n      return k;",
     "// truncated by the end of the input\n      return 1;"),
    ("a broken sequence is one subpart per byte",
     "if (next < low || next > high) {\n      *code = GCU_UTF_INVALID;\n      return k;",
     "if (next < low || next > high) {\n      *code = GCU_UTF_INVALID;\n      return 1;"),
    ("the second byte's bounds hold for the third", "    low = 0x80u;\n    high = 0xBFu;\n  }\n  *code = value;",
     "  }\n  *code = value;"),
    ("a CESU-8 pair is accepted under carry", "else if (carry && after_high && is_low_surrogate(code)) {",
     "else if (carry && after_high && is_low_surrogate(code) && 0) {"),
    ("a CESU-8 pair is reported at its second half", "*bad = high_at;", "*bad = i + 0 * high_at;"),
    ("carry replaces the malformations it must refuse",
     "if (rule != GCU_UTF_REPLACE) {\n        *bad = i;", "if (rule == GCU_UTF_REFUSE) {\n        *bad = i;"),
    ("a pair in the last two units is not paired", "if (is_high_surrogate(code) && n - i > 1 &&",
     "if (is_high_surrogate(code) && n - i > 2 &&"),
    ("an unpaired surrogate is carried under replace", "        code = GCU_UTF_REPLACEMENT;\n      }\n      // GCU_UTF_CARRY",
     "      }\n      // GCU_UTF_CARRY"),
    ("an unpaired surrogate is accepted under refuse", "if (rule == GCU_UTF_REFUSE) {\n        *bad = i;\n        return GCU_UTF_ERR_MALFORMED;\n      }\n      if (rule == GCU_UTF_REPLACE)",
     "if (0) {\n        *bad = i;\n        return GCU_UTF_ERR_MALFORMED;\n      }\n      if (rule == GCU_UTF_REPLACE)"),
    ("a short UTF-16 destination is not noticed", "if (cap < units) {", "if (cap + 1 < units) {"),
    ("a short UTF-8 destination is not noticed", "if (cap < bytes) {", "if (cap + 1 < bytes) {"),
    ("the length bound is off by one", "if (n > GCU_UTF_MAX_BYTES / unit) {", "if (n >= GCU_UTF_MAX_BYTES / unit) {"),
    ("the length bound is missing", "if (n > GCU_UTF_MAX_BYTES / unit) {", "if (0 && unit) {"),
    ("the closing rule value is accepted", "(unsigned)rule >= GCU_UTF_RULE_COUNT",
     "(unsigned)rule > GCU_UTF_RULE_COUNT"),
    ("a supplementary character's low half is wrong", "out[o + 1] = (GCU_Char16)(0xDC00u + (code & 0x3FFu));",
     "out[o + 1] = (GCU_Char16)(0xDC00u + (code & 0x3FEu));"),
    ("a pair's scalar is off by one", "code = 0x10000u + ((code - 0xD800u) << 10) + (s[i + 1] - 0xDC00u);",
     "code = 0x10000u + ((code - 0xD800u) << 10) + (s[i + 1] - 0xDBFFu);"),
    ("the measured size undercounts a replacement", "      o += utf8_length_of(code);\n",
     "      o += utf8_length_of(code) - (code == GCU_UTF_REPLACEMENT);\n"),
    ("the refused offset is reported on success too", "  if (written) {\n    *written = units;\n  }",
     "  if (written) {\n    *written = units;\n  }\n  if (error_offset) {\n    *error_offset = 0;\n  }"),
]


def run(cmd, shell=False):
    return subprocess.run(cmd, shell=shell, cwd=ROOT, capture_output=True, text=True, errors="replace")


def link_and_run(source_text, test_obj, work, tag):
    src = os.path.join(work, "utf-%s.c" % tag)
    obj = os.path.join(work, "utf-%s.o" % tag)
    exe = os.path.join(work, "test-utf-n-%s" % tag)
    with open(src, "w", encoding="utf-8") as handle:
        handle.write(source_text)
    done = run(shlex.split(os.environ["UTF_CC"]) + shlex.split(os.environ["UTF_CFLAGS"]) + ["-c", src, "-o", obj])
    if done.returncode != 0:
        return None, "the plant did not compile:\n" + done.stderr[-500:]
    # UTF_LIBS is the Makefile's TESTFLAGS, a backquoted pkg-config call: it needs a shell.
    done = run(" ".join([os.environ["UTF_CXX"], shlex.quote(test_obj), shlex.quote(obj), "-o", shlex.quote(exe),
        os.environ["UTF_LIBS"]]), shell=True)
    if done.returncode != 0:
        return None, "the test program did not link:\n" + done.stderr[-500:]
    return run([exe, "--gtest_brief=1"]).returncode, ""


def main():
    work = os.path.abspath(os.path.join(ROOT, os.environ["UTF_WORK"]))
    os.makedirs(work, exist_ok=True)
    test_obj = os.path.join(work, "test-utf-n.o")
    done = run(" ".join([os.environ["UTF_CXX"], os.environ["UTF_CXXFLAGS"], "-c",
        shlex.quote(os.path.join(ROOT, "test/test-utf-n.cpp")), "-o", shlex.quote(test_obj),
        os.environ["UTF_TEST_CFLAGS"]]), shell=True)
    if done.returncode != 0:
        sys.stderr.write("check-utf-defects: the test did not compile:\n%s\n" % done.stderr[-1000:])
        return 1
    with open(os.path.join(ROOT, "src/utf.c"), encoding="utf-8") as handle:
        original = handle.read()
    status, why = link_and_run(original, test_obj, work, "control")
    if status != 0:
        sys.stderr.write("check-utf-defects: the control must pass (%s)\n" % (why or "tests failed"))
        return 1
    bad = []
    caught = 0
    for index, (name, anchor, replacement) in enumerate(PLANTS):
        count = original.count(anchor)
        if count != 1:
            bad.append("%s: the anchor matches %d times, not once" % (name, count))
            continue
        status, why = link_and_run(original.replace(anchor, replacement), test_obj, work, "p%d" % index)
        if status is None:
            bad.append("%s: %s" % (name, why))
        elif status == 0:
            bad.append("%s: NOT CAUGHT" % name)
        else:
            caught += 1
    for line in bad:
        sys.stderr.write("check-utf-defects: %s\n" % line)
    print("check-utf-defects: %d of %d planted defects caught; the control passes" % (caught, len(PLANTS)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
