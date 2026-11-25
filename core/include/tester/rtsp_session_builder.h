#pragma once
// Turns RtspSettings into concrete session configs (URLs). Pure functions - unit tested.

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

// Removes "user[:pass]@" from an RTSP URL.
std::string StripCredentials(const std::string& url);

// Reads the password from the environment variable named in settings (empty if unset).
std::string ReadPasswordFromEnv(const std::string& env_name);

}  // namespace tester
