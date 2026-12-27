#include "CloudServiceStatus.hpp"

#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include "Http.hpp"
#include "libslic3r/Semver.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

namespace Slic3r { namespace CloudServiceStatus {

namespace {

constexpr const char* STATUS_URL = "https://raw.githubusercontent.com/Potatolord1965/Unified-Slicer-Vibecoded/main/service-status.json";

std::mutex s_mutex;
std::set<std::string> s_off;

} // namespace

std::optional<std::set<std::string>> parse(const std::string& body, const std::string& current_version)
{
    const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (!j.is_object() || !j.contains("off") || !j["off"].is_object())
        return std::nullopt;
    const auto mine = Semver::parse(current_version);
    std::set<std::string> services;
    for (const auto& [id, value] : j["off"].items()) {
        if (value.is_boolean()) {
            if (value.get<bool>())
                services.insert(id);
        } else if (value.is_string()) {
            const auto fixed_in = Semver::parse(value.get<std::string>());
            if (mine && fixed_in && *mine < *fixed_in)
                services.insert(id);
        }
    }
    return services;
}

std::string to_config(const std::set<std::string>& services) { return boost::join(services, ","); }

std::set<std::string> from_config(const std::string& value)
{
    std::vector<std::string> ids;
    boost::split(ids, value, boost::is_any_of(","), boost::token_compress_on);
    std::set<std::string> services(ids.begin(), ids.end());
    services.erase("");
    return services;
}

void set_off(std::set<std::string> services)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    s_off = std::move(services);
}

bool is_off(const std::string& service_id)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_off.count(service_id) > 0;
}

std::string off_message(const std::string& service_name)
{
    // TRN %1% is a printer service, e.g. "Creality".
    return GUI::format(
        _u8L("%1% cloud features are turned off in this version of Unified Slicer. Check for updates, or print over the local network."),
        service_name);
}

void fetch(const std::string& current_version, std::function<void(std::set<std::string>)> done)
{
    Http::get(STATUS_URL)
        .tls_verify(true)
        .size_limit(64 * 1024)
        .timeout_connect(10)
        .timeout_max(30)
        .on_error([](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "CloudServiceStatus: check failed, HTTP " << status << " " << error;
        })
        .on_complete([current_version, done = std::move(done)](std::string body, unsigned) {
            if (auto services = parse(body, current_version))
                done(std::move(*services));
            else
                BOOST_LOG_TRIVIAL(warning) << "CloudServiceStatus: unexpected answer";
        })
        .perform();
}

}} // namespace Slic3r::CloudServiceStatus
