#include "CrealityCloudServiceAgent.hpp"

#include "CrealityCloud.hpp"

#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

using nlohmann::json;
namespace CC = CrealityCloud;

namespace {
constexpr const char* AGENT_VERSION = "1.0.0";
}

CrealityCloudServiceAgent::CrealityCloudServiceAgent(std::string log_dir) : m_log_dir(std::move(log_dir)) {}

int CrealityCloudServiceAgent::set_config_dir(std::string /*config_dir*/)
{
    // The session file lives in the data directory, next to the Orca account's files.
    return BAMBU_NETWORK_SUCCESS;
}

bool CrealityCloudServiceAgent::is_user_login() { return CC::SessionStore::get().valid(); }

int CrealityCloudServiceAgent::user_logout(bool /*request*/)
{
    CC::SessionStore::clear();
    return BAMBU_NETWORK_SUCCESS;
}

std::string CrealityCloudServiceAgent::get_user_id() { return CC::SessionStore::get().user_id; }

std::string CrealityCloudServiceAgent::get_user_name()
{
    const CC::Session s = CC::SessionStore::get();
    return s.nickname.empty() ? s.user_id : s.nickname;
}

std::string CrealityCloudServiceAgent::get_user_avatar() { return CC::SessionStore::get().avatar; }

std::string CrealityCloudServiceAgent::get_user_nickname() { return CC::SessionStore::get().nickname; }

std::string CrealityCloudServiceAgent::build_login_cmd()
{
    return json{{"command", "creality_userlogin"}, {"data", json::parse(build_login_info())}}.dump();
}

std::string CrealityCloudServiceAgent::build_logout_cmd() { return json{{"command", "creality_useroffline"}}.dump(); }

std::string CrealityCloudServiceAgent::build_login_info()
{
    const CC::Session s = CC::SessionStore::get();
    // The token stays out of anything handed to a web page.
    return json{{"user_id", s.user_id},
                {"nickname", s.nickname},
                {"avatar", s.avatar},
                {"logged_in", s.valid()},
                {"region", CC::region_to_string(s.region)}}
        .dump();
}

std::string CrealityCloudServiceAgent::get_access_token() const { return CC::SessionStore::get().token; }

bool CrealityCloudServiceAgent::ensure_token_fresh(const std::string& /*reason*/)
{
    // Creality tokens are long-lived and have no refresh flow; an expired one surfaces as code 4 and needs a new sign-in.
    return CC::SessionStore::get().valid();
}

std::string CrealityCloudServiceAgent::get_cloud_service_host() { return CC::api_base_url(CC::SessionStore::get().region); }

int CrealityCloudServiceAgent::get_user_print_info(unsigned int* http_code, std::string* http_body)
{
    const CC::Session s = CC::SessionStore::get();
    if (!s.valid())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    std::vector<CC::Device> devices;
    std::string             error;
    const int               code = CC::Client(s).list_devices(devices, error);
    if (http_code)
        *http_code = code == CC::CODE_OK ? 200 : (code == CC::CODE_TOKEN_INVALID ? 401 : 500);
    if (code != CC::CODE_OK) {
        if (http_body)
            *http_body = json{{"error", error}, {"code", code}}.dump();
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    json list = json::array();
    for (const CC::Device& d : devices)
        list.push_back({{"dev_id", d.dn},
                        {"dev_name", d.name},
                        {"dev_type", d.model},
                        {"online", d.online},
                        {"status", CC::print_state_text(d.state)},
                        {"progress", d.progress}});
    if (http_body)
        *http_body = json{{"devices", list}}.dump();
    return BAMBU_NETWORK_SUCCESS;
}

int CrealityCloudServiceAgent::get_user_info(int* identifier)
{
    if (identifier) {
        try {
            *identifier = std::stoi(CC::SessionStore::get().user_id);
        } catch (...) {
            *identifier = 0;
        }
    }
    return is_user_login() ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_INVALID_HANDLE;
}

std::string CrealityCloudServiceAgent::get_version() { return AGENT_VERSION; }

int CrealityCloudServiceAgent::set_on_server_connected_fn(AppOnServerConnectedFn fn)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_on_server_connected = std::move(fn);
    return BAMBU_NETWORK_SUCCESS;
}

int CrealityCloudServiceAgent::set_on_http_error_fn(AppOnHttpErrorFn fn)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_on_http_error = std::move(fn);
    return BAMBU_NETWORK_SUCCESS;
}

int CrealityCloudServiceAgent::set_queue_on_main_fn(QueueOnMainFn fn)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_queue_on_main = std::move(fn);
    return BAMBU_NETWORK_SUCCESS;
}

} // namespace Slic3r
