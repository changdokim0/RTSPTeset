#pragma once
// Byte search / formatting helpers for the hex viewer (pure, unit tested).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tester {

// Accepts "00 00 01", "000001", "0x00,0x01", "00-00-01". nullopt on bad digits / odd count.
std::optional<std::vector<uint8_t>> ParseHexBytes(std::string_view text);

// All (overlapping) match offsets of `pattern`, at most `max_results`.
std::vector<size_t> FindAll(const uint8_t* data, size_t size, const std::vector<uint8_t>& pattern, bool ignore_case = false,
                            size_t max_results = 100000);

std::string BytesToHex(const uint8_t* data, size_t size, char sep = ' ');  // "0A 1B"
std::string BytesToAscii(const uint8_t* data, size_t size);                // non-printable -> '.'
std::string BytesToCArray(const uint8_t* data, size_t size);               // "{ 0x0a, 0x1b }"

// Little / big endian read of up to 8 bytes (missing bytes -> nullopt).
std::optional<uint64_t> ReadUInt(const uint8_t* data, size_t size, size_t offset, int bytes, bool big_endian);

}  // namespace tester
