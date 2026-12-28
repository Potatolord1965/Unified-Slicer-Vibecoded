#pragma once

#include <functional>
#include <optional>
#include <set>
#include <string>

namespace Slic3r { namespace CloudServiceStatus {

// Lets the project turn a printer service's cloud features off in installed apps without a release,
// for example when the service's owner asks for it. The app reads service-status.json from this
// project's repository once per start; the file can only turn services off. See docs/HLSD/device-hub.md.

// AppConfig key keeping the last file read, so a service that is off stays off before the check ends
// or when it fails. The file is kept rather than the services it turned off, so that an update which
// turns one on again works without a new check.
inline constexpr const char* CONFIG_KEY = "cloud_services_off";

// The services (cloud provider ids) that service-status.json turns off for `current_version`; none
// when `body` is not such a file. An entry is true (off in every version) or a version (off in the
// versions before it):
//   {"off": {"creality": true, "snapmaker": "1.6.0"}}
std::optional<std::set<std::string>> parse(const std::string& body, const std::string& current_version);

// The list in force. Any thread.
void set_off(std::set<std::string> services);
bool is_off(const std::string& service_id);

// What the user sees when they use a service that is off, translated.
std::string off_message(const std::string& service_name);

// Downloads the file in the background. `done` gets its text on a worker thread, only when parse() accepts it.
void fetch(std::function<void(std::string)> done);

}} // namespace Slic3r::CloudServiceStatus
