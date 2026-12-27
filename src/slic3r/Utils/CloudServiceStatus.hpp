#pragma once

#include <functional>
#include <optional>
#include <set>
#include <string>

namespace Slic3r { namespace CloudServiceStatus {

// Lets the project turn a printer service's cloud features off in installed apps without a release,
// for example when the service's owner asks for it. The app reads service-status.json from this
// project's repository once per start; the file can only turn services off. See docs/HLSD/device-hub.md.

// AppConfig key keeping the last known list, so a service that is off stays off before the check ends
// or when it fails.
inline constexpr const char* CONFIG_KEY = "cloud_services_off";

// The services (cloud provider ids) that service-status.json turns off for `current_version`; none
// when `body` is not such a file. An entry is true (off in every version) or a version (off in the
// versions before it):
//   {"off": {"creality": true, "snapmaker": "1.6.0"}}
std::optional<std::set<std::string>> parse(const std::string& body, const std::string& current_version);

// The list as the AppConfig value ("creality,snapmaker") and back.
std::string to_config(const std::set<std::string>& services);
std::set<std::string> from_config(const std::string& value);

// The list in force. Any thread.
void set_off(std::set<std::string> services);
bool is_off(const std::string& service_id);

// What the user sees when they use a service that is off, translated.
std::string off_message(const std::string& service_name);

// Downloads the file in the background. `done` runs on a worker thread, only when a valid file came back.
void fetch(const std::string& current_version, std::function<void(std::set<std::string>)> done);

}} // namespace Slic3r::CloudServiceStatus
