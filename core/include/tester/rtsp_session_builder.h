#pragma once
// Turns RtspSettings into concrete session configs (URLs, transport, playback range) and load
// options. Pure functions - unit tested.

#include <string>
#include <utility>
#include <vector>

#include "tester/rtsp_load_test.h"
#include "tester/settings.h"

namespace tester {

// Template placeholders: {ip} {port} {device} {profile} {index} {user} {password}
// When `password` is empty the "user:password@" part is removed from the URL.
std::vector<RtspSessionConfig> BuildTemplateSessions(const RtspSettings& s, const std::string& password);
std::vector<RtspSessionConfig> BuildCsvSessions(const RtspSettings& s, const std::vector<std::pair<std::string, std::string>>& hosts,
                                                const std::string& password);

// Empty when the settings can be started; otherwise what is wrong (e.g. playback start time).
std::string ValidateRtspSettings(const RtspSettings& s);
RtspLoadOptions LoadOptionsFrom(const RtspSettings& s);

// Reads the password from the environment variable named in settings (empty if unset).
std::string ReadPasswordFromEnv(const std::string& env_name);

}  // namespace tester
