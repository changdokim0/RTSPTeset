#include <gtest/gtest.h>

#include <cstring>

#include "tester/hex_util.h"

using namespace tester;

TEST(HexUtil, ParseHexBytesFormats) {
  const std::vector<uint8_t> want = {0x00, 0x00, 0x01, 0xAB};
  EXPECT_EQ(ParseHexBytes("00 00 01 ab"), want);
  EXPECT_EQ(ParseHexBytes("000001AB"), want);
  EXPECT_EQ(ParseHexBytes("0x00,0x00, 0x01,0xab"), want);
  EXPECT_EQ(ParseHexBytes("00-00-01-AB"), want);
  EXPECT_FALSE(ParseHexBytes("0"));
  EXPECT_FALSE(ParseHexBytes("zz"));
  EXPECT_FALSE(ParseHexBytes(""));
}

TEST(HexUtil, FindAllOverlappingAndLimit) {
  const uint8_t d[] = {0, 0, 0, 1, 0x65, 0, 0, 1, 0x41};
  auto hits = FindAll(d, sizeof(d), {0, 0, 1});
  EXPECT_EQ(hits, (std::vector<size_t>{1, 5}));
  EXPECT_EQ(FindAll(d, sizeof(d), {0, 0}), (std::vector<size_t>{0, 1, 5}));
  EXPECT_EQ(FindAll(d, sizeof(d), {0, 0}, false, 2).size(), 2u);
  EXPECT_TRUE(FindAll(d, sizeof(d), {9}).empty());
  EXPECT_TRUE(FindAll(d, 2, {0, 0, 1}).empty());
}

TEST(HexUtil, FindAllIgnoreCase) {
  const char* s = "<tt:Frame UtcTime> <TT:FRAME>";
  const auto* d = reinterpret_cast<const uint8_t*>(s);
  const std::vector<uint8_t> pat = {'t', 't', ':', 'f', 'r', 'a', 'm', 'e'};
  EXPECT_TRUE(FindAll(d, std::strlen(s), pat, false).empty());
  EXPECT_EQ(FindAll(d, std::strlen(s), pat, true), (std::vector<size_t>{1, 20}));
}

TEST(HexUtil, Formatting) {
  const uint8_t d[] = {0x0a, 0x1b, 'A', 0x7f};
  EXPECT_EQ(BytesToHex(d, 4), "0A 1B 41 7F");
  EXPECT_EQ(BytesToHex(d, 2, 0), "0A1B");
  EXPECT_EQ(BytesToAscii(d, 4), "..A.");
  EXPECT_EQ(BytesToCArray(d, 2), "{\n    0x0a, 0x1b\n}");
}

TEST(HexUtil, ReadUInt) {
  const uint8_t d[] = {0x01, 0x02, 0x03, 0x04};
  EXPECT_EQ(ReadUInt(d, 4, 0, 2, false), 0x0201u);
  EXPECT_EQ(ReadUInt(d, 4, 0, 2, true), 0x0102u);
  EXPECT_EQ(ReadUInt(d, 4, 0, 4, true), 0x01020304u);
  EXPECT_EQ(ReadUInt(d, 4, 1, 1, false), 0x02u);
  EXPECT_FALSE(ReadUInt(d, 4, 2, 4, false));
}
