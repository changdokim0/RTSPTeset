#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tester {

// "YYYY-MM-DD HH:MM:SS.mmm"
std::string FormatUtc(uint64_t epoch_ms);
std::string FormatLocal(uint64_t epoch_ms);

// Accepts:
//   1760837129394            epoch milliseconds (13+ digits)
//   1760837129               epoch seconds (10 digits or fewer)
//   2025-10-19 10:25:29[.394]   local time
//   2025-10-19 10:25:29[.394]Z  UTC ('T' may replace the space)
std::optional<uint64_t> ParseTime(std::string_view text);

uint64_t NowEpochMs();

// UTF-8 <-> wide / ANSI-codepage conversions (archive_manager takes narrow ANSI paths).
std::wstring Utf8ToWide(std::string_view s);
std::string WideToUtf8(std::wstring_view s);
std::string Utf8ToAcp(std::string_view s);

}  // namespace tester
