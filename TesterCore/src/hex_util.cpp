#include "tester/hex_util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <functional>

namespace tester {

namespace {
int HexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
inline uint8_t Lower(uint8_t c) { return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 32) : c; }
}  // namespace

std::optional<std::vector<uint8_t>> ParseHexBytes(std::string_view text) {
  std::string digits;
  for (size_t i = 0; i < text.size(); ++i) {
    char c = text[i];
    if (c == '0' && i + 1 < text.size() && (text[i + 1] == 'x' || text[i + 1] == 'X')) {
      ++i;  // skip "0x"
      continue;
    }
    if (c == ' ' || c == ',' || c == '-' || c == ':' || c == '\t' || c == '\r' || c == '\n')
      continue;
    if (HexDigit(c) < 0)
      return std::nullopt;
    digits.push_back(c);
  }
  if (digits.empty() || digits.size() % 2 != 0)
    return std::nullopt;
  std::vector<uint8_t> out;
  out.reserve(digits.size() / 2);
  for (size_t i = 0; i < digits.size(); i += 2)
    out.push_back(static_cast<uint8_t>(HexDigit(digits[i]) * 16 + HexDigit(digits[i + 1])));
  return out;
}

std::vector<size_t> FindAll(const uint8_t* data, size_t size, const std::vector<uint8_t>& pattern, bool ignore_case, size_t max_results) {
  std::vector<size_t> out;
  if (!data || pattern.empty() || pattern.size() > size)
    return out;
  const uint8_t* end = data + size;
  if (!ignore_case) {
    std::boyer_moore_horspool_searcher searcher(pattern.begin(), pattern.end());
    for (const uint8_t* it = data; it < end && out.size() < max_results;) {
      const uint8_t* hit = std::search(it, end, searcher);
      if (hit == end)
        break;
      out.push_back(static_cast<size_t>(hit - data));
      it = hit + 1;  // overlapping matches
    }
    return out;
  }
  std::vector<uint8_t> pat(pattern.size());
  std::transform(pattern.begin(), pattern.end(), pat.begin(), Lower);
  for (size_t i = 0; i + pat.size() <= size && out.size() < max_results; ++i) {
    size_t k = 0;
    while (k < pat.size() && Lower(data[i + k]) == pat[k])
      ++k;
    if (k == pat.size())
      out.push_back(i);
  }
  return out;
}

std::string BytesToHex(const uint8_t* data, size_t size, char sep) {
  static const char kDigits[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(size * 3);
  for (size_t i = 0; i < size; ++i) {
    if (i && sep)
      out.push_back(sep);
    out.push_back(kDigits[data[i] >> 4]);
    out.push_back(kDigits[data[i] & 15]);
  }
  return out;
}

std::string BytesToAscii(const uint8_t* data, size_t size) {
  std::string out(size, '.');
  for (size_t i = 0; i < size; ++i)
    if (data[i] >= 0x20 && data[i] < 0x7f)
      out[i] = static_cast<char>(data[i]);
  return out;
}

std::string BytesToCArray(const uint8_t* data, size_t size) {
  std::string out = "{";
  char buf[8];
  for (size_t i = 0; i < size; ++i) {
    if (i % 16 == 0)
      out += "\n    ";
    std::snprintf(buf, sizeof(buf), "0x%02x", data[i]);
    out += buf;
    if (i + 1 < size)
      out += ", ";
  }
  out += "\n}";
  return out;
}

std::optional<uint64_t> ReadUInt(const uint8_t* data, size_t size, size_t offset, int bytes, bool big_endian) {
  if (!data || bytes <= 0 || bytes > 8 || offset + static_cast<size_t>(bytes) > size)
    return std::nullopt;
  uint64_t v = 0;
  for (int i = 0; i < bytes; ++i) {
    const uint64_t b = data[offset + (big_endian ? i : bytes - 1 - i)];
    v = (v << 8) | b;
  }
  return v;
}

}  // namespace tester
