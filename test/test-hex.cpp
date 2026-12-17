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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include <ghoti.io/cutil/hex.h>

using namespace std;

namespace {

// ECMA-262 17th edition, FromHex, step by step, over code units: the judge.
struct Spec {
  bool error = false;
  size_t read = 0;
  string bytes;
};

int digit(char16_t c) {
  const char * digits = "0123456789abcdefABCDEF";
  const char * at = c && c < 128 ? strchr(digits, (char) c) : nullptr;
  if (!at) {
    return -1;
  }
  int v = (int) (at - digits);
  return v < 16 ? v : v - 6;
}

Spec spec_decode(const u16string & s, size_t max_length) {
  Spec r;
  if (s.size() % 2) {
    r.error = true;
    return r;
  }
  while (r.read < s.size() && r.bytes.size() < max_length) {
    int a = digit(s[r.read]), b = digit(s[r.read + 1]);
    if (a < 0 || b < 0) {
      r.error = true;
      return r;
    }
    r.read += 2;
    r.bytes += (char) (a * 16 + b);
  }
  return r;
}

struct Stepped {
  GCU_Hex_Status status;
  size_t read, written, error_offset;
  string bytes;
};

// Every step is given exactly its stated output room, on the heap. A `budget` of 0 means vary it.
template <typename Unit>
Stepped stepped(const Unit * in, size_t n, size_t cap, size_t budget) {
  GCU_Hex_Decoder d;
  EXPECT_EQ(gcu_hex_decoder_init(&d, n, cap), GCU_HEX_OK);
  Stepped r;
  size_t turn = 0, total = 0;
  for (;;) {
    size_t work = budget ? budget : 1 + (turn * 5 + n) % 4;
    turn++;
    vector<char> room(min(work, n) / 2 + 1, '\x7f');
    size_t before = d.written;
    if constexpr (sizeof(Unit) == 1) {
      r.status = gcu_hex_decoder_step(&d, (const char *) in, room.data(), work);
    } else {
      r.status = gcu_hex_decoder_step_utf16(&d, (const uint16_t *) in, room.data(), work);
    }
    EXPECT_LE(d.work, work);
    EXPECT_LE(d.written, cap);
    total += d.work;
    r.bytes.append(room.data(), d.written - before);
    for (size_t i = d.written - before; i < room.size(); i++) {
      EXPECT_EQ(room[i], '\x7f') << "stored more than it counted";
    }
    if (r.status != GCU_HEX_MORE) {
      break;
    }
    EXPECT_GT(d.work, 0u) << "a step made no progress";
    if (turn > n + 2) {
      ADD_FAILURE() << "does not finish";
      break;
    }
  }
  EXPECT_LE(total, n) << "examined a unit twice";
  r.read = d.read;
  r.written = d.written;
  r.error_offset = d.error_offset;
  return r;
}

void judge(const string & in, size_t cap, size_t budget) {
  u16string wide;
  for (unsigned char c : in) {
    wide += c;
  }
  Spec want = spec_decode(wide, cap);
  string where = "'" + in + "' cap " + to_string(cap) + " budget " + to_string(budget);
  for (int w = 0; w < 2; w++) {
    Stepped got = w ? stepped(wide.data(), wide.size(), cap, budget) : stepped(in.data(), in.size(), cap, budget);
    ASSERT_EQ(got.status != GCU_HEX_OK, want.error) << where;
    ASSERT_EQ(got.bytes, want.bytes) << where;
    ASSERT_EQ(got.written, want.bytes.size()) << where;
    ASSERT_EQ(got.read, want.read) << where;
  }
}

}  // namespace

TEST(Hex, EveryByteBothWays) {
  string bytes;
  for (int i = 0; i < 256; i++) {
    bytes += (char) i;
  }
  string text(512 + 4, '\x7f');
  size_t written = 0;
  ASSERT_EQ(gcu_hex_encode(bytes.data(), 256, text.data(), 512, &written), GCU_HEX_OK);
  EXPECT_EQ(written, 512u);
  EXPECT_EQ(text.substr(512), string(4, '\x7f'));
  string want;
  for (int i = 0; i < 256; i++) {
    char pair[3];
    snprintf(pair, sizeof pair, "%02x", i);
    want += pair;
  }
  EXPECT_EQ(text.substr(0, 512), want);
  string back(257, '\x7f');
  ASSERT_EQ(gcu_hex_decode(want.data(), 512, back.data(), 256, &written, NULL), GCU_HEX_OK);
  EXPECT_EQ(back.substr(0, 256), bytes);
  EXPECT_EQ(back[256], '\x7f');
  for (char & c : want) {
    c = (char) toupper((unsigned char) c);
  }
  ASSERT_EQ(gcu_hex_decode(want.data(), 512, back.data(), 256, &written, NULL), GCU_HEX_OK);
  EXPECT_EQ(back.substr(0, 256), bytes);
}

TEST(Hex, WholeDecodeIsAllOrNothing) {
  char out[4] = {'x', 'x', 'x', 'x'};
  size_t written = 77, offset = 77;
  EXPECT_EQ(gcu_hex_decode("0001zz", 6, out, 4, &written, &offset), GCU_HEX_ERR_CHARACTER);
  EXPECT_EQ(offset, 4u);
  EXPECT_EQ(written, 77u);
  EXPECT_EQ(string(out, 4), "xxxx");
  EXPECT_EQ(gcu_hex_decode("000", 3, out, 4, &written, &offset), GCU_HEX_ERR_LENGTH);
  EXPECT_EQ(offset, 3u);
  EXPECT_EQ(gcu_hex_decode("zz0", 3, out, 4, &written, &offset), GCU_HEX_ERR_LENGTH);
  EXPECT_EQ(gcu_hex_decode("414243", 6, out, 2, &written, &offset), GCU_HEX_ERR_CAPACITY);
  EXPECT_EQ(written, 3u);
  EXPECT_EQ(string(out, 4), "xxxx");
  EXPECT_EQ(gcu_hex_decode("414243", 6, NULL, 0, &written, &offset), GCU_HEX_OK);
  EXPECT_EQ(written, 3u);
  EXPECT_EQ(gcu_hex_decode(NULL, 0, NULL, 0, &written, NULL), GCU_HEX_OK);
  EXPECT_EQ(written, 0u);
  char buffer[] = "666f6f";
  EXPECT_EQ(gcu_hex_decode(buffer, 6, buffer, 6, &written, NULL), GCU_HEX_OK);
  EXPECT_EQ(string(buffer, written), "foo");
}

TEST(Hex, EncodeSizesAndArguments) {
  char out[8];
  size_t written = 0, size = 7;
  EXPECT_EQ(gcu_hex_encode("abc", 3, out, 5, &written), GCU_HEX_ERR_CAPACITY);
  EXPECT_EQ(written, 6u);
  EXPECT_EQ(gcu_hex_encode("", 0, NULL, 0, &written), GCU_HEX_OK);
  EXPECT_EQ(gcu_hex_encode(NULL, 1, out, 8, &written), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_encode("a", 1, NULL, 8, &written), GCU_HEX_ERR_INVALID);
  EXPECT_FALSE(gcu_hex_encoded_size(SIZE_MAX / 2 + 1, &size));
  EXPECT_EQ(size, 7u);
  EXPECT_TRUE(gcu_hex_encoded_size(SIZE_MAX / 2, &size));
  EXPECT_EQ(size, SIZE_MAX - 1);
  EXPECT_EQ(gcu_hex_encode("x", SIZE_MAX, NULL, 0, &written), GCU_HEX_ERR_OVERFLOW);
  EXPECT_EQ(gcu_hex_decode(NULL, 2, out, 8, &written, NULL), GCU_HEX_ERR_INVALID);
  EXPECT_STREQ(gcu_hex_status_string((GCU_Hex_Status) 99), "unknown");
  for (int s = 0; s < GCU_HEX_STATUS_COUNT; s++) {
    EXPECT_STRNE(gcu_hex_status_string((GCU_Hex_Status) s), "unknown") << s;
  }
}

TEST(HexDecoder, EveryShortStringAgainstTheSpecification) {
  const char alphabet[] = {'0', '9', 'a', 'F', 'g', ' ', '\x80'};
  const size_t k = sizeof alphabet;
  for (size_t len = 0, count = 1; len <= 6; len++, count *= k) {
    for (size_t code = 0; code < count; code++) {
      string in;
      for (size_t i = 0, c = code; i < len; i++, c /= k) {
        in += alphabet[c % k];
      }
      for (size_t cap = 0; cap <= 3; cap++) {
        judge(in, cap, (code + cap) % 3);
        if (HasFatalFailure()) {
          return;
        }
      }
    }
  }
}

TEST(HexDecoder, EveryCodeUnitIsADigitOrNot) {
  for (uint32_t c = 0; c < 0x10000; c++) {
    const uint16_t pair[] = {'1', (uint16_t) c};
    Stepped got = stepped(pair, 2, 1, SIZE_MAX);
    int v = digit((char16_t) c);
    ASSERT_EQ(got.status, v < 0 ? GCU_HEX_ERR_CHARACTER : GCU_HEX_OK) << c;
    if (v >= 0) {
      ASSERT_EQ(got.bytes, string(1, (char) (16 + v))) << c;
    } else {
      ASSERT_EQ(got.error_offset, 1u) << c;
    }
  }
}

TEST(HexDecoder, PartialResults) {
  Stepped got = stepped("aabbzzcc", 8, 9, 1);
  EXPECT_EQ(got.status, GCU_HEX_ERR_CHARACTER);
  EXPECT_EQ(got.read, 4u);
  EXPECT_EQ(got.bytes, "\xaa\xbb");
  EXPECT_EQ(got.error_offset, 4u);
  got = stepped("aabbzzcc", 8, 2, SIZE_MAX);  // a full target: the rest is not judged
  EXPECT_EQ(got.status, GCU_HEX_OK);
  EXPECT_EQ(got.read, 4u);
  got = stepped("aab", 3, 0, SIZE_MAX);  // an odd length is judged before the target
  EXPECT_EQ(got.status, GCU_HEX_ERR_LENGTH);
  EXPECT_EQ(got.written, 0u);
  EXPECT_EQ(got.error_offset, 3u);
  got = stepped("zz", 2, 0, SIZE_MAX);
  EXPECT_EQ(got.status, GCU_HEX_OK);
}

TEST(HexDecoder, AnErrorStays) {
  GCU_Hex_Decoder d;
  ASSERT_EQ(gcu_hex_decoder_init(&d, 2, 1), GCU_HEX_OK);
  EXPECT_EQ(gcu_hex_decoder_step(&d, "zz", NULL, 8), GCU_HEX_ERR_CHARACTER);
  EXPECT_EQ(gcu_hex_decoder_step(&d, "00", NULL, 8), GCU_HEX_ERR_CHARACTER);
  EXPECT_EQ(d.work, 0u);
  EXPECT_EQ(d.written, 0u);
}

TEST(HexDecoder, ALargeInputTakesTheStepsItsBudgetSays) {
  const size_t n = size_t(1) << 20;
  string in(n, 'f');
  GCU_Hex_Decoder d;
  ASSERT_EQ(gcu_hex_decoder_init(&d, n, SIZE_MAX), GCU_HEX_OK);
  size_t steps = 0;
  GCU_Hex_Status s;
  do {
    s = gcu_hex_decoder_step(&d, in.data(), NULL, 4096);
    ASSERT_LE(d.work, 4096u);
    steps++;
  } while (s == GCU_HEX_MORE && steps <= n);
  EXPECT_EQ(s, GCU_HEX_OK);
  EXPECT_EQ(steps, n / 4096);
  EXPECT_EQ(d.written, n / 2);
  EXPECT_EQ(gcu_hex_decoder_step(&d, in.data(), NULL, 8), GCU_HEX_OK);
  EXPECT_EQ(d.work, 0u);
  EXPECT_EQ(d.written, n / 2);
}

TEST(HexDecoder, InvalidArguments) {
  GCU_Hex_Decoder d;
  const uint16_t wide[] = {'0', '1'};
  EXPECT_EQ(gcu_hex_decoder_init(NULL, 2, 1), GCU_HEX_ERR_INVALID);
  ASSERT_EQ(gcu_hex_decoder_init(&d, 2, 1), GCU_HEX_OK);
  EXPECT_EQ(gcu_hex_decoder_step(NULL, "01", NULL, 8), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_decoder_step(&d, NULL, NULL, 8), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_decoder_step(&d, "01", NULL, 0), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_decoder_step_utf16(NULL, wide, NULL, 8), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_decoder_step_utf16(&d, NULL, NULL, 8), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_decoder_step_utf16(&d, wide, NULL, 0), GCU_HEX_ERR_INVALID);
  EXPECT_EQ(gcu_hex_decoder_step_utf16(&d, wide, NULL, 8), GCU_HEX_OK);
  EXPECT_EQ(d.written, 1u);
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
