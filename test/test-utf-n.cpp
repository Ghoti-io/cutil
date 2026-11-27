// The length-delimited UTF conversions (utf.h, "Strings, not paths"),
// checked against a reference model written here from the definitions: a
// UTF-16 string is a std::u16string of code units, UTF-8 is the bit layout of
// each code point in its shortest form, and a maximal subpart is "the longest
// prefix of some well-formed sequence", found by looking the prefix up in the
// set of every prefix of every well-formed encoding. The reference never
// consults a table of lead-byte ranges, which is how the implementation
// decides, so the two are not the same reasoning written twice.

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include <ghoti.io/cutil/utf.h>

using namespace std;

namespace {

constexpr char16_t kReplacement = 0xFFFD;
constexpr GCU_Utf_Rule kRules[] = {GCU_UTF_REFUSE, GCU_UTF_REPLACE, GCU_UTF_CARRY};

const char * ruleName(GCU_Utf_Rule rule) {
  switch (rule) {
    case GCU_UTF_REFUSE: return "refuse";
    case GCU_UTF_REPLACE: return "replace";
    case GCU_UTF_CARRY: return "carry";
    default: return "?";
  }
}

bool isHigh(uint32_t u) { return u >= 0xD800 && u <= 0xDBFF; }
bool isLow(uint32_t u) { return u >= 0xDC00 && u <= 0xDFFF; }
bool isSurrogate(uint32_t u) { return u >= 0xD800 && u <= 0xDFFF; }

// The bit layout of UTF-8, shortest form, for any value below 0x110000
// (surrogates included: that is the generalized form WTF-8 uses).
string enc8(uint32_t cp) {
  string s;
  if (cp < 0x80) {
    s += (char)cp;
  }
  else if (cp < 0x800) {
    s += (char)(0xC0 | (cp >> 6));
    s += (char)(0x80 | (cp & 0x3F));
  }
  else if (cp < 0x10000) {
    s += (char)(0xE0 | (cp >> 12));
    s += (char)(0x80 | ((cp >> 6) & 0x3F));
    s += (char)(0x80 | (cp & 0x3F));
  }
  else {
    s += (char)(0xF0 | (cp >> 18));
    s += (char)(0x80 | ((cp >> 12) & 0x3F));
    s += (char)(0x80 | ((cp >> 6) & 0x3F));
    s += (char)(0x80 | (cp & 0x3F));
  }
  return s;
}

uint64_t key(const unsigned char * p, size_t len) {
  uint64_t k = len;
  for (size_t i = 0; i < len; ++i) {
    k = (k << 8) | p[i];
  }
  return k;
}

// Every well-formed encoding, and every prefix of one, under one rule.
struct WellFormed {
  vector<uint64_t> prefixes; // proper prefixes and complete encodings
  vector<uint64_t> complete;
  vector<uint32_t> value;    // parallel to complete

  explicit WellFormed(bool surrogates) {
    vector<pair<uint64_t, uint32_t>> all;
    for (uint32_t cp = 0; cp <= 0x10FFFF; ++cp) {
      if (isSurrogate(cp) && !surrogates) {
        continue;
      }
      string e = enc8(cp);
      const unsigned char * p = (const unsigned char *)e.data();
      all.push_back({key(p, e.size()), cp});
      for (size_t len = 1; len <= e.size(); ++len) {
        prefixes.push_back(key(p, len));
      }
    }
    sort(prefixes.begin(), prefixes.end());
    prefixes.erase(unique(prefixes.begin(), prefixes.end()), prefixes.end());
    sort(all.begin(), all.end());
    for (auto & a : all) {
      complete.push_back(a.first);
      value.push_back(a.second);
    }
  }

  bool isPrefix(const unsigned char * p, size_t len) const {
    return binary_search(prefixes.begin(), prefixes.end(), key(p, len));
  }

  bool lookup(const unsigned char * p, size_t len, uint32_t * cp) const {
    auto it = lower_bound(complete.begin(), complete.end(), key(p, len));
    if (it == complete.end() || *it != key(p, len)) {
      return false;
    }
    *cp = value[it - complete.begin()];
    return true;
  }
};

const WellFormed & strictSet() {
  static const WellFormed set(false);
  return set;
}

const WellFormed & carrySet() {
  static const WellFormed set(true);
  return set;
}

struct Expect8to16 {
  GCU_Utf_Status status;
  u16string units;
  size_t offset;
};

void appendCodePoint(u16string & out, uint32_t cp) {
  if (cp < 0x10000) {
    out += (char16_t)cp;
  }
  else {
    out += (char16_t)(0xD800 + ((cp - 0x10000) >> 10));
    out += (char16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
  }
}

Expect8to16 reference8to16(const string & in, GCU_Utf_Rule rule) {
  const WellFormed & set = rule == GCU_UTF_CARRY ? carrySet() : strictSet();
  const unsigned char * s = (const unsigned char *)in.data();
  size_t n = in.size();
  Expect8to16 e{GCU_UTF_OK, {}, 0};
  bool prevHigh = false;
  size_t prevAt = 0;
  for (size_t i = 0; i < n;) {
    size_t k = 0;
    while (k < 4 && i + k < n && set.isPrefix(s + i, k + 1)) {
      ++k;
    }
    uint32_t cp;
    if (k > 0 && set.lookup(s + i, k, &cp)) {
      // WTF-8 writes a pair as the four-byte scalar; its CESU-8 spelling,
      // two three-byte surrogates in a row, is not WTF-8.
      if (prevHigh && isLow(cp)) {
        return {GCU_UTF_ERR_MALFORMED, {}, prevAt};
      }
      prevHigh = isHigh(cp);
      prevAt = i;
      appendCodePoint(e.units, cp);
      i += k;
      continue;
    }
    if (rule != GCU_UTF_REPLACE) {
      return {GCU_UTF_ERR_MALFORMED, {}, i};
    }
    e.units += kReplacement;
    prevHigh = false;
    i += k ? k : 1;
  }
  return e;
}

struct Expect16to8 {
  GCU_Utf_Status status;
  string bytes;
  size_t offset;
};

Expect16to8 reference16to8(const u16string & in, GCU_Utf_Rule rule) {
  Expect16to8 e{GCU_UTF_OK, {}, 0};
  for (size_t i = 0; i < in.size(); ++i) {
    uint32_t u = in[i];
    if (isHigh(u) && i + 1 < in.size() && isLow(in[i + 1])) {
      e.bytes += enc8(0x10000 + ((u - 0xD800) << 10) + (in[i + 1] - 0xDC00));
      ++i;
    }
    else if (isSurrogate(u)) {
      if (rule == GCU_UTF_REFUSE) {
        return {GCU_UTF_ERR_MALFORMED, {}, i};
      }
      e.bytes += enc8(rule == GCU_UTF_REPLACE ? kReplacement : u);
    }
    else {
      e.bytes += enc8(u);
    }
  }
  return e;
}

vector<GCU_Char16> toUnits(const u16string & s) {
  return vector<GCU_Char16>(s.begin(), s.end());
}

u16string fromUnits(const GCU_Char16 * p, size_t n) {
  return u16string(p, p + n);
}

string hexOf(const string & s) {
  static const char * d = "0123456789ABCDEF";
  string h;
  for (unsigned char c : s) {
    h += d[c >> 4];
    h += d[c & 15];
    h += ' ';
  }
  return h;
}

string hexOf(const u16string & s) {
  char buf[8];
  string h;
  for (char16_t c : s) {
    snprintf(buf, sizeof buf, "%04X ", (unsigned)c);
    h += buf;
  }
  return h;
}

// Run one conversion the way a caller does - measure, then convert into
// exactly that much - and compare every output with the reference. With
// `edges`, also a destination one short (nothing written, the need
// reported) and one with room to spare (exactly the result written).
::testing::AssertionResult check8(const string & in, GCU_Utf_Rule rule, bool edges = true) {
  Expect8to16 e = reference8to16(in, rule);
  size_t measured = 0xBADu;
  size_t offset = 0xBADu;
  GCU_Utf_Status s = gcu_utf8_to_utf16_n(in.data(), in.size(), nullptr, 0, rule, &measured, &offset);
  if (s != e.status) {
    return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in) << "]: measure status "
        << gcu_utf_status_string(s) << ", expected " << gcu_utf_status_string(e.status);
  }
  if (s != GCU_UTF_OK) {
    if (offset != e.offset || measured != 0xBADu) {
      return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in) << "]: offset " << offset
          << " expected " << e.offset << ", written " << measured << " (must be untouched)";
    }
    vector<GCU_Char16> guard(in.size() + 1, 0xAAAA);
    s = gcu_utf8_to_utf16_n(in.data(), in.size(), guard.data(), guard.size(), rule, nullptr, nullptr);
    for (GCU_Char16 g : guard) {
      if (g != 0xAAAA) {
        return ::testing::AssertionFailure() << "refused input wrote to the destination";
      }
    }
    return s == e.status ? ::testing::AssertionSuccess()
                         : ::testing::AssertionFailure() << "convert status differs from measure status";
  }
  if (measured != e.units.size() || offset != 0xBADu || measured > in.size()) {
    return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in) << "]: measured " << measured
        << ", expected " << e.units.size() << "; offset " << offset << " must be untouched";
  }
  vector<GCU_Char16> out(measured + 2, 0xAAAA);
  size_t written = 0xBADu;
  s = gcu_utf8_to_utf16_n(in.data(), in.size(), out.data(), measured, rule, &written, nullptr);
  if (s != GCU_UTF_OK || written != measured || fromUnits(out.data(), measured) != e.units
      || out[measured] != 0xAAAA) {
    return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in) << "]: got "
        << hexOf(fromUnits(out.data(), measured)) << "expected " << hexOf(e.units);
  }
  if (edges) {
    vector<GCU_Char16> roomy(measured + 8, 0xAAAA);
    s = gcu_utf8_to_utf16_n(in.data(), in.size(), roomy.data(), roomy.size(), rule, &written, nullptr);
    if (s != GCU_UTF_OK || written != measured || fromUnits(roomy.data(), measured) != e.units
        || roomy[measured] != 0xAAAA) {
      return ::testing::AssertionFailure() << "a larger destination changed the result";
    }
    if (measured > 0) {
      vector<GCU_Char16> shortBuf(measured, 0xAAAA);
      written = 0;
      s = gcu_utf8_to_utf16_n(in.data(), in.size(), shortBuf.data(), measured - 1, rule, &written, nullptr);
      if (s != GCU_UTF_ERR_CAPACITY || written != measured) {
        return ::testing::AssertionFailure() << "a short destination: " << gcu_utf_status_string(s)
            << ", need reported " << written << " of " << measured;
      }
      for (GCU_Char16 g : shortBuf) {
        if (g != 0xAAAA) {
          return ::testing::AssertionFailure() << "a short destination was written to";
        }
      }
    }
  }
  return ::testing::AssertionSuccess();
}

::testing::AssertionResult check16(const u16string & in16, GCU_Utf_Rule rule, bool edges = true) {
  Expect16to8 e = reference16to8(in16, rule);
  vector<GCU_Char16> in = toUnits(in16);
  size_t measured = 0xBADu;
  size_t offset = 0xBADu;
  GCU_Utf_Status s = gcu_utf16_to_utf8_n(in.data(), in.size(), nullptr, 0, rule, &measured, &offset);
  if (s != e.status) {
    return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in16) << "]: measure status "
        << gcu_utf_status_string(s) << ", expected " << gcu_utf_status_string(e.status);
  }
  if (s != GCU_UTF_OK) {
    if (offset != e.offset || measured != 0xBADu) {
      return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in16) << "]: offset " << offset
          << " expected " << e.offset << ", written " << measured << " (must be untouched)";
    }
    vector<char> guard(3 * in.size() + 1, '\x55');
    s = gcu_utf16_to_utf8_n(in.data(), in.size(), guard.data(), guard.size(), rule, nullptr, nullptr);
    for (char g : guard) {
      if (g != '\x55') {
        return ::testing::AssertionFailure() << "refused input wrote to the destination";
      }
    }
    return s == e.status ? ::testing::AssertionSuccess()
                         : ::testing::AssertionFailure() << "convert status differs from measure status";
  }
  if (measured != e.bytes.size() || offset != 0xBADu || measured > 3 * in.size()) {
    return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in16) << "]: measured "
        << measured << ", expected " << e.bytes.size();
  }
  vector<char> out(measured + 2, '\x55');
  size_t written = 0xBADu;
  s = gcu_utf16_to_utf8_n(in.data(), in.size(), out.data(), measured, rule, &written, nullptr);
  if (s != GCU_UTF_OK || written != measured || string(out.data(), measured) != e.bytes
      || out[measured] != '\x55') {
    return ::testing::AssertionFailure() << ruleName(rule) << " [" << hexOf(in16) << "]: got "
        << hexOf(string(out.data(), measured)) << "expected " << hexOf(e.bytes);
  }
  if (edges && measured > 0) {
    vector<char> shortBuf(measured, '\x55');
    written = 0;
    s = gcu_utf16_to_utf8_n(in.data(), in.size(), shortBuf.data(), measured - 1, rule, &written, nullptr);
    if (s != GCU_UTF_ERR_CAPACITY || written != measured) {
      return ::testing::AssertionFailure() << "a short destination: " << gcu_utf_status_string(s);
    }
    for (char g : shortBuf) {
      if (g != '\x55') {
        return ::testing::AssertionFailure() << "a short destination was written to";
      }
    }
  }
  return ::testing::AssertionSuccess();
}

// Direct calls, for the cases whose expected value is written in the test.
GCU_Utf_Status to16(const string & in, GCU_Utf_Rule rule, u16string * out, size_t * offset = nullptr) {
  vector<GCU_Char16> buf(in.size() + 1);
  size_t written = 0;
  GCU_Utf_Status s = gcu_utf8_to_utf16_n(in.data(), in.size(), buf.data(), buf.size(), rule, &written, offset);
  if (s == GCU_UTF_OK && out) {
    *out = fromUnits(buf.data(), written);
  }
  return s;
}

GCU_Utf_Status to8(const u16string & in16, GCU_Utf_Rule rule, string * out, size_t * offset = nullptr) {
  vector<GCU_Char16> in = toUnits(in16);
  vector<char> buf(3 * in.size() + 1);
  size_t written = 0;
  GCU_Utf_Status s = gcu_utf16_to_utf8_n(in.data(), in.size(), buf.data(), buf.size(), rule, &written, offset);
  if (s == GCU_UTF_OK && out) {
    *out = string(buf.data(), written);
  }
  return s;
}

// Generators. A UTF-16 string drawn from units a script string really holds:
// ASCII, NUL, the BMP, lone and paired surrogates, the noncharacters.
u16string randomUnits(mt19937 & rng, size_t maxLen) {
  u16string s;
  size_t len = rng() % (maxLen + 1);
  while (s.size() < len) {
    switch (rng() % 9) {
      case 0: s += (char16_t)(rng() % 0x80); break;
      case 1: s += u'\0'; break;
      case 2: s += (char16_t)(0x80 + rng() % 0x780); break;
      case 3: {
        uint32_t u = 0x800 + rng() % (0x10000 - 0x800);
        s += (char16_t)(isSurrogate(u) ? 0xE000 : u);
        break;
      }
      case 4: s += (char16_t)(0xD800 + rng() % 0x400); break;
      case 5: s += (char16_t)(0xDC00 + rng() % 0x400); break;
      case 6: appendCodePoint(s, 0x10000 + rng() % 0x100000); break;
      case 7: s += (char16_t)(0xDC00 + rng() % 0x400); s += (char16_t)(0xD800 + rng() % 0x400); break;
      default: s += (char16_t)((rng() & 1) ? 0xFFFF : 0xFFFD); break;
    }
  }
  return s;
}

// UTF-8 drawn from the pieces that make converters disagree: well-formed
// encodings of every length, encoded surrogates and CESU-8 pairs, truncated
// sequences, overlongs, values above U+10FFFF, bytes that are never UTF-8,
// stray continuation bytes, NUL, and uniformly random bytes.
string randomBytes(mt19937 & rng, size_t maxPieces) {
  string s;
  size_t pieces = rng() % (maxPieces + 1);
  for (size_t p = 0; p < pieces; ++p) {
    switch (rng() % 12) {
      case 0: s += (char)(rng() % 0x80); break;
      case 1: s += '\0'; break;
      case 2: s += enc8(0x80 + rng() % 0x780); break;
      case 3: {
        uint32_t u = 0x800 + rng() % (0x10000 - 0x800);
        s += enc8(isSurrogate(u) ? 0xFFFD : u);
        break;
      }
      case 4: s += enc8(0x10000 + rng() % 0x100000); break;
      case 5: s += enc8(0xD800 + rng() % 0x800); break;
      case 6: s += enc8(0xD800 + rng() % 0x400) + enc8(0xDC00 + rng() % 0x400); break;
      case 7: {
        string e = enc8(0x80 + rng() % 0x10FF80);
        s += e.substr(0, 1 + rng() % (e.size() - 1 ? e.size() - 1 : 1));
        break;
      }
      case 8: {
        // An overlong: a value spelled one or two lengths longer than it needs.
        static const char * overlongs[] = {"\xC0\x80", "\xC0\xAF", "\xC1\xBF", "\xE0\x80\x80", "\xE0\x9F\xBF",
            "\xF0\x80\x80\x80", "\xF0\x8F\xBF\xBF", "\xE0\x81\x81"};
        s += overlongs[rng() % 8];
        break;
      }
      case 9: {
        static const char * above[] = {"\xF4\x90\x80\x80", "\xF4\xBF\xBF\xBF", "\xF5\x80\x80\x80",
            "\xF7\xBF\xBF\xBF", "\xF8\x88\x80\x80\x80", "\xFC\x84\x80\x80\x80\x80"};
        s += above[rng() % 6];
        break;
      }
      case 10: s += (char)(0x80 + rng() % 0x40); break;
      default: s += (char)(rng() & 0xFF); break;
    }
  }
  return s;
}

} // namespace

// ---------------------------------------------------------------------------
// The reference over generated strings.

TEST(UtfN, RandomUtf16AgreesWithTheReferenceUnderEveryRule) {
  mt19937 rng(0xC0DE1u);
  int failures = 0;
  for (int t = 0; t < 20000 && failures < 5; ++t) {
    u16string s = randomUnits(rng, 24);
    for (GCU_Utf_Rule rule : kRules) {
      auto r = check16(s, rule, t % 4 == 0);
      if (!r) {
        ADD_FAILURE() << r.message();
        ++failures;
      }
    }
  }
}

TEST(UtfN, RandomUtf8AgreesWithTheReferenceUnderEveryRule) {
  mt19937 rng(0xC0DE2u);
  int failures = 0;
  int replaced = 0;
  int refused = 0;
  for (int t = 0; t < 20000 && failures < 5; ++t) {
    string s = randomBytes(rng, 12);
    for (GCU_Utf_Rule rule : kRules) {
      auto r = check8(s, rule, t % 4 == 0);
      if (!r) {
        ADD_FAILURE() << r.message();
        ++failures;
      }
    }
    refused += reference8to16(s, GCU_UTF_REFUSE).status != GCU_UTF_OK;
    replaced += reference8to16(s, GCU_UTF_REPLACE).units.find(kReplacement) != u16string::npos;
  }
  // The generator must reach both outcomes, or the sweep says nothing about one.
  EXPECT_GT(refused, 5000);
  EXPECT_LT(refused, 19000);
  EXPECT_GT(replaced, 5000);
}

TEST(UtfN, CarryRoundTripsEveryUtf16String) {
  // UTF-16 -> UTF-8 -> UTF-16 is the identity under carry, on any input.
  mt19937 rng(0xC0DE3u);
  for (int t = 0; t < 20000; ++t) {
    u16string s = randomUnits(rng, 32);
    string mid;
    ASSERT_EQ(GCU_UTF_OK, to8(s, GCU_UTF_CARRY, &mid)) << hexOf(s);
    u16string back;
    ASSERT_EQ(GCU_UTF_OK, to16(mid, GCU_UTF_CARRY, &back)) << hexOf(mid);
    ASSERT_EQ(s, back) << hexOf(s);
    // And the UTF-8 it made is WTF-8, which comes back to itself.
    string again;
    ASSERT_EQ(GCU_UTF_OK, to8(back, GCU_UTF_CARRY, &again));
    ASSERT_EQ(mid, again);
  }
}

TEST(UtfN, CarryRoundTripsEveryAcceptedUtf8String) {
  mt19937 rng(0xC0DE4u);
  int accepted = 0;
  for (int t = 0; t < 20000; ++t) {
    string s = randomBytes(rng, 8);
    u16string mid;
    if (to16(s, GCU_UTF_CARRY, &mid) != GCU_UTF_OK) {
      continue;
    }
    ++accepted;
    string back;
    ASSERT_EQ(GCU_UTF_OK, to8(mid, GCU_UTF_CARRY, &back));
    ASSERT_EQ(s, back) << hexOf(s);
  }
  EXPECT_GT(accepted, 2000);
}

TEST(UtfN, ReplaceAlwaysProducesWellFormedText) {
  mt19937 rng(0xC0DE5u);
  for (int t = 0; t < 10000; ++t) {
    string s = randomBytes(rng, 10);
    u16string wide;
    ASSERT_EQ(GCU_UTF_OK, to16(s, GCU_UTF_REPLACE, &wide));
    string narrow;
    ASSERT_EQ(GCU_UTF_OK, to8(wide, GCU_UTF_REFUSE, &narrow)) << "replace left an unpaired surrogate";
    u16string units = randomUnits(rng, 16);
    ASSERT_EQ(GCU_UTF_OK, to8(units, GCU_UTF_REPLACE, &narrow));
    ASSERT_EQ(GCU_UTF_OK, to16(narrow, GCU_UTF_REFUSE, &wide)) << "replace wrote ill-formed UTF-8";
  }
}

TEST(UtfN, RefuseAgreesWithTheStrictPairOnTextWithoutNul) {
  // The strict NUL-terminated pair and the refuse rule accept the same
  // strings; on one without NUL they must give the same units.
  mt19937 rng(0xC0DE6u);
  int compared = 0;
  for (int t = 0; t < 10000; ++t) {
    string s = randomBytes(rng, 8);
    s.erase(std::remove(s.begin(), s.end(), '\0'), s.end());
    size_t strict = gcu_utf8_to_utf16(s.c_str(), nullptr, 0);
    u16string mine;
    GCU_Utf_Status st = to16(s, GCU_UTF_REFUSE, &mine);
    ASSERT_EQ(strict != 0, st == GCU_UTF_OK) << hexOf(s);
    if (strict) {
      vector<GCU_Char16> buf(strict);
      gcu_utf8_to_utf16(s.c_str(), buf.data(), buf.size());
      ASSERT_EQ(fromUnits(buf.data(), strict - 1), mine);
      ++compared;
    }
  }
  EXPECT_GT(compared, 500);
}

// ---------------------------------------------------------------------------
// Surrogates, exhaustively.

TEST(UtfN, EveryLoneSurrogateUnderEveryRule) {
  for (uint32_t u = 0xD800; u <= 0xDFFF; ++u) {
    u16string alone(1, (char16_t)u);
    u16string inText = u"a" + alone + u"b";
    u16string atEnd = u"ab" + alone;
    u16string beforeNul = alone + u16string(1, u'\0');
    for (GCU_Utf_Rule rule : kRules) {
      ASSERT_TRUE(check16(alone, rule));
      ASSERT_TRUE(check16(inText, rule));
      ASSERT_TRUE(check16(atEnd, rule));
      ASSERT_TRUE(check16(beforeNul, rule));
      // Its three-byte form, the other way.
      string form = enc8(u);
      ASSERT_TRUE(check8(form, rule));
      ASSERT_TRUE(check8("a" + form + "b", rule));
    }
    // Stated, not only compared: carry writes ED xx xx and reads it back.
    string out;
    ASSERT_EQ(GCU_UTF_OK, to8(inText, GCU_UTF_CARRY, &out));
    ASSERT_EQ("a" + enc8(u) + "b", out);
    ASSERT_EQ(GCU_UTF_OK, to8(inText, GCU_UTF_REPLACE, &out));
    ASSERT_EQ("a\xEF\xBF\xBD" "b", out);
    size_t at = 99;
    ASSERT_EQ(GCU_UTF_ERR_MALFORMED, to8(inText, GCU_UTF_REFUSE, nullptr, &at));
    ASSERT_EQ(1u, at);
    u16string back;
    ASSERT_EQ(GCU_UTF_OK, to16("a" + enc8(u) + "b", GCU_UTF_CARRY, &back));
    ASSERT_EQ(inText, back);
    ASSERT_EQ(GCU_UTF_OK, to16(enc8(u), GCU_UTF_REPLACE, &back));
    ASSERT_EQ(u"\uFFFD\uFFFD\uFFFD", back) << "an encoded surrogate is three maximal subparts";
  }
}

TEST(UtfN, EveryAdjacentPairIsOneScalarAndEveryReversedPairIsTwoLoneUnits) {
  for (uint32_t hi = 0xD800; hi <= 0xDBFF; ++hi) {
    for (uint32_t lo = 0xDC00; lo <= 0xDFFF; ++lo) {
      uint32_t cp = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
      GCU_Char16 pair[2] = {(GCU_Char16)hi, (GCU_Char16)lo};
      char buf[8];
      size_t written = 0;
      for (GCU_Utf_Rule rule : kRules) {
        ASSERT_EQ(GCU_UTF_OK, gcu_utf16_to_utf8_n(pair, 2, buf, sizeof buf, rule, &written, nullptr));
        ASSERT_EQ(enc8(cp), string(buf, written));
      }
    }
  }
  // Reversed, and CESU-8: sampled across both ranges, through the reference.
  const uint32_t highs[] = {0xD800, 0xD801, 0xD83D, 0xDB7F, 0xDB80, 0xDBFE, 0xDBFF};
  const uint32_t lows[] = {0xDC00, 0xDC01, 0xDE00, 0xDFFE, 0xDFFF};
  for (uint32_t hi : highs) {
    for (uint32_t lo : lows) {
      u16string reversed = {(char16_t)lo, (char16_t)hi};
      u16string tripled = {(char16_t)hi, (char16_t)hi, (char16_t)lo};
      string cesu = enc8(hi) + enc8(lo);
      for (GCU_Utf_Rule rule : kRules) {
        ASSERT_TRUE(check16(reversed, rule));
        ASSERT_TRUE(check16(tripled, rule));
        ASSERT_TRUE(check8(cesu, rule));
        ASSERT_TRUE(check8("x" + cesu, rule));
        ASSERT_TRUE(check8(enc8(lo) + enc8(hi), rule));
      }
      string out;
      ASSERT_EQ(GCU_UTF_OK, to8(reversed, GCU_UTF_CARRY, &out));
      ASSERT_EQ(enc8(lo) + enc8(hi), out);
      size_t at = 99;
      ASSERT_EQ(GCU_UTF_ERR_MALFORMED, to16("x" + cesu, GCU_UTF_CARRY, nullptr, &at));
      ASSERT_EQ(1u, at) << "a CESU-8 pair is reported where the pair begins";
    }
  }
}

TEST(UtfN, CarryRefusesEveryMalformationThatIsNotASurrogate) {
  // Stated in utf.h: carry carries surrogates and nothing else.
  const char * cases[] = {"\x80", "\xBF", "\xC0\x80", "\xC1\xBF", "\xE0\x80\xAF", "\xF0\x80\x80\xAF",
      "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFE", "\xFF", "\xE4\xB8", "\xF0\x9F\x98", "\xED\xA0",
      "\xED", "\xC2"};
  for (const char * c : cases) {
    size_t at = 99;
    ASSERT_EQ(GCU_UTF_ERR_MALFORMED, to16(string("ab") + c, GCU_UTF_CARRY, nullptr, &at)) << hexOf(c);
    ASSERT_EQ(2u, at) << hexOf(c);
  }
}

// ---------------------------------------------------------------------------
// The edges of UTF-8.

TEST(UtfN, MaximalSubpartsFollowTheStandardsExample) {
  // Unicode Standard ch. 3, U+FFFD substitution of maximal subparts: the
  // worked example's bytes and the substitution it states.
  string in = "\x61\xF1\x80\x80\xE1\x80\xC2\x62\x80\x63\x80\xBF\x64";
  u16string out;
  ASSERT_EQ(GCU_UTF_OK, to16(in, GCU_UTF_REPLACE, &out));
  ASSERT_EQ(u"a\uFFFD\uFFFD\uFFFDb\uFFFDc\uFFFD\uFFFDd", out);
  ASSERT_TRUE(check8(in, GCU_UTF_REPLACE));

  // Each byte of a sequence that no well-formed sequence begins with is its
  // own subpart: an overlong, a surrogate (outside carry), above U+10FFFF.
  ASSERT_EQ(GCU_UTF_OK, to16("\xC0\xAF", GCU_UTF_REPLACE, &out));
  ASSERT_EQ(u"\uFFFD\uFFFD", out);
  ASSERT_EQ(GCU_UTF_OK, to16("\xE0\x80\x80", GCU_UTF_REPLACE, &out));
  ASSERT_EQ(u"\uFFFD\uFFFD\uFFFD", out);
  ASSERT_EQ(GCU_UTF_OK, to16("\xF4\x90\x80\x80", GCU_UTF_REPLACE, &out));
  ASSERT_EQ(u"\uFFFD\uFFFD\uFFFD\uFFFD", out);
  // The pinned case: E1 80 then ASCII is one U+FFFD, not two.
  ASSERT_EQ(GCU_UTF_OK, to16("\xE1\x80" "A", GCU_UTF_REPLACE, &out));
  ASSERT_EQ(u"\uFFFDA", out);
}

TEST(UtfN, EveryOneAndTwoByteInputAgreesWithTheReference) {
  for (unsigned a = 0; a < 256; ++a) {
    string one(1, (char)a);
    for (GCU_Utf_Rule rule : kRules) {
      ASSERT_TRUE(check8(one, rule));
    }
    for (unsigned b = 0; b < 256; ++b) {
      string two = {(char)a, (char)b};
      for (GCU_Utf_Rule rule : kRules) {
        ASSERT_TRUE(check8(two, rule, false));
      }
    }
  }
}

TEST(UtfN, EveryThreeByteInputAfterTheBoundaryLeadsAgreesWithTheReference) {
  // The lead bytes whose second-byte range is not the plain 80-BF, and their
  // neighbours: where an off-by-one in a bound would show.
  const unsigned leads[] = {0xC1, 0xC2, 0xDF, 0xE0, 0xE1, 0xEC, 0xED, 0xEE, 0xEF, 0xF0, 0xF4, 0xF5};
  for (unsigned a : leads) {
    for (unsigned b = 0; b < 256; ++b) {
      for (unsigned c = 0; c < 256; ++c) {
        string three = {(char)a, (char)b, (char)c};
        for (GCU_Utf_Rule rule : kRules) {
          ASSERT_TRUE(check8(three, rule, false));
        }
      }
    }
  }
}

TEST(UtfN, FourByteBoundariesAgreeWithTheReference) {
  const unsigned leads[] = {0xF0, 0xF1, 0xF3, 0xF4, 0xF5};
  const unsigned tails[] = {0x00, 0x41, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xBF, 0xC0, 0xED, 0xF4, 0xFF};
  for (unsigned a : leads) {
    for (unsigned b = 0; b < 256; ++b) {
      for (unsigned c : tails) {
        for (unsigned d : tails) {
          string four = {(char)a, (char)b, (char)c, (char)d};
          for (GCU_Utf_Rule rule : kRules) {
            ASSERT_TRUE(check8(four, rule, false));
          }
        }
      }
    }
  }
}

TEST(UtfN, EveryTruncationPointAgreesWithTheReference) {
  string whole = "A\xC3\xA9\xE4\xB8\x96\xF0\x9F\x98\x80" + enc8(0xD800) + enc8(0xDFFF) + string(1, '\0')
      + "\xF4\x8F\xBF\xBF" "z";
  for (size_t len = 0; len <= whole.size(); ++len) {
    for (size_t start = 0; start <= len; ++start) {
      for (GCU_Utf_Rule rule : kRules) {
        ASSERT_TRUE(check8(whole.substr(start, len - start), rule));
      }
    }
  }
  u16string units = u"A\u00E9\U0001F600";
  units += (char16_t)0xD800;
  units += (char16_t)0xDFFF;
  units += u'\0';
  units += u"\U0010FFFFz";
  for (size_t len = 0; len <= units.size(); ++len) {
    for (size_t start = 0; start <= len; ++start) {
      for (GCU_Utf_Rule rule : kRules) {
        ASSERT_TRUE(check16(units.substr(start, len - start), rule));
      }
    }
  }
}

TEST(UtfN, TheLastScalarIsAcceptedAndTheNextValueIsNot) {
  u16string out;
  ASSERT_EQ(GCU_UTF_OK, to16("\xF4\x8F\xBF\xBF", GCU_UTF_REFUSE, &out));
  ASSERT_EQ(u"\U0010FFFF", out);
  for (GCU_Utf_Rule rule : {GCU_UTF_REFUSE, GCU_UTF_CARRY}) {
    size_t at = 99;
    ASSERT_EQ(GCU_UTF_ERR_MALFORMED, to16("\xF4\x90\x80\x80", rule, nullptr, &at));
    ASSERT_EQ(0u, at);
  }
}

// ---------------------------------------------------------------------------
// NUL, empty input, and the contract.

TEST(UtfN, EmbeddedNulIsOrdinaryInBothDirections) {
  string in("a\0b\0", 4);
  u16string out;
  for (GCU_Utf_Rule rule : kRules) {
    ASSERT_EQ(GCU_UTF_OK, to16(in, rule, &out));
    ASSERT_EQ(u16string(u"a\0b\0", 4), out);
    string back;
    ASSERT_EQ(GCU_UTF_OK, to8(out, rule, &back));
    ASSERT_EQ(in, back);
  }
  // The strict pair stops at the first NUL; this family does not.
  ASSERT_EQ(2u, gcu_utf8_to_utf16(in.c_str(), nullptr, 0));
}

TEST(UtfN, EmptyInputIsEmptyOutputEvenWithNullPointers) {
  for (GCU_Utf_Rule rule : kRules) {
    size_t written = 99;
    ASSERT_EQ(GCU_UTF_OK, gcu_utf8_to_utf16_n(nullptr, 0, nullptr, 0, rule, &written, nullptr));
    ASSERT_EQ(0u, written);
    written = 99;
    ASSERT_EQ(GCU_UTF_OK, gcu_utf16_to_utf8_n(nullptr, 0, nullptr, 0, rule, &written, nullptr));
    ASSERT_EQ(0u, written);
    GCU_Char16 u = 0xAAAA;
    char c = 'x';
    ASSERT_EQ(GCU_UTF_OK, gcu_utf8_to_utf16_n("", 0, &u, 1, rule, &written, nullptr));
    ASSERT_EQ(0u, written);
    ASSERT_EQ(0xAAAAu, u);
    ASSERT_EQ(GCU_UTF_OK, gcu_utf16_to_utf8_n(&u, 0, &c, 0, rule, &written, nullptr));
    ASSERT_EQ('x', c);
  }
}

TEST(UtfN, BadArgumentsAreInvalidAndTouchNothing) {
  GCU_Char16 u[4] = {'a', 'b', 'c', 'd'};
  char c[4] = {'a', 'b', 'c', 'd'};
  size_t written = 99;
  size_t at = 99;
  ASSERT_EQ(GCU_UTF_ERR_INVALID, gcu_utf8_to_utf16_n(nullptr, 1, u, 4, GCU_UTF_REFUSE, &written, &at));
  ASSERT_EQ(GCU_UTF_ERR_INVALID, gcu_utf16_to_utf8_n(nullptr, 1, c, 4, GCU_UTF_REFUSE, &written, &at));
  ASSERT_EQ(GCU_UTF_ERR_INVALID, gcu_utf8_to_utf16_n(c, 4, nullptr, 4, GCU_UTF_REFUSE, &written, &at));
  ASSERT_EQ(GCU_UTF_ERR_INVALID, gcu_utf16_to_utf8_n(u, 4, nullptr, 4, GCU_UTF_REFUSE, &written, &at));
  ASSERT_EQ(GCU_UTF_ERR_INVALID, gcu_utf8_to_utf16_n(c, 4, u, 4, GCU_UTF_RULE_COUNT, &written, &at));
  ASSERT_EQ(GCU_UTF_ERR_INVALID, gcu_utf16_to_utf8_n(u, 4, c, 4, GCU_UTF_RULE_COUNT, &written, &at));
  ASSERT_EQ(99u, written);
  ASSERT_EQ(99u, at);
  ASSERT_EQ('a', u[0]);
  ASSERT_EQ('a', c[0]);
}

TEST(UtfN, MalformedInputOutranksAShortDestination) {
  // A caller told "too small" would grow the buffer and try again; the
  // input's problem must come first.
  GCU_Char16 u[1];
  size_t at = 99;
  ASSERT_EQ(GCU_UTF_ERR_MALFORMED, gcu_utf8_to_utf16_n("abc\xFF", 4, u, 1, GCU_UTF_REFUSE, nullptr, &at));
  ASSERT_EQ(3u, at);
  GCU_Char16 lone[] = {'a', 'b', 0xDC00};
  char c[1];
  ASSERT_EQ(GCU_UTF_ERR_MALFORMED, gcu_utf16_to_utf8_n(lone, 3, c, 1, GCU_UTF_REFUSE, nullptr, &at));
  ASSERT_EQ(2u, at);
}

TEST(UtfN, MeasuringAPrefixMapsByteOffsetsToUnitIndices) {
  // The contract's offset mapping: the units of the first k bytes, at a code
  // point boundary k, are the UTF-16 index of byte k.
  u16string s = u"a\u00E9\U0001F600" + u16string(1, (char16_t)0xDC00) + u"\u4E16z";
  string w;
  ASSERT_EQ(GCU_UTF_OK, to8(s, GCU_UTF_CARRY, &w));
  const size_t bytes[] = {0, 1, 3, 7, 10, 13, 14};
  const size_t units[] = {0, 1, 2, 4, 5, 6, 7};
  for (size_t i = 0; i < 7; ++i) {
    size_t n = 99;
    ASSERT_EQ(GCU_UTF_OK, gcu_utf8_to_utf16_n(w.data(), bytes[i], nullptr, 0, GCU_UTF_CARRY, &n, nullptr));
    ASSERT_EQ(units[i], n) << "byte " << bytes[i];
    ASSERT_EQ(GCU_UTF_OK, gcu_utf16_to_utf8_n(toUnits(s).data(), units[i], nullptr, 0, GCU_UTF_CARRY, &n, nullptr));
    ASSERT_EQ(bytes[i], n) << "unit " << units[i];
  }
}

TEST(UtfN, ALengthNoObjectCanHaveIsOverflowBeforeAnythingIsRead) {
  // The input starts with a refused byte, so a converter that skipped the
  // length check would report MALFORMED at 0 rather than read further; the
  // test needs only one valid byte behind the pointer.
  const char bad8[1] = {'\x80'};
  const GCU_Char16 bad16[1] = {0xDC00};
  size_t big8 = (size_t)PTRDIFF_MAX;
  size_t big16 = (size_t)PTRDIFF_MAX / sizeof(GCU_Char16);
  size_t at = 99;
  for (size_t n : {big8 + 1, SIZE_MAX}) {
    ASSERT_EQ(GCU_UTF_ERR_OVERFLOW, gcu_utf8_to_utf16_n(bad8, n, nullptr, 0, GCU_UTF_REFUSE, nullptr, &at));
  }
  for (size_t n : {big16 + 1, SIZE_MAX / 2 + 1, SIZE_MAX}) {
    ASSERT_EQ(GCU_UTF_ERR_OVERFLOW, gcu_utf16_to_utf8_n(bad16, n, nullptr, 0, GCU_UTF_REFUSE, nullptr, &at));
  }
  ASSERT_EQ(99u, at);
  // The largest length allowed is allowed: the bound is not off by one.
  ASSERT_EQ(GCU_UTF_ERR_MALFORMED, gcu_utf8_to_utf16_n(bad8, big8, nullptr, 0, GCU_UTF_REFUSE, nullptr, &at));
  ASSERT_EQ(0u, at);
  at = 99;
  ASSERT_EQ(GCU_UTF_ERR_MALFORMED, gcu_utf16_to_utf8_n(bad16, big16, nullptr, 0, GCU_UTF_REFUSE, nullptr, &at));
  ASSERT_EQ(0u, at);
}

TEST(UtfN, EveryStatusHasAName) {
  for (int s = 0; s < GCU_UTF_STATUS_COUNT; ++s) {
    ASSERT_STRNE("unknown", gcu_utf_status_string((GCU_Utf_Status)s)) << s;
  }
  ASSERT_STREQ("unknown", gcu_utf_status_string(GCU_UTF_STATUS_COUNT));
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
