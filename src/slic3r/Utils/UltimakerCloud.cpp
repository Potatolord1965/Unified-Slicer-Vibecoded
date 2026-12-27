#include "UltimakerCloud.hpp"

#include "Bonjour.hpp"
#include "CloudServiceStatus.hpp"
#include "Http.hpp"
#include "SecretBox.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <exception>
#include <ios>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace Ultimaker {

using nlohmann::json;
namespace fs = boost::filesystem;

namespace {

std::string str(const json& obj, const char* key)
{
    if (!obj.is_object())
        return {};
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number_integer())
        return std::to_string(it->get<long long>());
    if (it->is_number())
        return std::to_string(it->get<double>());
    if (it->is_boolean())
        return it->get<bool>() ? "true" : "false";
    return {};
}

int num(const json& obj, const char* key, int fallback = 0)
{
    if (!obj.is_object())
        return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null())
        return fallback;
    if (it->is_number())
        return int(it->get<double>());
    if (it->is_string()) {
        try {
            return std::stoi(it->get<std::string>());
        } catch (...) {}
    }
    return fallback;
}

bool flag(const json& obj, const char* key, bool fallback)
{
    if (!obj.is_object())
        return fallback;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null())
        return fallback;
    if (it->is_boolean())
        return it->get<bool>();
    if (it->is_number())
        return it->get<double>() != 0.;
    return fallback;
}

// Digital Factory wraps every reply in {"data": ...}; the printer's own API does not.
const json& unwrap(const json& j)
{
    if (j.is_object()) {
        auto it = j.find("data");
        if (it != j.end())
            return *it;
    }
    return j;
}

Printer parse_printer(const json& p)
{
    Printer out;
    out.uuid        = str(p, "uuid");
    out.unique_name = str(p, "unique_name");
    out.name        = str(p, "friendly_name");
    if (out.name.empty())
        out.name = out.unique_name;
    out.variant  = str(p, "machine_variant");
    out.status   = str(p, "status");
    out.ip       = str(p, "ip_address");
    out.firmware = str(p, "firmware_version");
    out.enabled  = flag(p, "enabled", true);
    if (auto it = p.find("configuration"); it != p.end() && it->is_array()) {
        for (const json& c : *it) {
            Core core;
            core.extruder   = num(c, "extruder_index");
            core.print_core = str(c, "print_core_id");
            if (auto m = c.find("material"); m != c.end() && m->is_object()) {
                core.material.type  = str(*m, "material");
                core.material.brand = str(*m, "brand");
                core.material.color = str(*m, "color");
                core.material.guid  = str(*m, "guid");
            }
            out.cores.push_back(std::move(core));
        }
    }
    return out;
}

Job parse_job(const json& j)
{
    Job out;
    out.uuid         = str(j, "uuid");
    out.name         = str(j, "name");
    out.status       = str(j, "status");
    out.printer_uuid = str(j, "printer_uuid");
    out.assigned_to  = str(j, "assigned_to");
    out.owner        = str(j, "owner");
    out.time_elapsed = num(j, "time_elapsed");
    out.time_total   = num(j, "time_total");
    return out;
}

template<class T, class Fn> bool parse_list(const std::string& body, std::vector<T>& out, Fn&& parse_one)
{
    out.clear();
    const json j = json::parse(body, nullptr, false);
    if (j.is_discarded())
        return false;
    const json& list = unwrap(j);
    if (!list.is_array())
        return false;
    for (const json& item : list)
        if (item.is_object())
            out.push_back(parse_one(item));
    return true;
}

// Runs a prepared request synchronously. Returns CODE_OK for 2xx, the HTTP status for an HTTP error,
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
            error = parse_cloud_error(reply);
            if (error.empty())
                error = !err.empty() ? err : ("HTTP " + std::to_string(status));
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
    if (was_cancel)
        return CODE_CANCELLED;
    return code;
}

std::string strip_scheme(std::string host)
{
    for (const char* scheme : {"http://", "https://"})
        if (boost::istarts_with(host, scheme))
            host = host.substr(std::char_traits<char>::length(scheme));
    while (!host.empty() && host.back() == '/')
        host.pop_back();
    return host;
}

// Host without a port, for the camera on port 8080.
std::string host_only(const std::string& host)
{
    if (!host.empty() && host.front() == '[') {
        const size_t end = host.find(']');
        return end == std::string::npos ? host : host.substr(0, end + 1);
    }
    const size_t colon = host.find(':');
    return colon == std::string::npos ? host : host.substr(0, colon);
}

// --- Session file -------------------------------------------------------------------------------

std::mutex  s_mutex;
bool        s_loaded = false;
Session     s_session;
std::string s_file;

std::string file_locked()
{
    if (s_file.empty())
        s_file = (fs::path(data_dir()) / "ultimaker_cloud.json").string();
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
        const json        j = json::parse(SecretBox::open(data, "ultimaker"), nullptr, false);
        if (!j.is_object())
            return;
        s_session.token = str(j, "token");
        s_session.label = str(j, "label");
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Ultimaker: could not read the saved Digital Factory sign-in: " << e.what();
    }
}

void save_locked()
{
    try {
        const std::string data = SecretBox::seal(json{{"token", s_session.token}, {"label", s_session.label}}.dump(), "ultimaker");
        SecretBox::write_private_file(file_locked(), data);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Ultimaker: could not save the Digital Factory sign-in: " << e.what();
    }
}

} // namespace

// --- Job ----------------------------------------------------------------------------------------

int Job::progress() const
{
    if (time_total <= 0 || !active())
        return -1;
    return std::clamp(time_elapsed * 100 / time_total, 0, 100);
}

bool Job::active() const
{
    return status == "printing" || status == "pausing" || status == "paused" || status == "resuming" || status == "pre_print" ||
           status == "sent_to_printer";
}

// --- Helpers ------------------------------------------------------------------------------------

std::string status_label(const std::string& status)
{
    if (status == "idle") return _u8L("Idle");
    if (status == "printing") return _u8L("Printing");
    if (status == "pre_print") return _u8L("Preparing");
    if (status == "pausing") return _u8L("Pausing");
    if (status == "paused") return _u8L("Paused");
    if (status == "resuming") return _u8L("Resuming");
    if (status == "error") return _u8L("Error");
    if (status == "maintenance") return _u8L("Maintenance");
    if (status == "booting") return _u8L("Starting up");
    if (status == "unreachable") return _u8L("Offline");
    if (status == "queued") return _u8L("Queued");
    if (status == "wait_cleanup") return _u8L("Waiting for the build plate to be cleared");
    if (status == "finished") return _u8L("Finished");
    if (status == "aborted" || status == "aborted_wait_cleanup") return _u8L("Aborted");
    if (status == "failed" || status == "failed_wait_cleanup") return _u8L("Failed");
    if (status == "sent_to_printer") return _u8L("Sending to the printer");
    if (status == "wait_user_action") return _u8L("Waiting for action on the printer");
    if (status.empty()) return _u8L("Unknown");
    std::string s = status;
    std::replace(s.begin(), s.end(), '_', ' ');
    s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

bool printer_ready(const std::string& status) { return status == "idle"; }

std::string model_name(const std::string& variant_or_type)
{
    std::string s = variant_or_type;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    std::replace(s.begin(), s.end(), '_', ' ');
    for (const char* prefix : {"ultimaker ", "makerbot "})
        if (boost::starts_with(s, prefix))
            s = s.substr(std::char_traits<char>::length(prefix));
    // Digital Factory types run the words together ("methodx", "s5", "factor4", "sketch large").
    static const std::vector<std::pair<std::string, std::string>> names = {
        {"methodxl", "UltiMaker Method XL"}, {"method xl", "UltiMaker Method XL"}, {"methodx", "UltiMaker Method X"},
        {"method x", "UltiMaker Method X"},  {"method", "UltiMaker Method"},        {"sketch sprint", "UltiMaker Sketch Sprint"},
        {"sketch large", "UltiMaker Sketch Large"}, {"sketch", "UltiMaker Sketch"}, {"factor4", "UltiMaker Factor 4"},
        {"factor 4", "UltiMaker Factor 4"},  {"s3", "UltiMaker S3"},                {"s5", "UltiMaker S5"},
        {"s6", "UltiMaker S6"},              {"s7", "UltiMaker S7"},                {"s8", "UltiMaker S8"},
        {"3 extended", "UltiMaker 3 Extended"}, {"3", "UltiMaker 3"},               {"2 plus connect", "UltiMaker 2+ Connect"},
    };
    for (const auto& [key, name] : names)
        if (s == key || boost::starts_with(s, key + " "))
            return name;
    return variant_or_type;
}

std::string content_type_for(const std::string& file_name)
{
    if (boost::iends_with(file_name, ".ufp"))
        return "application/x-ufp";
    if (boost::iends_with(file_name, ".makerbot"))
        return "application/x-makerbot";
    return "text/x-gcode";
}

// --- Parsing ------------------------------------------------------------------------------------

bool parse_system(const std::string& body, SystemInfo& out)
{
    const json j = json::parse(body, nullptr, false);
    if (!j.is_object())
        return false;
    out.name     = str(j, "name");
    out.variant  = str(j, "variant");
    out.firmware = str(j, "firmware");
    out.guid     = str(j, "guid");
    return !out.variant.empty() || !out.name.empty();
}

bool parse_printers(const std::string& body, std::vector<Printer>& out) { return parse_list(body, out, parse_printer); }

bool parse_jobs(const std::string& body, std::vector<Job>& out) { return parse_list(body, out, parse_job); }

bool parse_clusters(const std::string& body, std::vector<Cluster>& out)
{
    return parse_list(body, out, [](const json& c) {
        Cluster cl;
        cl.id           = str(c, "cluster_id");
        cl.name         = str(c, "friendly_name");
        if (cl.name.empty())
            cl.name = str(c, "host_name");
        cl.printer_type = str(c, "printer_type");
        cl.host_ip      = str(c, "host_internal_ip");
        cl.host_guid    = str(c, "host_guid");
        cl.firmware     = str(c, "host_version");
        cl.status       = str(c, "display_status");
        if (cl.status.empty())
            cl.status = str(c, "status");
        cl.online        = flag(c, "is_online", false);
        cl.printer_count = std::max(1, num(c, "printer_count", 1));
        if (auto it = c.find("host_printer"); it != c.end() && it->is_object())
            cl.host_printer = str(*it, "uuid");
        return cl;
    });
}

bool parse_cluster_status(const std::string& body, ClusterStatus& out)
{
    out = ClusterStatus();
    const json j = json::parse(body, nullptr, false);
    if (j.is_discarded())
        return false;
    const json& data = unwrap(j);
    if (!data.is_object())
        return false;
    if (auto it = data.find("printers"); it != data.end() && it->is_array())
        for (const json& p : *it)
            if (p.is_object())
                out.printers.push_back(parse_printer(p));
    if (auto it = data.find("print_jobs"); it != data.end() && it->is_array())
        for (const json& p : *it)
            if (p.is_object())
                out.jobs.push_back(parse_job(p));
    return true;
}

std::string parse_cloud_error(const std::string& body)
{
    const json j = json::parse(body, nullptr, false);
    if (!j.is_object())
        return {};
    if (auto it = j.find("errors"); it != j.end() && it->is_array() && !it->empty()) {
        const json& e = it->front();
        std::string title = str(e, "title"), detail = str(e, "detail");
        if (!title.empty() && !detail.empty() && title != detail)
            return title + ": " + detail;
        return !detail.empty() ? detail : title;
    }
    return str(j, "message");
}

// --- LanClient ----------------------------------------------------------------------------------

LanClient::LanClient(std::string host) : m_host(strip_scheme(std::move(host))), m_base("http://" + m_host) {}

std::string LanClient::camera_stream_url() const { return "http://" + host_only(m_host) + ":8080/?action=stream"; }

std::string LanClient::camera_snapshot_url() const { return "http://" + host_only(m_host) + ":8080/?action=snapshot"; }

std::string LanClient::web_ui_url() const { return m_base + "/print_jobs"; }

int LanClient::system(SystemInfo& out, std::string& error) const
{
    Http        http = Http::get(m_base + "/api/v1/system");
    std::string reply;
    http.timeout_connect(5).timeout_max(10);
    const int code = perform(http, reply, error);
    if (code != CODE_OK)
        return code;
    if (!parse_system(reply, out)) {
        error = _u8L("The printer did not answer like an UltiMaker printer.");
        return CODE_PARSE;
    }
    return CODE_OK;
}

int LanClient::printers(std::vector<Printer>& out, std::string& error) const
{
    Http        http = Http::get(m_base + "/cluster-api/v1/printers");
    std::string reply;
    http.timeout_connect(5).timeout_max(10);
    const int code = perform(http, reply, error);
    if (code != CODE_OK)
        return code;
    return parse_printers(reply, out) ? CODE_OK : CODE_PARSE;
}

int LanClient::jobs(std::vector<Job>& out, std::string& error) const
{
    Http        http = Http::get(m_base + "/cluster-api/v1/print_jobs");
    std::string reply;
    http.timeout_connect(5).timeout_max(10);
    const int code = perform(http, reply, error);
    if (code != CODE_OK)
        return code;
    return parse_jobs(reply, out) ? CODE_OK : CODE_PARSE;
}

int LanClient::upload(const std::string& path, const std::string& file_name, const std::string& owner, const std::string& require_printer,
                      const ProgressFn& progress, const CancelledFn& cancelled, std::string& error) const
{
    if (!fs::exists(path)) {
        error = "Missing file " + path;
        return CODE_FILE;
    }
    Http http = Http::post(m_base + "/cluster-api/v1/print_jobs/");
    http.form_add("owner", owner.empty() ? std::string("Unified Slicer") : owner);
    if (!require_printer.empty())
        http.form_add("require_printer_name", require_printer);
    http.form_add_file("file", fs::path(path), file_name);
    http.timeout_connect(5);
    std::string reply;
    return perform(http, reply, error, progress, cancelled);
}

int LanClient::job_action(const std::string& job_uuid, const std::string& action, std::string& error) const
{
    // The printer's job API calls resuming "print".
    const std::string verb = action == "resume" ? "print" : action;
    Http              http = Http::put2(m_base + "/cluster-api/v1/print_jobs/" + job_uuid + "/action");
    http.header("Content-Type", "application/json").set_post_body(json{{"action", verb}}.dump());
    std::string reply;
    return perform(http, reply, error);
}

int LanClient::snapshot(std::string& jpeg, std::string& error) const
{
    Http http = Http::get(camera_snapshot_url());
    http.timeout_connect(5).timeout_max(10).size_limit(16 * 1024 * 1024);
    return perform(http, jpeg, error);
}

// --- Discovery ----------------------------------------------------------------------------------

std::vector<Discovered> discover_lan(unsigned timeout_s)
{
    struct State
    {
        std::mutex              mutex;
        std::condition_variable done_cv;
        bool                    done{false};
        std::vector<Discovered> found;
    };
    auto state = std::make_shared<State>();
    auto lookup = Bonjour("ultimaker")
                      .set_txt_keys({"name", "machine", "firmware_version", "type"})
                      .set_retries(2)
                      .set_timeout(std::max(1u, timeout_s / 2))
                      .on_reply([state](BonjourReply&& reply) {
                          auto txt = [&reply](const char* key) {
                              auto it = reply.txt_data.find(key);
                              return it == reply.txt_data.end() ? std::string() : it->second;
                          };
                          // Cura takes only devices of type "printer"; the field is missing on old firmware.
                          if (const std::string type = txt("type"); !type.empty() && type != "printer")
                              return;
                          Discovered d;
                          d.host     = reply.ip.to_string();
                          d.name     = txt("name").empty() ? reply.hostname : txt("name");
                          d.machine  = txt("machine");
                          d.firmware = txt("firmware_version");
                          std::lock_guard<std::mutex> lock(state->mutex);
                          for (const Discovered& seen : state->found)
                              if (seen.host == d.host)
                                  return;
                          state->found.push_back(std::move(d));
                      })
                      .on_complete([state] {
                          std::lock_guard<std::mutex> lock(state->mutex);
                          state->done = true;
                          state->done_cv.notify_all();
                      })
                      .lookup();
    std::unique_lock<std::mutex> lock(state->mutex);
    state->done_cv.wait_for(lock, std::chrono::seconds(timeout_s + 2), [&state] { return state->done; });
    return state->found;
}

// --- Session ------------------------------------------------------------------------------------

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

void SessionStore::set_file(const std::string& path)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    s_file    = path;
    s_loaded  = false;
    s_session = Session();
}

std::string api_root() { return "https://api.ultimaker.com"; }

std::string digital_factory_url() { return "https://digitalfactory.ultimaker.com/app/printers"; }

std::string api_token_page_url() { return "https://digitalfactory.ultimaker.com/app/settings/api-token"; }

// --- CloudClient --------------------------------------------------------------------------------

int CloudClient::request(const std::string& method, const std::string& path, const std::string& body, std::string& reply, std::string& error) const
{
    if (!m_session.valid())
        return CODE_NO_LOGIN;
    if (CloudServiceStatus::is_off("ultimaker")) {
        error = CloudServiceStatus::off_message("UltiMaker");
        return CODE_NETWORK;
    }
    const std::string url  = api_root() + path;
    Http              http = method == "PUT" ? Http::put2(url) : method == "POST" ? Http::post(url) : Http::get(url);
    // Http leaves certificate checks off by default; the token must only go to the real Digital Factory.
    http.tls_verify(true).header("Authorization", "Bearer " + m_session.token).header("Accept", "application/json").timeout_connect(10).timeout_max(30);
    if (method != "GET") {
        http.header("Content-Type", "application/json");
        http.set_post_body(body.empty() ? std::string("{}") : body);
    }
    return perform(http, reply, error);
}

int CloudClient::clusters(std::vector<Cluster>& out, std::string& error) const
{
    std::string reply;
    const int   code = request("GET", "/connect/v1/clusters", {}, reply, error);
    if (code != CODE_OK)
        return code;
    return parse_clusters(reply, out) ? CODE_OK : CODE_PARSE;
}

int CloudClient::cluster_status(const std::string& cluster_id, ClusterStatus& out, std::string& error) const
{
    std::string reply;
    const int   code = request("GET", "/connect/v1/clusters/" + cluster_id + "/status", {}, reply, error);
    if (code != CODE_OK)
        return code;
    return parse_cluster_status(reply, out) ? CODE_OK : CODE_PARSE;
}

int CloudClient::print(const std::string& cluster_id, const std::string& path, const std::string& job_name, const ProgressFn& progress,
                       const CancelledFn& cancelled, std::string& job_id, std::string& error) const
{
    boost::system::error_code ec;
    const auto                size = fs::file_size(path, ec);
    if (ec) {
        error = "Missing file " + path;
        return CODE_FILE;
    }
    const std::string type = content_type_for(job_name);
    std::string       reply;
    int code = request("PUT", "/cura/v1/jobs/upload", json{{"data", {{"job_name", job_name}, {"file_size", size}, {"content_type", type}}}}.dump(),
                       reply, error);
    if (code != CODE_OK)
        return code;
    const json  j          = json::parse(reply, nullptr, false);
    const json& data       = unwrap(j);
    job_id                 = str(data, "job_id");
    const std::string url  = str(data, "upload_url");
    const std::string sent = str(data, "content_type").empty() ? type : str(data, "content_type");
    if (job_id.empty() || url.empty()) {
        error = _u8L("Digital Factory did not hand out an upload address.");
        return CODE_PARSE;
    }

    // The upload address is signed storage: only the content type, never the token.
    Http put = Http::put(url);
    put.tls_verify(true).header("Content-Type", sent).set_put_body(fs::path(path)).timeout_connect(10);
    std::string ignored;
    code = perform(put, ignored, error, progress, cancelled);
    if (code != CODE_OK)
        return code;

    reply.clear();
    return request("POST", "/connect/v1/clusters/" + cluster_id + "/print/" + job_id, "{\"data\":{}}", reply, error);
}

int CloudClient::job_action(const std::string& cluster_id, const std::string& job_uuid, const std::string& action, std::string& error) const
{
    std::string reply;
    return request("POST", "/connect/v1/clusters/" + cluster_id + "/print_jobs/" + job_uuid + "/action/" + action, "{\"data\":{}}", reply, error);
}

int CloudClient::webcam_snapshot_url(const std::string& cluster_id, const std::string& printer_uuid, std::string& image_url, std::string& error) const
{
    std::string reply;
    int code = request("POST", "/connect/v1/clusters/" + cluster_id + "/printers/" + printer_uuid + "/action/get_webcam_snapshot",
                       "{\"data\":{}}", reply, error);
    if (code != CODE_OK)
        return code;
    json        j         = json::parse(reply, nullptr, false);
    std::string action_id = str(unwrap(j), "action_id");
    std::string status    = str(unwrap(j), "status");
    for (int i = 0; i < 20 && (status == "pending" || status == "sent"); ++i) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        reply.clear();
        code = request("GET", "/connect/v1/clusters/" + cluster_id + "/action_status/" + action_id, {}, reply, error);
        if (code != CODE_OK)
            return code;
        j      = json::parse(reply, nullptr, false);
        status = str(unwrap(j), "status");
    }
    if (status != "success") {
        error = status == "pending" || status == "sent" ? _u8L("The printer did not send a camera picture in time.") : _u8L("The printer could not take a camera picture.");
        return status == "pending" || status == "sent" ? CODE_TIMEOUT : CODE_PARSE;
    }
    const json& data = unwrap(j);
    if (auto d = data.find("status_details"); d != data.end() && d->is_object())
        if (auto v = d->find("value"); v != d->end() && v->is_object())
            image_url = str(*v, "image_url");
    if (image_url.empty()) {
        error = _u8L("The printer did not send a camera picture.");
        return CODE_PARSE;
    }
    return CODE_OK;
}

int CloudClient::download(const std::string& url, std::string& body, std::string& error)
{
    Http http = Http::get(url);
    http.tls_verify(true).timeout_connect(10).timeout_max(30).size_limit(16 * 1024 * 1024);
    return perform(http, body, error);
}

}} // namespace Slic3r::Ultimaker
