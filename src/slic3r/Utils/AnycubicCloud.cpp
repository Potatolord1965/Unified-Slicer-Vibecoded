#include "AnycubicCloud.hpp"

#include "CloudServiceStatus.hpp"
#include "Http.hpp"
#include "SecretBox.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <ios>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#ifdef _WIN32
#include <boost/nowide/cstdlib.hpp>
#endif

namespace Slic3r { namespace Anycubic {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

namespace {

constexpr const char* API_ROOT = "https://cloud-universe.anycubic.com/p/p/workbench/api";
// The website's sign-in page lives here, and the API expects calls from the website to come from it.
constexpr const char* WEB_ORIGIN = "https://uc.makeronline.com";
constexpr const char* WEB_USER_AGENT =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/125.0.0.0 Safari/537.36";
// The application id and secret the website and Anycubic Slicer Next sign their calls with.
constexpr const char* APP_ID          = "f9b3528877c94d5c9c5af32245db46ef";
constexpr const char* APP_SECRET      = "0cf75926606049a3937f56b0373b99fb";
constexpr const char* VERSION_WEB     = "1.0.0";
constexpr const char* VERSION_SLICER  = "V3.0.0";
// Projects to ask for at once; a printer runs one job, so a page holds every running one.
constexpr int         PROJECTS_LIMIT  = 100;

std::string to_hex(const unsigned char* data, unsigned size)
{
    static const char* digits = "0123456789abcdef";
    std::string        out;
    out.reserve(size * 2);
    for (unsigned i = 0; i < size; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0F]);
    }
    return out;
}

// A field as text, whether the cloud sent it as a string or a number.
std::string str(const json& j, const char* key)
{
    if (!j.is_object())
        return {};
    const auto it = j.find(key);
    if (it == j.end() || it->is_null())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number_integer())
        return std::to_string(it->get<long long>());
    if (it->is_number())
        return std::to_string(it->get<double>());
    if (it->is_boolean())
        return it->get<bool>() ? "1" : "0";
    return {};
}

int num(const json& j, const char* key, int def)
{
    const std::string s = str(j, key);
    if (s.empty())
        return def;
    char*      end = nullptr;
    const long v   = std::strtol(s.c_str(), &end, 10);
    return end == s.c_str() ? def : int(v);
}

// Runs a prepared request synchronously. CODE_OK for 2xx, the HTTP status for an HTTP error,
// CODE_NETWORK when nothing came back.
int perform(Http& http, std::string& reply, std::string& error, const ProgressFn& progress = {}, const CancelledFn& cancelled = {})
{
    int  code       = CODE_NETWORK;
    bool was_cancel = false;
    http.on_complete([&](std::string body, unsigned status) {
            reply = std::move(body);
            code  = (status >= 200 && status < 300) ? CODE_OK : int(status);
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            reply = std::move(body);
            code  = status > 0 ? int(status) : CODE_NETWORK;
            std::string message;
            reply_data(reply, message);
            error = !message.empty() ? message : !err.empty() ? err : ("HTTP " + std::to_string(status));
        })
        .on_progress([&](Http::Progress p, bool& cancel) {
            if (cancelled && cancelled()) {
                cancel     = true;
                was_cancel = true;
            }
            if (progress && p.ultotal > 0)
                progress(int(p.ulnow * 100 / p.ultotal));
        })
        .perform_sync();
    return was_cancel ? CODE_CANCELLED : code;
}

std::string new_nonce() { return boost::uuids::to_string(boost::uuids::random_generator()()); }

long long now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// --- Session file -------------------------------------------------------------------------------

std::mutex  s_mutex;
bool        s_loaded = false;
Session     s_session;
std::string s_file;

std::string file_locked()
{
    if (s_file.empty())
        s_file = (fs::path(data_dir()) / "anycubic_cloud.json").string();
    return s_file;
}

void load_locked()
{
    if (s_loaded)
        return;
    s_loaded = true;
    try {
        boost::nowide::ifstream in(file_locked(), std::ios::binary);
        if (!in)
            return;
        const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const json        j = json::parse(SecretBox::open(data, "anycubic"), nullptr, false);
        if (j.is_object())
            s_session = Session::from_json(j);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Anycubic: could not read the saved Anycubic Cloud sign-in: " << e.what();
    }
}

void save_locked()
{
    try {
        SecretBox::write_private_file(file_locked(), SecretBox::seal(s_session.to_json().dump(), "anycubic"));
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Anycubic: could not save the Anycubic Cloud sign-in: " << e.what();
    }
}

void find_key(const json& j, const char* key, std::string& out)
{
    if (!out.empty())
        return;
    if (j.is_object()) {
        if (const auto it = j.find(key); it != j.end() && it->is_string() && !it->get<std::string>().empty()) {
            out = it->get<std::string>();
            return;
        }
        for (const auto& item : j.items())
            find_key(item.value(), key, out);
    } else if (j.is_array()) {
        for (const json& item : j)
            find_key(item, key, out);
    }
}

} // namespace

// --- Session ------------------------------------------------------------------------------------

std::string Session::label() const { return !email.empty() ? email : !nickname.empty() ? nickname : user_id; }

json Session::to_json() const
{
    return json{{"token", token},       {"mode", mode == AuthMode::Slicer ? "slicer" : "web"},
                {"access_token", access_token}, {"user_id", user_id},
                {"email", email},       {"nickname", nickname}};
}

Session Session::from_json(const json& j)
{
    Session s;
    s.token        = str(j, "token");
    s.mode         = str(j, "mode") == "slicer" ? AuthMode::Slicer : AuthMode::Web;
    s.access_token = str(j, "access_token");
    s.user_id      = str(j, "user_id");
    s.email        = str(j, "email");
    s.nickname     = str(j, "nickname");
    return s;
}

bool Printer::resin() const { return type == "LCD" || type == "lcd" || type == "DLP"; }

// --- Signing ------------------------------------------------------------------------------------

std::string signature(const std::string& app_id, const std::string& timestamp_ms, const std::string& version, const std::string& secret,
                      const std::string& nonce)
{
    const std::string input = app_id + timestamp_ms + version + secret + nonce + app_id;
    unsigned char     digest[EVP_MAX_MD_SIZE];
    unsigned int      length = 0;
    EVP_Digest(input.data(), input.size(), digest, &length, EVP_md5(), nullptr);
    return to_hex(digest, length);
}

std::map<std::string, std::string> auth_headers(AuthMode mode, long long timestamp_ms, const std::string& nonce)
{
    const std::string version = mode == AuthMode::Slicer ? VERSION_SLICER : VERSION_WEB;
    const std::string ts      = std::to_string(timestamp_ms);
    return {
        {"Xx-Device-Type", mode == AuthMode::Slicer ? "pcf" : "web"},
        {"Xx-Is-Cn", "1"},
        {"Xx-Nonce", nonce},
        {"Xx-Signature", signature(APP_ID, ts, version, APP_SECRET, nonce)},
        {"Xx-Timestamp", ts},
        {"Xx-Version", version},
        {"XX-LANGUAGE", "US"},
    };
}

// --- Parsing ------------------------------------------------------------------------------------

json reply_data(const std::string& body, std::string& message)
{
    message.clear();
    const json j = json::parse(body, nullptr, false);
    if (!j.is_object())
        return nullptr;
    message = str(j, "msg");
    const auto it = j.find("data");
    return it == j.end() ? json(nullptr) : *it;
}

bool parse_user(const std::string& body, Session& session)
{
    std::string message;
    const json  data = reply_data(body, message);
    if (!data.is_object() || str(data, "id").empty())
        return false;
    session.user_id  = str(data, "id");
    session.email    = str(data, "user_email");
    session.nickname = str(data, "user_nickname");
    return true;
}

bool parse_printers(const std::string& body, std::vector<Printer>& out)
{
    out.clear();
    std::string message;
    const json  data = reply_data(body, message);
    if (data.is_null())
        return json::parse(body, nullptr, false).is_object(); // no printers bound to the account
    if (!data.is_array())
        return false;
    for (const json& d : data) {
        Printer p;
        p.id = str(d, "id");
        if (p.id.empty())
            continue;
        p.name         = str(d, "name");
        p.model        = str(d, "model");
        p.type         = str(d, "type");
        p.machine_type = num(d, "machine_type", 0);
        // device_status 1 is online; is_printing 2 is busy.
        p.online       = num(d, "device_status", 0) == 1;
        p.busy         = num(d, "is_printing", 1) == 2;
        p.reason       = str(d, "reason");
        if (p.name.empty())
            p.name = p.model.empty() ? p.id : p.model;
        out.push_back(std::move(p));
    }
    return true;
}

bool parse_projects(const std::string& body, std::vector<Project>& out)
{
    out.clear();
    std::string message;
    const json  data = reply_data(body, message);
    if (data.is_null())
        return json::parse(body, nullptr, false).is_object();
    if (!data.is_array())
        return false;
    for (const json& d : data) {
        Project p;
        p.id = str(d, "id");
        if (p.id.empty())
            continue;
        p.printer_id   = str(d, "printer_id");
        p.progress     = num(d, "progress", -1);
        p.print_status = num(d, "print_status", 0);
        p.paused       = num(d, "pause", 0) == 1;
        p.remain_minutes = num(d, "remain_time", -1);
        p.name         = str(d, "gcode_name");
        if (p.name.empty())
            p.name = str(d, "name");
        // The job's name is often only inside its slice settings.
        if (p.name.empty()) {
            json slice = d.contains("slice_param") ? d["slice_param"] : json();
            if (slice.is_string())
                slice = json::parse(slice.get<std::string>(), nullptr, false);
            p.name = str(slice, "filename");
        }
        out.push_back(std::move(p));
    }
    return true;
}

json start_print_data(const std::string& file_id, bool delete_after)
{
    return json{
        {"filetype", 0},
        {"file_key", ""},
        {"file_name", ""},
        {"task_settings", {{"ai_detect", 0}, {"camera_timelapse", 0}}},
        {"file_id", std::strtoll(file_id.c_str(), nullptr, 10)},
        {"hollow_param", nullptr},
        {"is_delete_file", delete_after ? 1 : 0},
        {"matrix", ""},
        {"project_type", 1},
        {"punching_param", nullptr},
        {"slice_param", nullptr},
        {"slice_size", nullptr},
        {"template_id", 0},
    };
}

json order_body(Order order, const std::string& printer_id, const std::string& project_id, const json& data)
{
    return json{
        {"order_id", int(order)},
        {"printer_id", std::strtoll(printer_id.c_str(), nullptr, 10)},
        {"project_id", project_id.empty() ? 0LL : std::strtoll(project_id.c_str(), nullptr, 10)},
        {"data", data},
        {"ams_info", nullptr},
        {"settings", nullptr},
    };
}

std::string find_access_token(const std::string& config_text)
{
    const json  j = json::parse(config_text, nullptr, false);
    std::string out;
    if (!j.is_discarded())
        find_key(j, "access_token", out);
    return out;
}

std::string find_log_access_token(const std::string& log_text)
{
    // A JWT: three base64url parts. The last one is the current sign-in's.
    static const std::string base64url = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string              out;
    size_t                   out_pos = 0;
    for (const std::string key : {"accessToken", "id_token"})
        for (size_t pos = log_text.find(key); pos != std::string::npos; pos = log_text.find(key, pos + key.size())) {
            size_t begin = log_text.find_first_not_of(" \t", pos + key.size());
            if (begin == std::string::npos || log_text[begin] != '=')
                continue;
            begin = log_text.find_first_not_of(" \t", begin + 1);
            if (begin == std::string::npos || log_text.compare(begin, 3, "eyJ") != 0)
                continue;
            size_t end   = begin;
            int    parts = 0;
            while (parts < 3) {
                const size_t part_end = std::min(log_text.find_first_not_of(base64url, end), log_text.size());
                if (part_end == end)
                    break;
                end = part_end;
                if (++parts < 3) {
                    if (end == log_text.size() || log_text[end] != '.')
                        break;
                    ++end;
                }
            }
            if (parts == 3 && (out.empty() || pos > out_pos)) {
                out     = log_text.substr(begin, end - begin);
                out_pos = pos;
            }
        }
    return out;
}

std::string slicer_next_access_token(const std::string& dir)
{
    auto read = [](const fs::path& path) {
        boost::nowide::ifstream in(path.string(), std::ios::binary);
        return in ? std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) : std::string();
    };
    if (dir.empty())
        return {};
    if (std::string token = find_access_token(read(fs::path(dir) / "AnycubicSlicerNext.conf")); !token.empty())
        return token;
    // Newest log first; a run that made no sign-in call logs no token.
    std::vector<std::pair<std::time_t, fs::path>> logs;
    boost::system::error_code                     ec;
    for (fs::directory_iterator it(fs::path(dir) / "log", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.compare(0, 6, "debug_") != 0)
            continue;
        boost::system::error_code time_ec;
        const std::time_t         time = fs::last_write_time(it->path(), time_ec);
        if (!time_ec)
            logs.emplace_back(time, it->path());
    }
    std::sort(logs.begin(), logs.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    constexpr size_t MAX_LOGS = 5;
    for (size_t i = 0; i < std::min(logs.size(), MAX_LOGS); ++i)
        if (std::string token = find_log_access_token(read(logs[i].second)); !token.empty())
            return token;
    return {};
}

std::string slicer_next_dir()
{
#ifdef _WIN32
    const char* appdata = boost::nowide::getenv("APPDATA");
    if (appdata == nullptr || *appdata == '\0')
        return {};
    return (fs::path(appdata) / "AnycubicSlicerNext").string();
#else
    return {};
#endif
}

std::string website_url() { return "https://cloud-universe.anycubic.com/file"; }

bool is_website_page(const std::string& url)
{
    const std::string origin = "https://cloud-universe.anycubic.com";
    return url.compare(0, origin.size(), origin) == 0 && (url.size() == origin.size() || url[origin.size()] == '/' ||
                                                          url[origin.size()] == '?' || url[origin.size()] == '#');
}

// --- SessionStore -------------------------------------------------------------------------------

Session SessionStore::get()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    load_locked();
    return s_session;
}

void SessionStore::set(const Session& session)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    load_locked();
    s_session = session;
    save_locked();
}

void SessionStore::clear()
{
    std::lock_guard<std::mutex> lock(s_mutex);
    load_locked();
    s_session = Session();
    save_locked();
}

void SessionStore::keep_renewed(const Session& session)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    load_locked();
    if (!session.valid() || session.user_id.empty() || session.user_id != s_session.user_id || session.token == s_session.token)
        return;
    s_session = session;
    save_locked();
}

void SessionStore::set_file(const std::string& path)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    s_file    = path;
    s_loaded  = false;
    s_session = Session();
}

// --- Client -------------------------------------------------------------------------------------

int Client::call(const std::string& method, const std::string& path, const json& body, json& data, std::string& error, bool with_token)
{
    if (CloudServiceStatus::is_off("anycubic")) {
        error = CloudServiceStatus::off_message("Anycubic");
        return CODE_NETWORK;
    }
    if (with_token && !m_session.valid())
        return CODE_NO_LOGIN;
    const std::string url  = std::string(API_ROOT) + path;
    Http              http = method == "POST" ? Http::post(url) : Http::get(url);
    // Http leaves certificate checks off by default; the token must only go to the real Anycubic Cloud.
    http.tls_verify(true).timeout_connect(10).timeout_max(30).header("Content-Type", "application/json");
    for (const auto& [name, value] : auth_headers(m_session.mode, now_ms(), new_nonce()))
        http.header(name, value);
    if (with_token)
        http.header("XX-Token", m_session.token);
    if (m_session.mode == AuthMode::Web)
        http.header("User-Agent", WEB_USER_AGENT).header("Origin", WEB_ORIGIN);
    if (method == "POST")
        http.set_post_body(body.is_null() ? std::string("{}") : body.dump());

    std::string reply;
    const int   code = perform(http, reply, error);
    if (code != CODE_OK)
        return code;
    std::string message;
    data = reply_data(reply, message);
    if (data.is_null() && json::parse(reply, nullptr, false).is_discarded()) {
        error = _u8L("Anycubic Cloud sent a reply that could not be read.");
        return CODE_PARSE;
    }
    if (data.is_null()) {
        error = !message.empty() ? message : _u8L("Anycubic Cloud refused the request.");
        return CODE_REFUSED;
    }
    return CODE_OK;
}

int Client::call_renewing(const std::string& method, const std::string& path, const json& body, json& data, std::string& error)
{
    int code = call(method, path, body, data, error);
    // An expired user token gets a null reply; a Slicer Next sign-in can make a new one.
    if ((code == CODE_REFUSED || code == CODE_UNAUTHORIZED) && m_session.mode == AuthMode::Slicer && !m_session.access_token.empty() &&
        !m_renewed) {
        m_renewed = true;
        std::string renew_error;
        if (sign_in_with_access_token(renew_error) == CODE_OK)
            code = call(method, path, body, data, error);
    }
    return code;
}

int Client::sign_in_with_access_token(std::string& error)
{
    if (m_session.access_token.empty())
        return CODE_NO_LOGIN;
    json      data;
    const int code = call("POST", "/v3/public/loginWithAccessToken",
                          json{{"device_type", m_session.mode == AuthMode::Slicer ? "pcf" : "web"}, {"access_token", m_session.access_token}},
                          data, error, false);
    if (code != CODE_OK)
        return code == CODE_REFUSED ? CODE_UNAUTHORIZED : code;
    const std::string token = str(data, "token");
    if (token.empty()) {
        error = _u8L("Anycubic Cloud did not accept the Anycubic Slicer Next sign-in.");
        return CODE_UNAUTHORIZED;
    }
    m_session.token = token;
    return CODE_OK;
}

int Client::user_info(std::string& error)
{
    json data;
    int  code = call_renewing("GET", "/user/profile/userInfo", nullptr, data, error);
    // A token the cloud no longer takes gets a null reply here.
    if (code == CODE_REFUSED)
        code = CODE_UNAUTHORIZED;
    if (code != CODE_OK)
        return code;
    if (!parse_user(json{{"data", data}}.dump(), m_session)) {
        error = _u8L("Anycubic Cloud sent a reply that could not be read.");
        return CODE_PARSE;
    }
    return CODE_OK;
}

int Client::printers(std::vector<Printer>& out, std::string& error)
{
    json      data;
    const int code = call_renewing("GET", "/work/printer/getPrinters", nullptr, data, error);
    // Null both for a token the cloud no longer takes and for an account without printers; the user's
    // profile tells the two apart.
    if (code == CODE_REFUSED) {
        out.clear();
        return user_info(error);
    }
    if (code != CODE_OK)
        return code;
    return parse_printers(json{{"data", data}}.dump(), out) ? CODE_OK : CODE_PARSE;
}

int Client::printing_projects(std::vector<Project>& out, std::string& error)
{
    json      data;
    const int code = call_renewing("GET", "/work/project/getProjects?print_status=1&page=1&limit=" + std::to_string(PROJECTS_LIMIT), nullptr,
                                   data, error);
    if (code == CODE_REFUSED) { // no job running
        out.clear();
        return CODE_OK;
    }
    if (code != CODE_OK)
        return code;
    return parse_projects(json{{"data", data}}.dump(), out) ? CODE_OK : CODE_PARSE;
}

int Client::upload_temp(const std::string& path, const std::string& file_name, const ProgressFn& progress, const CancelledFn& cancelled,
                        std::string& file_id, std::string& error)
{
    boost::system::error_code ec;
    const auto                size = fs::file_size(fs::path(path), ec);
    if (ec || size == 0) {
        error = _u8L("Could not read the print file.");
        return CODE_FILE;
    }

    json lock;
    int  code = call_renewing("POST", "/v2/cloud_storage/lockStorageSpace",
                              json{{"name", file_name}, {"size", static_cast<unsigned long long>(size)}, {"is_temp_file", 1}}, lock, error);
    if (code != CODE_OK)
        return code;
    const std::string lock_id = str(lock, "id");
    const std::string url     = str(lock, "preSignUrl");
    if (lock_id.empty() || url.empty()) {
        error = _u8L("Anycubic Cloud did not hand out an upload address.");
        return CODE_PARSE;
    }

    // The upload address is signed storage: the file only, never the token.
    Http put = Http::put(url);
    put.tls_verify(true).set_put_body(fs::path(path)).timeout_connect(10);
    std::string ignored;
    code = perform(put, ignored, error, progress, cancelled);

    json claimed;
    if (code == CODE_OK)
        code = call_renewing("POST", "/v2/profile/newUploadFile", json{{"user_lock_space_id", std::strtoll(lock_id.c_str(), nullptr, 10)}},
                             claimed, error);
    if (code == CODE_OK) {
        file_id = str(claimed, "id");
        if (file_id.empty()) {
            error = _u8L("Anycubic Cloud did not register the uploaded file.");
            code  = CODE_PARSE;
        }
    }

    // Releases the reservation; a failed upload also drops what reached the storage.
    json        unlocked;
    std::string unlock_error;
    call("POST", "/v2/cloud_storage/unlockStorageSpace",
         json{{"id", std::strtoll(lock_id.c_str(), nullptr, 10)}, {"is_delete_cos", code == CODE_OK ? 0 : 1}}, unlocked, unlock_error);
    if (!unlock_error.empty())
        BOOST_LOG_TRIVIAL(warning) << "Anycubic: releasing the upload space failed: " << unlock_error;
    return code;
}

int Client::start_print(const std::string& printer_id, const std::string& file_id, std::string& error)
{
    json data;
    // The cloud may not list a file it registered a moment ago yet ("No file found"): try again shortly.
    int code = CODE_REFUSED;
    for (int attempt = 0; attempt < 3; ++attempt) {
        code = call_renewing("POST", "/work/operation/sendOrder", order_body(Order::StartPrint, printer_id, {}, start_print_data(file_id, true)),
                             data, error);
        if (code != CODE_REFUSED || error.find("No file found") == std::string::npos)
            break;
        std::this_thread::sleep_for(std::chrono::seconds(3));
    }
    return code;
}

int Client::control(Order order, const std::string& printer_id, const std::string& project_id, std::string& error)
{
    json data;
    return call_renewing("POST", "/work/operation/sendOrder", order_body(order, printer_id, project_id, nullptr), data, error);
}

}} // namespace Slic3r::Anycubic
