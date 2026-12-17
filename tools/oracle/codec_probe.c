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
 * The library's side of codec_diff.py: answer each case read from standard input with one line.
 *
 * A decode is run through the stepped decoder with several budgets and, when every code unit fits a byte, through
 * both input widths. They must all give one answer; where they do not, the line says so, and no engine says that.
 */

#include <ghoti.io/cutil/base64.h>
#include <ghoti.io/cutil/hex.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LONGEST = 4200 };

static char g_line[4 * LONGEST + 64];
static char g_narrow[LONGEST];
static uint16_t g_wide[LONGEST];
static size_t g_length;
static bool g_fits_byte;

static unsigned nibble(char c) {
  return c <= '9' ? (unsigned) (c - '0') : (unsigned) (c - 'a') + 10u;
}

/** Read `-` or `digits` hex digits a unit. */
static void read_units(const char * hex, size_t digits) {
  g_length = hex[0] == '-' ? 0 : strlen(hex) / digits;
  g_fits_byte = true;
  for (size_t i = 0; i < g_length; i++) {
    unsigned v = 0;
    for (size_t j = 0; j < digits; j++) {
      v = v * 16 + nibble(hex[digits * i + j]);
    }
    g_wide[i] = (uint16_t) v;
    g_narrow[i] = (char) v;
    g_fits_byte = g_fits_byte && v <= 0xff;
  }
}

static void print_hex(const uint8_t * p, size_t n) {
  if (!n) {
    putchar('-');
  }
  for (size_t i = 0; i < n; i++) {
    printf("%02x", p[i]);
  }
}

/* One run of a decode: how it ended, and the whole target. */
typedef struct {
  bool ok;
  size_t read, written;
  uint8_t target[LONGEST];
} Run;

static Run run_base64(int alphabet, int mode, size_t capacity, size_t budget, bool wide) {
  Run r;
  memset(r.target, 0xaa, sizeof r.target);
  GCU_Base64_Decoder d;
  gcu_base64_decoder_init(&d, g_length, capacity, (GCU_Base64_Alphabet) alphabet, (GCU_Base64_Last_Chunk) mode);
  GCU_Base64_Status s;
  do {
    s = wide ? gcu_base64_decoder_step_utf16(&d, g_wide, r.target + d.written, budget)
             : gcu_base64_decoder_step(&d, g_narrow, r.target + d.written, budget);
  } while (s == GCU_BASE64_MORE);
  r.ok = s == GCU_BASE64_OK;
  r.read = d.read;
  r.written = d.written;
  return r;
}

static Run run_hex(size_t capacity, size_t budget, bool wide) {
  Run r;
  memset(r.target, 0xaa, sizeof r.target);
  GCU_Hex_Decoder d;
  gcu_hex_decoder_init(&d, g_length, capacity);
  GCU_Hex_Status s;
  do {
    s = wide ? gcu_hex_decoder_step_utf16(&d, g_wide, r.target + d.written, budget)
             : gcu_hex_decoder_step(&d, g_narrow, r.target + d.written, budget);
  } while (s == GCU_HEX_MORE);
  r.ok = s == GCU_HEX_OK;
  r.read = d.read;
  r.written = d.written;
  return r;
}

static bool same(const Run * a, const Run * b) {
  return a->ok == b->ok && a->read == b->read && a->written == b->written &&
      !memcmp(a->target, b->target, sizeof a->target);
}

/** The answer to a decode; `set` is the form that fills a target of `capacity` bytes. */
static void decode(bool hex, bool set, int alphabet, int mode, size_t capacity) {
  static const size_t budgets[] = {SIZE_MAX, 1, 3};
  static Run first, other;
  size_t cap = set ? capacity : LONGEST;
  first = hex ? run_hex(cap, SIZE_MAX, true) : run_base64(alphabet, mode, cap, SIZE_MAX, true);
  for (size_t b = 0; b < sizeof budgets / sizeof budgets[0]; b++) {
    for (int wide = 0; wide < 2; wide++) {
      if (!wide && !g_fits_byte) {
        continue;
      }
      other = hex ? run_hex(cap, budgets[b], wide) : run_base64(alphabet, mode, cap, budgets[b], wide);
      if (!same(&first, &other)) {
        printf("the runs differ at budget %zu, wide %d\n", budgets[b], wide);
        return;
      }
    }
  }
  if (!set) {
    if (first.ok) {
      printf("ok ");
      print_hex(first.target, first.written);
      putchar('\n');
    } else {
      puts("err");
    }
    return;
  }
  if (first.ok) {
    printf("ok %zu %zu ", first.read, first.written);
  } else {
    printf("err ");
  }
  print_hex(first.target, capacity);
  putchar('\n');
}

int main(void) {
  static char out[4 * LONGEST];
  while (fgets(g_line, sizeof g_line, stdin)) {
    g_line[strcspn(g_line, "\n")] = '\0';
    char * f[5] = {0};
    int n = 0;
    for (char * t = strtok(g_line, " "); t && n < 5; t = strtok(NULL, " ")) {
      f[n++] = t;
    }
    size_t written = 0;
    switch (f[0][0]) {
      case 'D': read_units(f[4], 4); decode(false, true, atoi(f[1]), atoi(f[2]), (size_t) atoi(f[3])); break;
      case 'F': read_units(f[3], 4); decode(false, false, atoi(f[1]), atoi(f[2]), 0); break;
      case 'H': read_units(f[2], 4); decode(true, true, 0, 0, (size_t) atoi(f[1])); break;
      case 'G': read_units(f[1], 4); decode(true, false, 0, 0, 0); break;
      case 'X':
        read_units(f[1], 2);
        gcu_hex_encode(g_narrow, g_length, out, sizeof out, &written);
        printf("=%.*s\n", (int) written, out);
        break;
      case 'E':
        read_units(f[3], 2);
        gcu_base64_encode(g_narrow, g_length, out, sizeof out, (GCU_Base64_Alphabet) atoi(f[1]),
            atoi(f[2]) ? GCU_BASE64_ENCODE_PADDING_NONE : GCU_BASE64_ENCODE_PADDING_ALWAYS, &written);
        printf("=%.*s\n", (int) written, out);
        break;
      default:
        fprintf(stderr, "codec_probe: unknown case %s\n", f[0]);
        return 1;
    }
  }
  return 0;
}
