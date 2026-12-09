#pragma once
// Turns RtspSettings into concrete session configs (URLs, transport, playback range) and load
// options. Pure functions - unit tested.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "tester/rtsp_load_test.h"
#include "tester/settings.h"

namespace tester {

// Placeholders: numbered {port} {device}, both modes {index} {user} {password}.
// Blaze test builds rtsp://server/{chUUID}/<profile> (or /playback/...) for each selected channel.
// When `password` is empty the "user:password@" part is removed from the URL.
std::vector<std::string> ParseUrlLines(const std::string& text);
std::vector<std::string> ParseUuids(const std::string& text);
std::vector<RtspSessionConfig> BuildSessions(const RtspSettings& s, const std::string& password, size_t max_count = SIZE_MAX);

// Empty when the settings can be started; otherwise what is wrong (e.g. playback start time).
std::string ValidateRtspSettings(const RtspSettings& s);
RtspLoadOptions LoadOptionsFrom(const RtspSettings& s);

// Reads the password from the environment variable named in settings (empty if unset or the
// name is not a variable name). The user variable in HKCU\Environment is read first.
std::string ReadPasswordFromEnv(const std::string& env_name);
// Saves the password as the user environment variable `env_name` (HKCU\Environment, like setx);
// an empty password removes it. Never written to settings.ini.
bool SavePasswordToEnv(const std::string& env_name, const std::string& password);

}  // namespace tester
