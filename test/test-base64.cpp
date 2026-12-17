#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include <ghoti.io/cutil/base64.h>

using namespace std;

namespace {

GCU_Base64_Decode_Options strict() {
  GCU_Base64_Decode_Options o;
  memset(&o, 0, sizeof o);
  return o;
}

string encode(const string & in, GCU_Base64_Alphabet a = GCU_BASE64_ALPHABET_STANDARD,
    GCU_Base64_Encode_Padding p = GCU_BASE64_ENCODE_PADDING_ALWAYS) {
  size_t need = 0;
  EXPECT_TRUE(gcu_base64_encoded_size(in.size(), p, &need));
  string buffer(need + 8, '\x7f');  // the guard bytes after the result must stay untouched
  size_t written = 0;
  EXPECT_EQ(gcu_base64_encode(in.data(), in.size(), buffer.data(), need, a, p, &written), GCU_BASE64_OK);
  EXPECT_EQ(written, need);
  EXPECT_EQ(buffer.substr(need), string(8, '\x7f')) << "wrote past the size it reported";
  return buffer.substr(0, need);
}

struct Decoded {
  GCU_Base64_Status status;
  string bytes;
  size_t offset;
};

Decoded decode(const string & in, const GCU_Base64_Decode_Options & o) {
  Decoded d;
  d.offset = 12345;
  string out(gcu_base64_decoded_size_max(in.size()) + 1, '\x7f');
  size_t written = 0;
  d.status = gcu_base64_decode(in.data(), in.size(), out.data(), out.size() - 1, &o, &written, &d.offset);
  if (d.status == GCU_BASE64_OK) {
    d.bytes = out.substr(0, written);
    EXPECT_EQ(out.back(), '\x7f') << "wrote past the end of the capacity";
  } else {
    for (size_t i = 0; i < out.size(); i++) {
      EXPECT_EQ(out[i], '\x7f') << "wrote on an error, at " << i;
    }
  }
  return d;
}

// An independent encoder: one bit at a time, sharing nothing with the codec's grouping.
string reference_encode(const string & in, const char * table, bool pad) {
  string out;
  uint32_t acc = 0;
  int bits = 0;
  for (unsigned char c : in) {
    for (int b = 7; b >= 0; b--) {
      acc = (acc << 1) | ((c >> b) & 1);
      if (++bits == 6) {
        out += table[acc & 63];
        acc = 0;
        bits = 0;
      }
    }
  }
  if (bits) {
    out += table[(acc << (6 - bits)) & 63];
  }
  if (pad) {
    while (out.size() % 4) {
      out += '=';
    }
  }
  return out;
}

const char * kStd = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const char * kUrl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

}  // namespace

TEST(Base64, Rfc4648Section10Vectors) {
  const char * plain[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
  const char * coded[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
  for (int i = 0; i < 7; i++) {
    EXPECT_EQ(encode(plain[i]), coded[i]) << plain[i];
    Decoded d = decode(coded[i], strict());
    EXPECT_EQ(d.status, GCU_BASE64_OK) << coded[i];
    EXPECT_EQ(d.bytes, plain[i]);
  }
}

TEST(Base64, NoPaddingEncoding) {
  EXPECT_EQ(encode("f", GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_NONE), "Zg");
  EXPECT_EQ(encode("fo", GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_NONE), "Zm8");
  EXPECT_EQ(encode("foo", GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_NONE), "Zm9v");
}

TEST(Base64, UrlAlphabet) {
  string bytes("\xfb\xef\xbe\xff\xff\xff", 6);
  EXPECT_EQ(encode(bytes), "++++////");
  EXPECT_EQ(encode(bytes, GCU_BASE64_ALPHABET_URL), "----____");
  GCU_Base64_Decode_Options url = strict();
  url.alphabet = GCU_BASE64_ALPHABET_URL;
  EXPECT_EQ(decode("----____", url).bytes, bytes);
  Decoded d = decode("++++////", url);  // the other alphabet's characters
  EXPECT_EQ(d.status, GCU_BASE64_ERR_CHARACTER);
  EXPECT_EQ(d.offset, 0u);
  d = decode("----____", strict());
  EXPECT_EQ(d.status, GCU_BASE64_ERR_CHARACTER);
  EXPECT_EQ(d.offset, 0u);
}

struct Row {
  const char * input;
  GCU_Base64_Padding padding;
  GCU_Base64_Whitespace whitespace;
  GCU_Base64_Trailing_Bits trailing;
  GCU_Base64_Status status;
  size_t offset;
  const char * bytes;
};

TEST(Base64, TheMatrix) {
  const auto R = GCU_BASE64_PADDING_REQUIRED, O = GCU_BASE64_PADDING_OPTIONAL, F = GCU_BASE64_PADDING_FORBIDDEN;
  const auto REJ = GCU_BASE64_WHITESPACE_REJECT, SKIP = GCU_BASE64_WHITESPACE_SKIP_ASCII;
  const auto ZERO = GCU_BASE64_TRAILING_BITS_MUST_BE_ZERO, IGN = GCU_BASE64_TRAILING_BITS_IGNORE;
  const Row rows[] = {
      // padding
      {"Zg==", R, REJ, ZERO, GCU_BASE64_OK, 0, "f"},
      {"Zg", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 2, ""},
      {"Zg", O, REJ, ZERO, GCU_BASE64_OK, 0, "f"},
      {"Zg", F, REJ, ZERO, GCU_BASE64_OK, 0, "f"},
      {"Zg==", F, REJ, ZERO, GCU_BASE64_ERR_PADDING, 2, ""},
      {"Zg=", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 3, ""},
      {"Zg=", O, REJ, ZERO, GCU_BASE64_ERR_PADDING, 3, ""},
      {"Zg===", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 4, ""},
      {"Zm9v=", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 4, ""},
      {"=Zg=", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 0, ""},
      {"Z=", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 1, ""},
      {"Zg==Zm9v", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 4, ""},
      {"Zg==Zg==", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 4, ""},
      {"Zm8=", R, REJ, ZERO, GCU_BASE64_OK, 0, "fo"},
      {"Zm8", O, REJ, ZERO, GCU_BASE64_OK, 0, "fo"},
      {"Zm8", R, REJ, ZERO, GCU_BASE64_ERR_PADDING, 3, ""},
      // length
      {"Z", O, REJ, ZERO, GCU_BASE64_ERR_LENGTH, 1, ""},
      {"Zm9vY", O, REJ, ZERO, GCU_BASE64_ERR_LENGTH, 5, ""},
      {"Zm9vY", R, REJ, ZERO, GCU_BASE64_ERR_LENGTH, 5, ""},
      // trailing bits
      {"Zh==", R, REJ, ZERO, GCU_BASE64_ERR_TRAILING_BITS, 1, ""},
      {"Zh==", R, REJ, IGN, GCU_BASE64_OK, 0, "f"},
      {"Zm9=", R, REJ, ZERO, GCU_BASE64_ERR_TRAILING_BITS, 2, ""},
      {"Zm9=", R, REJ, IGN, GCU_BASE64_OK, 0, "fo"},
      {"Zh", O, REJ, ZERO, GCU_BASE64_ERR_TRAILING_BITS, 1, ""},
      {"Zh", O, REJ, IGN, GCU_BASE64_OK, 0, "f"},
      // whitespace
      {"Zm9v\nYmFy", R, SKIP, ZERO, GCU_BASE64_OK, 0, "foobar"},
      {"Zm9v\nYmFy", R, REJ, ZERO, GCU_BASE64_ERR_CHARACTER, 4, ""},
      {" Z m 9 v ", R, SKIP, ZERO, GCU_BASE64_OK, 0, "foo"},
      {"Zg==\n", R, SKIP, ZERO, GCU_BASE64_OK, 0, "f"},
      {"Zg= =", R, SKIP, ZERO, GCU_BASE64_ERR_PADDING, 3, ""},
      {"Zg=\n=", R, SKIP, ZERO, GCU_BASE64_ERR_PADDING, 3, ""},
      {"Z\vg==", R, SKIP, ZERO, GCU_BASE64_ERR_CHARACTER, 1, ""},  // VT is not skipped
      // characters
      {"Zm9v\xff", R, REJ, ZERO, GCU_BASE64_ERR_CHARACTER, 4, ""},
      {"Zm.v", R, REJ, ZERO, GCU_BASE64_ERR_CHARACTER, 2, ""},
      {"", R, REJ, ZERO, GCU_BASE64_OK, 0, ""},
      {"\n", R, SKIP, ZERO, GCU_BASE64_OK, 0, ""},
  };
  for (const Row & r : rows) {
    GCU_Base64_Decode_Options o = strict();
    o.padding = r.padding;
    o.whitespace = r.whitespace;
    o.trailing_bits = r.trailing;
    string in(r.input);
    Decoded d = decode(in, o);
    EXPECT_EQ(d.status, r.status) << "input '" << in << "'";
    if (r.status == GCU_BASE64_OK) {
      EXPECT_EQ(d.bytes, r.bytes) << "input '" << in << "'";
    } else {
      EXPECT_EQ(d.offset, r.offset) << "input '" << in << "'";
    }
  }
}

TEST(Base64, NulInTheMiddleIsACharacterError) {
  string in("Zm9v\0Zm9v", 9);
  Decoded d = decode(in, strict());
  EXPECT_EQ(d.status, GCU_BASE64_ERR_CHARACTER);
  EXPECT_EQ(d.offset, 4u);
}

TEST(Base64, CapacityAndMeasuring) {
  char out[8];
  size_t written = 0, offset = 0;
  EXPECT_EQ(gcu_base64_decode("Zm9vYmFy", 8, out, 5, NULL, &written, &offset), GCU_BASE64_ERR_CAPACITY);
  EXPECT_EQ(written, 6u);
  EXPECT_EQ(gcu_base64_decode("Zm9vYmFy", 8, NULL, 0, NULL, &written, &offset), GCU_BASE64_OK);
  EXPECT_EQ(written, 6u);
  EXPECT_EQ(gcu_base64_decode("Zm9vYmFy", 8, out, 6, NULL, &written, &offset), GCU_BASE64_OK);
  EXPECT_EQ(string(out, 6), "foobar");
  // An invalid input reports its error before its size.
  EXPECT_EQ(gcu_base64_decode("Zm9v!mFy", 8, out, 0, NULL, &written, &offset), GCU_BASE64_ERR_CHARACTER);
  char enc[8];
  EXPECT_EQ(gcu_base64_encode("foobar", 6, enc, 7, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_ALWAYS, &written),
      GCU_BASE64_ERR_CAPACITY);
  EXPECT_EQ(written, 8u);
  EXPECT_EQ(gcu_base64_encode("", 0, NULL, 0, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_ALWAYS, &written),
      GCU_BASE64_OK);
  EXPECT_EQ(written, 0u);
}

TEST(Base64, SizesAtTheOverflowBoundary) {
  size_t out = 7;
  EXPECT_FALSE(gcu_base64_encoded_size(SIZE_MAX, GCU_BASE64_ENCODE_PADDING_ALWAYS, &out));
  EXPECT_EQ(out, 7u) << "untouched on overflow";
  EXPECT_FALSE(gcu_base64_encoded_size((SIZE_MAX / 4) * 3 + 3, GCU_BASE64_ENCODE_PADDING_ALWAYS, &out));
  size_t just_fits = (SIZE_MAX / 4) * 3;
  EXPECT_TRUE(gcu_base64_encoded_size(just_fits, GCU_BASE64_ENCODE_PADDING_ALWAYS, &out));
  EXPECT_EQ(out, (SIZE_MAX / 4) * 4);
  size_t written = 0;
  EXPECT_EQ(gcu_base64_encode("x", SIZE_MAX, NULL, 0, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_ALWAYS, &written),
      GCU_BASE64_ERR_OVERFLOW);
  EXPECT_GE(gcu_base64_decoded_size_max(SIZE_MAX), SIZE_MAX / 4 * 3);
  EXPECT_EQ(gcu_base64_decoded_size_max(0), 3u);
  EXPECT_EQ(gcu_base64_decoded_size_max(4), 6u);
}

TEST(Base64, InvalidArguments) {
  char out[8];
  size_t written;
  EXPECT_EQ(gcu_base64_encode(NULL, 3, out, 8, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_ALWAYS, &written),
      GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_encode("abc", 3, out, 8, (GCU_Base64_Alphabet) 7, GCU_BASE64_ENCODE_PADDING_ALWAYS, &written),
      GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decode(NULL, 4, out, 8, NULL, &written, NULL), GCU_BASE64_ERR_INVALID);
  GCU_Base64_Decode_Options o = strict();
  o.padding = (GCU_Base64_Padding) 9;
  EXPECT_EQ(gcu_base64_decode("Zg==", 4, out, 8, &o, &written, NULL), GCU_BASE64_ERR_INVALID);
  EXPECT_STREQ(gcu_base64_status_string((GCU_Base64_Status) 99), "unknown");
  for (int s = 0; s < GCU_BASE64_STATUS_COUNT; s++) {
    EXPECT_STRNE(gcu_base64_status_string((GCU_Base64_Status) s), "unknown") << s;
  }
}

TEST(Base64, DecodeMayBeInPlace) {
  char buffer[16];
  memcpy(buffer, "Zm9vYmFy", 8);
  size_t written = 0;
  ASSERT_EQ(gcu_base64_decode(buffer, 8, buffer, sizeof buffer, NULL, &written, NULL), GCU_BASE64_OK);
  EXPECT_EQ(string(buffer, written), "foobar");
  memcpy(buffer, "Zm8=", 4);
  ASSERT_EQ(gcu_base64_decode(buffer, 4, buffer, sizeof buffer, NULL, &written, NULL), GCU_BASE64_OK);
  EXPECT_EQ(string(buffer, written), "fo");
}

TEST(Base64, RandomBuffersAgainstAnIndependentEncoder) {
  uint64_t state = 0x9e3779b97f4a7c15ull;
  auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };
  for (int round = 0; round < 20000; round++) {
    size_t n = next() % 200;
    string in(n, '\0');
    for (char & c : in) {
      c = (char) next();
    }
    for (int a = 0; a < 2; a++) {
      for (int p = 0; p < 2; p++) {
        auto alphabet = a ? GCU_BASE64_ALPHABET_URL : GCU_BASE64_ALPHABET_STANDARD;
        auto padding = p ? GCU_BASE64_ENCODE_PADDING_NONE : GCU_BASE64_ENCODE_PADDING_ALWAYS;
        string got = encode(in, alphabet, padding);
        ASSERT_EQ(got, reference_encode(in, a ? kUrl : kStd, !p)) << round;
        GCU_Base64_Decode_Options o = strict();
        o.alphabet = alphabet;
        o.padding = p ? GCU_BASE64_PADDING_FORBIDDEN : GCU_BASE64_PADDING_REQUIRED;
        Decoded d = decode(got, o);
        ASSERT_EQ(d.status, GCU_BASE64_OK) << round;
        ASSERT_EQ(d.bytes, in) << round;
      }
    }
  }
}

TEST(Base64, PythonVectors) {
  ifstream f("test/data/base64-vectors.txt");
  ASSERT_TRUE(f.good()) << "run from the library directory";
  string line;
  size_t rows = 0;
  while (getline(f, line)) {
    istringstream ls(line);
    string alphabet, padding, hex, enc;
    ls >> alphabet >> padding >> hex >> enc;
    string in;
    if (hex != "-") {
      for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        in += (char) stoi(hex.substr(i, 2), nullptr, 16);
      }
    }
    if (enc == "-") {
      enc.clear();
    }
    auto a = alphabet == "url" ? GCU_BASE64_ALPHABET_URL : GCU_BASE64_ALPHABET_STANDARD;
    bool pad = padding == "pad";
    EXPECT_EQ(encode(in, a, pad ? GCU_BASE64_ENCODE_PADDING_ALWAYS : GCU_BASE64_ENCODE_PADDING_NONE), enc) << line;
    GCU_Base64_Decode_Options o = strict();
    o.alphabet = a;
    o.padding = pad ? GCU_BASE64_PADDING_REQUIRED : GCU_BASE64_PADDING_FORBIDDEN;
    Decoded d = decode(enc, o);
    EXPECT_EQ(d.status, GCU_BASE64_OK) << line;
    EXPECT_EQ(d.bytes, in) << line;
    rows++;
  }
  EXPECT_GT(rows, 200u);
}

// ---------------------------------------------------------------------------
// GCU_Base64_Decoder
// ---------------------------------------------------------------------------

namespace {

// ECMA-262 17th edition, FromBase64, step by step, over code units. It shares nothing with the codec: it is the
// judge for it. An error is `error`; `read` is meaningful only without one.
struct Spec {
  bool error = false;
  size_t read = 0;
  string bytes;
};

string spec_quantum(const string & chunk) {
  uint32_t v = 0;
  for (char c : chunk) {
    v = (v << 6) | (uint32_t) (strchr(kStd, c) - kStd);
  }
  return string({(char) (v >> 16), (char) (v >> 8), (char) v});
}

bool spec_final(const string & chunk, bool throw_on_extra, string & bytes) {
  string full = spec_quantum(chunk + (chunk.size() == 2 ? "AA" : "A"));
  size_t keep = chunk.size() - 1;
  if (throw_on_extra && full[keep] != 0) {
    return false;
  }
  bytes += full.substr(0, keep);
  return true;
}

Spec spec_decode(const u16string & s, bool url, GCU_Base64_Last_Chunk mode, size_t max_length) {
  Spec r;
  if (max_length == 0) {
    return r;
  }
  size_t read = 0, index = 0, length = s.size();
  string chunk;
  auto fail = [&]() { r.error = true; r.read = read; return r; };
  auto done = [&](size_t n) { r.read = n; return r; };
  auto skip = [&]() {
    while (index < length && (s[index] == 9 || s[index] == 10 || s[index] == 12 || s[index] == 13 || s[index] == 32)) {
      index++;
    }
  };
  for (;;) {
    skip();
    if (index == length) {
      if (!chunk.empty()) {
        if (mode == GCU_BASE64_LAST_CHUNK_STOP_BEFORE_PARTIAL) {
          return done(read);
        }
        if (mode == GCU_BASE64_LAST_CHUNK_STRICT || chunk.size() == 1) {
          return fail();
        }
        spec_final(chunk, false, r.bytes);
      }
      return done(length);
    }
    char16_t ch = s[index++];
    if (ch == '=') {
      if (chunk.size() < 2) {
        return fail();
      }
      skip();
      if (chunk.size() == 2) {
        if (index == length) {
          if (mode == GCU_BASE64_LAST_CHUNK_STOP_BEFORE_PARTIAL) {
            return done(read);
          }
          return fail();
        }
        if (s[index] == '=') {
          index++;
          skip();
        }
      }
      if (index < length) {
        return fail();
      }
      if (!spec_final(chunk, mode == GCU_BASE64_LAST_CHUNK_STRICT, r.bytes)) {
        return fail();
      }
      return done(length);
    }
    if (url) {
      if (ch == '+' || ch == '/') {
        return fail();
      }
      ch = ch == '-' ? u'+' : ch == '_' ? u'/' : ch;
    }
    if (ch == 0 || ch > 127 || !strchr(kStd, (char) ch)) {
      return fail();
    }
    size_t remaining = max_length - r.bytes.size();
    if ((remaining == 1 && chunk.size() == 2) || (remaining == 2 && chunk.size() == 3)) {
      return done(read);
    }
    chunk += (char) ch;
    if (chunk.size() == 4) {
      r.bytes += spec_quantum(chunk);
      chunk.clear();
      read = index;
      if (r.bytes.size() == max_length) {
        return done(read);
      }
    }
  }
}

struct Stepped {
  GCU_Base64_Status status;
  size_t read, written, error_offset;
  string bytes;
};

// Run a decoder to its end. Every step is given exactly its stated output room, on the heap so that a sanitizer
// sees one byte past it, and its work is held to the budget. `budget` of 0 means vary it.
template <typename Unit>
Stepped stepped(const Unit * in, size_t n, GCU_Base64_Alphabet alphabet, GCU_Base64_Last_Chunk mode, size_t cap,
    size_t budget) {
  GCU_Base64_Decoder d;
  EXPECT_EQ(gcu_base64_decoder_init(&d, n, cap, alphabet, mode), GCU_BASE64_OK);
  Stepped r;
  size_t turn = 0, total = 0;
  for (;;) {
    size_t work = budget ? budget : 1 + (turn * 7 + n) % 6;
    turn++;
    vector<char> room(min(work, n) + 2, '\x7f');
    size_t before = d.written;
    if constexpr (sizeof(Unit) == 1) {
      r.status = gcu_base64_decoder_step(&d, (const char *) in, room.data(), work);
    } else {
      r.status = gcu_base64_decoder_step_utf16(&d, (const uint16_t *) in, room.data(), work);
    }
    EXPECT_LE(d.work, work);
    EXPECT_LE(d.written - before, min(work, n) + 2);
    EXPECT_LE(d.written, cap);
    total += d.work;
    r.bytes.append(room.data(), d.written - before);
    for (size_t i = d.written - before; i < room.size(); i++) {
      EXPECT_EQ(room[i], '\x7f') << "stored more than it counted";
    }
    if (r.status != GCU_BASE64_MORE) {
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

void judge(const string & in, bool url, GCU_Base64_Last_Chunk mode, size_t cap, size_t budget) {
  u16string wide(in.begin(), in.end());
  Spec want = spec_decode(wide, url, mode, cap);
  auto alphabet = url ? GCU_BASE64_ALPHABET_URL : GCU_BASE64_ALPHABET_STANDARD;
  Stepped got = stepped(in.data(), in.size(), alphabet, mode, cap, budget);
  string where = "'" + in + "' url " + to_string(url) + " mode " + to_string(mode) + " cap " + to_string(cap) +
      " budget " + to_string(budget);
  ASSERT_EQ(got.status != GCU_BASE64_OK, want.error) << where;
  ASSERT_EQ(got.bytes, want.bytes) << where;
  ASSERT_EQ(got.written, want.bytes.size()) << where;
  ASSERT_EQ(got.read, want.read) << where;
}

}  // namespace

TEST(Base64Decoder, EveryShortStringAgainstTheSpecification) {
  // 'B' has a low bit set, so it leaves non-zero spare bits where 'A' leaves none.
  const char alphabet[] = {'A', 'B', '/', '=', ' ', '!'};
  const size_t k = sizeof alphabet;
  for (size_t len = 0, count = 1; len <= 6; len++, count *= k) {
    for (size_t code = 0; code < count; code++) {
      string in;
      for (size_t i = 0, c = code; i < len; i++, c /= k) {
        in += alphabet[c % k];
      }
      for (int mode = 0; mode < GCU_BASE64_LAST_CHUNK_COUNT; mode++) {
        for (size_t cap = 0; cap <= 5; cap++) {
          judge(in, false, (GCU_Base64_Last_Chunk) mode, cap, (code + cap) % 2 ? 1 : 100);
          if (HasFatalFailure()) {
            return;
          }
        }
      }
    }
  }
}

TEST(Base64Decoder, RandomStringsAgainstTheSpecification) {
  const string pool = "AAABQgz09+/-_==  \t\n\f\r\v.\x80";
  uint64_t state = 0x2545f4914f6cdd1dull;
  auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };
  for (int round = 0; round < 60000; round++) {
    size_t n = next() % 24;
    string in;
    for (size_t i = 0; i < n; i++) {
      // Mostly letters, so that whole groups happen.
      in += next() % 4 ? (char) ('A' + next() % 26) : pool[next() % pool.size()];
    }
    u16string wide;
    for (unsigned char c : in) {
      wide += c;
    }
    bool url = next() % 2;
    auto mode = (GCU_Base64_Last_Chunk) (next() % GCU_BASE64_LAST_CHUNK_COUNT);
    size_t cap = next() % 3 ? next() % 20 : SIZE_MAX;
    judge(in, url, mode, cap, 0);
    if (HasFatalFailure()) {
      return;
    }
    auto alphabet = url ? GCU_BASE64_ALPHABET_URL : GCU_BASE64_ALPHABET_STANDARD;
    Stepped a = stepped(in.data(), n, alphabet, mode, cap, SIZE_MAX);
    Stepped b = stepped(wide.data(), n, alphabet, mode, cap, 0);
    ASSERT_EQ(b.status, a.status) << in;
    ASSERT_EQ(b.bytes, a.bytes) << in;
    ASSERT_EQ(b.read, a.read) << in;
    if (a.status != GCU_BASE64_OK) {
      ASSERT_EQ(b.error_offset, a.error_offset) << in;
    }
  }
}

TEST(Base64Decoder, StatusesAndOffsets) {
  const auto S = GCU_BASE64_LAST_CHUNK_STRICT, L = GCU_BASE64_LAST_CHUNK_LOOSE,
      P = GCU_BASE64_LAST_CHUNK_STOP_BEFORE_PARTIAL;
  struct {
    const char * in;
    GCU_Base64_Last_Chunk mode;
    size_t cap;
    GCU_Base64_Status status;
    size_t read;
    const char * bytes;
    size_t offset;
  } rows[] = {
      {"Zm9vYmFy", L, 99, GCU_BASE64_OK, 8, "foobar", 0},
      {"Zg= =", S, 99, GCU_BASE64_OK, 5, "f", 0},
      {"Zm9v Zg", P, 99, GCU_BASE64_OK, 4, "foo", 0},
      {"Zm9v Zg=", P, 99, GCU_BASE64_OK, 4, "foo", 0},
      {"Zm9vZ", P, 99, GCU_BASE64_OK, 4, "foo", 0},
      {"Zm9v ", P, 99, GCU_BASE64_OK, 5, "foo", 0},
      {"Zh==", L, 99, GCU_BASE64_OK, 4, "f", 0},
      {"Zh==", S, 99, GCU_BASE64_ERR_TRAILING_BITS, 0, "", 1},
      {"Zh", L, 99, GCU_BASE64_OK, 2, "f", 0},
      {"Zm9vZg", S, 99, GCU_BASE64_ERR_PADDING, 4, "foo", 6},
      {"Zm9vZg=", L, 99, GCU_BASE64_ERR_PADDING, 4, "foo", 7},
      {"Zm9vZ", L, 99, GCU_BASE64_ERR_LENGTH, 4, "foo", 5},
      {"Zm9vZg===", L, 99, GCU_BASE64_ERR_PADDING, 4, "foo", 8},
      {"Zm9vZm.9v", L, 99, GCU_BASE64_ERR_CHARACTER, 4, "foo", 6},
      {"Zg==Zg==", L, 99, GCU_BASE64_ERR_PADDING, 0, "", 4},
      // A full target stops the decode, and nothing after it is judged.
      {"Zm9vYmFy!", L, 3, GCU_BASE64_OK, 4, "foo", 0},
      {"Zm9vYmFy!", L, 5, GCU_BASE64_OK, 4, "foo", 0},
      {"Zm9vYmFy", L, 2, GCU_BASE64_OK, 0, "", 0},
      {"Zm9vYmE=", L, 5, GCU_BASE64_OK, 8, "fooba", 0},
      {"!!!!", L, 0, GCU_BASE64_OK, 0, "", 0},
  };
  for (const auto & row : rows) {
    for (size_t budget : {size_t(1), size_t(3), SIZE_MAX}) {
      Stepped got = stepped(row.in, strlen(row.in), GCU_BASE64_ALPHABET_STANDARD, row.mode, row.cap, budget);
      EXPECT_EQ(got.status, row.status) << row.in << " budget " << budget;
      EXPECT_EQ(got.read, row.read) << row.in << " budget " << budget;
      EXPECT_EQ(got.bytes, row.bytes) << row.in << " budget " << budget;
      if (row.status != GCU_BASE64_OK) {
        EXPECT_EQ(got.error_offset, row.offset) << row.in << " budget " << budget;
      }
    }
  }
  // A code unit whose low byte is in the alphabet is still not in it.
  const uint16_t high[] = {'Z', 0x0141, 'v', 'v'};
  Stepped got = stepped(high, 4, GCU_BASE64_ALPHABET_STANDARD, L, 99, SIZE_MAX);
  EXPECT_EQ(got.status, GCU_BASE64_ERR_CHARACTER);
  EXPECT_EQ(got.error_offset, 1u);
}

TEST(Base64Decoder, ALargeInputTakesTheStepsItsBudgetSays) {
  const size_t n = size_t(1) << 20;
  for (char fill : {'A', ' ', '='}) {
    string in(n, fill);
    GCU_Base64_Decoder d;
    ASSERT_EQ(gcu_base64_decoder_init(&d, n, SIZE_MAX, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_LAST_CHUNK_LOOSE),
        GCU_BASE64_OK);
    size_t steps = 0;
    GCU_Base64_Status s;
    do {
      s = gcu_base64_decoder_step(&d, in.data(), NULL, 4096);
      ASSERT_LE(d.work, 4096u);
      steps++;
    } while (s == GCU_BASE64_MORE && steps <= n);
    if (fill == '=') {
      EXPECT_EQ(s, GCU_BASE64_ERR_PADDING);
      EXPECT_EQ(steps, 1u);
    } else {
      EXPECT_EQ(s, GCU_BASE64_OK) << fill;
      EXPECT_EQ(steps, n / 4096) << fill;
      EXPECT_EQ(d.written, fill == 'A' ? n / 4 * 3 : 0u);
      EXPECT_EQ(d.read, n);
    }
  }
}

TEST(Base64Decoder, InPlaceAndAfterTheEnd) {
  char buffer[] = "Zm9v YmFy Zg==";
  GCU_Base64_Decoder d;
  ASSERT_EQ(gcu_base64_decoder_init(&d, 14, 14, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_LAST_CHUNK_STRICT),
      GCU_BASE64_OK);
  GCU_Base64_Status s;
  do {
    s = gcu_base64_decoder_step(&d, buffer, buffer + d.written, 1);
  } while (s == GCU_BASE64_MORE);
  ASSERT_EQ(s, GCU_BASE64_OK);
  EXPECT_EQ(string(buffer, d.written), "foobarf");
  EXPECT_EQ(gcu_base64_decoder_step(&d, buffer, NULL, 8), GCU_BASE64_OK);
  EXPECT_EQ(d.work, 0u);
  EXPECT_EQ(d.written, 7u);
  EXPECT_EQ(d.read, 14u);

  ASSERT_EQ(gcu_base64_decoder_init(&d, 1, 9, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_LAST_CHUNK_LOOSE),
      GCU_BASE64_OK);
  EXPECT_EQ(gcu_base64_decoder_step(&d, "!", NULL, 8), GCU_BASE64_ERR_CHARACTER);
  EXPECT_EQ(gcu_base64_decoder_step(&d, "A", NULL, 8), GCU_BASE64_ERR_CHARACTER);
  EXPECT_EQ(d.work, 0u);
}

TEST(Base64Decoder, InvalidArguments) {
  GCU_Base64_Decoder d;
  const auto A = GCU_BASE64_ALPHABET_STANDARD;
  const auto L = GCU_BASE64_LAST_CHUNK_LOOSE;
  EXPECT_EQ(gcu_base64_decoder_init(NULL, 4, 4, A, L), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_init(&d, 4, 4, (GCU_Base64_Alphabet) 2, L), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_init(&d, 4, 4, A, (GCU_Base64_Last_Chunk) 3), GCU_BASE64_ERR_INVALID);
  ASSERT_EQ(gcu_base64_decoder_init(&d, 4, 4, A, L), GCU_BASE64_OK);
  const uint16_t wide[] = {'Z', 'm', '9', 'v'};
  EXPECT_EQ(gcu_base64_decoder_step(NULL, "Zm9v", NULL, 8), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_step(&d, NULL, NULL, 8), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_step(&d, "Zm9v", NULL, 0), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_step_utf16(NULL, wide, NULL, 8), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_step_utf16(&d, NULL, NULL, 8), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_step_utf16(&d, wide, NULL, 0), GCU_BASE64_ERR_INVALID);
  EXPECT_EQ(gcu_base64_decoder_step(&d, "Zm9v", NULL, 8), GCU_BASE64_OK);
  EXPECT_EQ(d.written, 3u);
}

TEST(Base64, SlicesOfThreeBytesJoinToTheWhole) {
  string in;
  for (int i = 0; i < 301; i++) {
    in += (char) (i * 37);
  }
  for (size_t n : {size_t(299), size_t(300), size_t(301)}) {
    for (auto padding : {GCU_BASE64_ENCODE_PADDING_ALWAYS, GCU_BASE64_ENCODE_PADDING_NONE}) {
      string whole = encode(in.substr(0, n), GCU_BASE64_ALPHABET_STANDARD, padding);
      string joined;
      for (size_t at = 0; at < n; at += 33) {
        EXPECT_EQ(joined.size(), at / 3 * 4);
        joined += encode(in.substr(at, min(size_t(33), n - at)), GCU_BASE64_ALPHABET_STANDARD, padding);
      }
      EXPECT_EQ(joined, whole) << n;
    }
  }
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
