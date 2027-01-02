#include "MarkforgedEiger.hpp"
#include "SecretBox.hpp"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <boost/filesystem.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <wx/app.h>
#include <wx/string.h>
#include <wx/utils.h>

#include "CloudServiceStatus.hpp"
#include "Http.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"
#include "slic3r/GUI/I18N.hpp"

namespace fs = boost::filesystem;
using json   = nlohmann::json;

namespace Slic3r {

namespace {

constexpr const char* API_BASE      = "https://www.eiger.io/api/v3";
constexpr const char* EIGER_WEB     = "https://www.eiger.io/";
constexpr int         SLICE_TIMEOUT = 20 * 60;
constexpr int         BUILD_WAIT    = 60;

// Set when the saved secret key couldn't be opened, until the settings are saved again: the
// Accounts tab reads them every few seconds, and a locked keychain would prompt each time.
std::atomic<bool> secret_unreadable{false};

// The Accounts tab reads the settings several times every few seconds, and on Windows each read
// unseals the secret: the last read is kept while the file is unchanged and nothing was saved since.
struct SettingsCache
{
    std::mutex  mutex;
    uint64_t    saves{0}; // write_settings() calls, so a read that raced a save is not kept
    bool        valid{false};
    std::time_t mtime{0};
    uintmax_t   size{0};
    json        settings;
};
SettingsCache settings_cache;

void invalidate_settings_cache()
{
    std::lock_guard<std::mutex> lock(settings_cache.mutex);
    ++settings_cache.saves;
    settings_cache.valid = false;
}

std::string trim_quotes(std::string s)
{
    while (!s.empty() && (s.front() == '"' || s.front() == ' '))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == '"' || s.back() == ' '))
        s.pop_back();
    return s;
}

std::string to_hex(const std::string& data)
{
    static const char digits[] = "0123456789abcdef";
    std::string       out;
    out.reserve(data.size() * 2);
    for (unsigned char c : data) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::string from_hex(const std::string& hex)
{
    std::string out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        out += char(std::stoi(hex.substr(i, 2), nullptr, 16));
    return out;
}

json items_of(const json& res)
{
    if (res.is_array())
        return res;
    if (res.is_object() && res.contains("items") && res["items"].is_array())
        return res["items"];
    return json::array();
}

// Seconds since the epoch of an ISO-8601 UTC time such as "2026-11-08T17:20:31.123Z"; 0 when unparsable.
double iso_time(const std::string& text)
{
    std::tm tm{};
    std::istringstream in(text.substr(0, 19));
    in >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
    if (in.fail())
        return 0;
#ifdef _WIN32
    return double(_mkgmtime(&tm));
#else
    return double(timegm(&tm));
#endif
}

std::string user_agent() { return std::string(SLIC3R_APP_KEY) + "-Markforged/" + SLIC3R_VERSION; }

json perform(Http&& http)
{
    if (CloudServiceStatus::is_off("markforged"))
        throw std::runtime_error(CloudServiceStatus::off_message("Markforged"));
    std::string body, error;
    unsigned    status = 0;
    http.header("Accept", "application/json")
        .header("User-Agent", user_agent())
        .tls_verify(true)
        .on_complete([&](std::string b, unsigned s) {
            body   = std::move(b);
            status = s;
        })
        .on_error([&](std::string b, std::string err, unsigned s) {
            body   = std::move(b);
            error  = err;
            status = s;
        })
        .perform_sync();
    if (status == 401 || status == 403)
        throw EigerKeysRefused(_u8L("Eiger rejected the API keys. Check the access key and secret key."));
    if (!error.empty())
        throw std::runtime_error("Eiger API " + std::to_string(status) + ": " + (body.empty() ? error : body.substr(0, 300)));
    return body.empty() ? json() : json::parse(body, nullptr, false);
}

} // namespace

fs::path Eiger::settings_file()
{
    const fs::path file = fs::path(data_dir()) / "markforged" / "settings.json";
    // Earlier builds kept the file in the data folder of the Markforged agent plug-in, which is now
    // built in: bring it over once.
    static std::once_flag migrated;
    std::call_once(migrated, [&file] {
        const fs::path old = fs::path(data_dir()) / "orca_plugins" / "markforged_eiger" / "markforged_eiger_data" / "settings.json";
        boost::system::error_code ec;
        if (!fs::exists(file, ec) && fs::exists(old, ec)) {
            fs::create_directories(file.parent_path(), ec);
            fs::copy_file(old, file, ec);
            // The copy keeps the old file's mode, and it may hold the secret key in plain text.
            if (!ec)
                fs::permissions(file, fs::owner_read | fs::owner_write, ec);
            if (ec)
                BOOST_LOG_TRIVIAL(warning) << "Markforged: could not move the saved settings: " << ec.message();
        }
    });
    return file;
}

// The settings as on disk, the secret unsealed.
static json read_settings_from_file()
{
    boost::nowide::ifstream in(Eiger::settings_file().string());
    if (!in)
        return json::object();
    std::stringstream ss;
    ss << in.rdbuf();
    json j = json::parse(ss.str(), nullptr, false);
    if (!j.is_object())
        return json::object();
    // A plain "secret_key" (typed in by hand, or saved outside Windows) is read as it is.
    if (secret_unreadable && j.contains("secret_key_protected"))
        j.erase("secret_key_protected");
    if (j.contains("secret_key_protected") && j["secret_key_protected"].is_string()) {
        try {
            j["secret_key"] = SecretBox::open(from_hex(j["secret_key_protected"].get<std::string>()), "markforged");
            j.erase("secret_key_protected");
#ifndef _WIN32
            // Sealed by an earlier build with the keychain key; the file is owner-only here, see write_settings.
            Eiger::write_settings(j);
#endif
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "Markforged: saved secret key unreadable: " << e.what();
            j.erase("secret_key_protected");
            secret_unreadable = true;
        }
    }
    return j;
}

json Eiger::read_settings()
{
    const fs::path            file = settings_file();
    boost::system::error_code ec;
    const std::time_t         mtime = fs::last_write_time(file, ec);
    const uintmax_t           size  = ec ? 0 : fs::file_size(file, ec);
    uint64_t                  saves = 0;
    {
        std::lock_guard<std::mutex> lock(settings_cache.mutex);
        if (!ec && settings_cache.valid && settings_cache.mtime == mtime && settings_cache.size == size)
            return settings_cache.settings;
        saves = settings_cache.saves;
    }
    // Read without the lock: reading may save the file again (see read_settings_from_file).
    json j = read_settings_from_file();
    std::lock_guard<std::mutex> lock(settings_cache.mutex);
    // The file time has 1 s resolution: a file written in the last 2 s may still change in the same
    // second without changing its time or size, so it is not kept until it is older.
    if (!ec && settings_cache.saves == saves && std::time(nullptr) - mtime >= 2) {
        settings_cache.valid    = true;
        settings_cache.mtime    = mtime;
        settings_cache.size     = size;
        settings_cache.settings = j;
    }
    return j;
}

bool Eiger::write_settings(json settings)
{
    invalidate_settings_cache();
    // And again once written, so a read that raced this save and cached the old file is dropped.
    struct InvalidateAfter { ~InvalidateAfter() { invalidate_settings_cache(); } } invalidate_after;
    try {
#ifdef _WIN32
        // DPAPI, for the current Windows user.
        if (settings.contains("secret_key") && settings["secret_key"].is_string()) {
            settings["secret_key_protected"] = to_hex(SecretBox::seal(settings["secret_key"].get<std::string>(), "markforged"));
            settings.erase("secret_key");
        }
#endif
        // Elsewhere the secret stays plain in the owner-only file, so reading it never prompts for the
        // keychain (the Accounts tab reads it every few seconds).
        fs::create_directories(settings_file().parent_path());
        SecretBox::write_private_file(settings_file().string(), settings.dump(2));
        secret_unreadable = false;
        return true;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Markforged settings not saved: " << e.what();
        return false;
    }
}

EigerKeys Eiger::keys_for(const DynamicPrintConfig* cfg)
{
    EigerKeys k;
    if (cfg != nullptr) {
        auto str = [&](const char* key) { return cfg->has(key) ? trim_quotes(cfg->opt_string(key)) : std::string(); };
        k.access = str("printhost_user");
        k.secret = str("printhost_password");
        if (!k.empty())
            return k;
        const std::string key   = str("printhost_apikey");
        const auto        colon = key.find(':');
        if (colon != std::string::npos) {
            k.access = trim_quotes(key.substr(0, colon));
            k.secret = trim_quotes(key.substr(colon + 1));
            if (!k.empty())
                return k;
        }
    }
    const json s = read_settings();
    k.access     = s.value("access_key", "");
    k.secret     = s.value("secret_key", "");
    return k;
}

void Eiger::save_keys(const EigerKeys& keys)
{
    json s          = read_settings(); // keep the agent's other settings
    s["access_key"] = keys.access;
    s["secret_key"] = keys.secret;
    write_settings(std::move(s));
}

bool Eiger::has_keys()
{
    boost::nowide::ifstream in(settings_file().string());
    if (!in)
        return false;
    std::stringstream ss;
    ss << in.rdbuf();
    const json j       = json::parse(ss.str(), nullptr, false);
    auto       present = [&j](const char* key) { return j.contains(key) && j[key].is_string() && !j[key].get<std::string>().empty(); };
    return j.is_object() && present("access_key") && (present("secret_key") || present("secret_key_protected"));
}

std::string Eiger::saved_settings_preset() { return read_settings().value("settings_preset", ""); }

json Eiger::get(const std::string& path_and_query)
{
    return perform(std::move(Http::get(std::string(API_BASE) + path_and_query).auth_basic(m_keys.access, m_keys.secret)));
}

void Eiger::post(const std::string& path, const json& body)
{
    Http http = Http::post(std::string(API_BASE) + path);
    http.auth_basic(m_keys.access, m_keys.secret).header("Content-Type", "application/json").set_post_body(body.dump());
    perform(std::move(http));
}

static std::mutex            s_refused_mutex;
static std::set<std::string> s_refused_keys; // access keys; guarded by s_refused_mutex

bool Eiger::keys_refused(const std::string& access_key)
{
    std::lock_guard<std::mutex> lock(s_refused_mutex);
    return s_refused_keys.count(access_key) != 0;
}

std::vector<json> Eiger::devices()
{
    std::vector<json> out;
    for (int page = 1;; ++page) {
        json res;
        try {
            res = get("/devices?page%5Bnumber%5D=" + std::to_string(page) + "&page%5Bsize%5D=100");
        } catch (const EigerKeysRefused&) {
            std::lock_guard<std::mutex> lock(s_refused_mutex);
            s_refused_keys.insert(m_keys.access);
            throw;
        }
        {
            std::lock_guard<std::mutex> lock(s_refused_mutex);
            s_refused_keys.erase(m_keys.access);
        }
        for (const json& d : items_of(res))
            out.push_back(d);
        if (!(res.is_object() && res.value("has_more_items", false)) || page > 50)
            return out;
    }
}

json Eiger::device(const std::string& id) { return get("/devices/" + Http::url_encode(id)); }

std::vector<std::pair<std::string, std::string>> Eiger::settings_presets()
{
    std::vector<std::pair<std::string, std::string>> out;
    for (const json& p : items_of(get("/parts/settings_presets"))) {
        const std::string id = p.contains("id") && p["id"].is_string() ? p["id"].get<std::string>() : p.value("id", json()).dump();
        out.emplace_back(id, p.value("title", id));
    }
    return out;
}

json Eiger::upload_stl(const fs::path& stl, const std::string& title, const std::string& preset_id)
{
    Http http = Http::post(std::string(API_BASE) + "/parts/upload_stl");
    http.auth_basic(m_keys.access, m_keys.secret).timeout_max(300).form_add("title", title);
    if (!preset_id.empty())
        http.form_add("settingsPresetId", preset_id);
    http.form_add_file("stlFile", stl, title + ".stl");
    return perform(std::move(http));
}

std::string Eiger::slice_status(const std::string& id)
{
    const json j = get("/parts/slice_status/" + Http::url_encode(id));
    return j.is_object() ? j.value("status", "") : std::string();
}

std::vector<json> Eiger::builds_titled(const std::string& title)
{
    const json        res = get("/builds?filter%5Btitle%5D%5Beq%5D=" + Http::url_encode(title) +
                         "&sort%5Bby%5D=created_at&sort%5Border%5D=desc&page%5Bsize%5D=20");
    std::vector<json> out;
    for (const json& b : items_of(res))
        out.push_back(b);
    return out;
}

// ---------------------------------------------------------------------------------------------

bool MarkforgedEigerHost::test(wxString& msg) const
{
    try {
        Eiger(m_keys).devices();
        return true;
    } catch (const std::exception& e) {
        msg = wxString::FromUTF8(e.what());
        return false;
    }
}

wxString MarkforgedEigerHost::get_test_ok_msg() const { return _L("Connected to Eiger."); }

wxString MarkforgedEigerHost::get_test_failed_msg(wxString& msg) const
{
    return wxString::Format("%s: %s", _L("Could not connect to Eiger"), msg);
}

bool MarkforgedEigerHost::upload(PrintHostUpload u, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const
{
    const std::string dummy;
    auto step = [&](int pct, const std::string& status) {
        if (!status.empty() && info_fn)
            info_fn(L"set_status", wxString::FromUTF8(status));
        bool cancel = false;
        if (progress_fn)
            progress_fn(Http::Progress(0, 0, 100, size_t(pct), dummy), cancel);
        return !cancel;
    };
    // The STL is a temporary file made for this upload: remove it however the upload ends.
    struct RemoveOnExit
    {
        fs::path path;
        ~RemoveOnExit()
        {
            boost::system::error_code ec;
            fs::remove(path, ec);
        }
    } remove_stl{u.source_path};
    try {
        Eiger(m_keys).run_job(u.source_path, u.extended("eiger_title", u.upload_path.stem().string()), u.extended("eiger_device"),
                              u.extended("eiger_action", "now"), u.extended("eiger_preset"), step);
        step(100, std::string());
        return true;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Eiger: " << e.what();
        if (error_fn)
            error_fn(wxString::FromUTF8(e.what()));
        return false;
    }
}

std::string Eiger::run_job(const fs::path&                                       stl,
                           const std::string&                                    title,
                           const std::string&                                    device,
                           const std::string&                                    action,
                           const std::string&                                    preset,
                           const std::function<bool(int, const std::string&)>&  step)
{
    auto report = [&](int pct, const std::string& status) {
        if (step && !step(pct, status))
            throw std::runtime_error(_u8L("Cancelled"));
    };
    report(10, _u8L("Uploading to Eiger…"));
    const double started = double(std::time(nullptr));
    const json   up      = upload_stl(stl, title, preset);
    std::string  job     = up.is_object() && up.contains("slice_job_id") ? up["slice_job_id"].is_string() ? up["slice_job_id"].get<std::string>() :
                                                                                                           up["slice_job_id"].dump() :
                                                                     std::string();
    const json part_id = up.is_object() && up.contains("id") ? up["id"] : json();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(SLICE_TIMEOUT);
    while (!job.empty()) {
        std::string st = slice_status(job);
        for (char& c : st)
            c = char(toupper(c));
        if (st == "COMPLETED")
            break;
        if (st == "ERROR" || st == "CANCELED")
            throw std::runtime_error(_u8L("Eiger could not slice the part."));
        if (std::chrono::steady_clock::now() > deadline)
            throw std::runtime_error(_u8L("Eiger is still slicing after 20 minutes."));
        report(40, _u8L("Eiger is slicing…"));
        std::this_thread::sleep_for(std::chrono::seconds(3));
    }
    if (action == "slice")
        return _u8L("Sliced in Eiger; the part is in your Eiger library.");

    // The API cannot create a build: use the one Eiger made for this part, if it made one.
    report(80, _u8L("Looking for the Eiger build…"));
    std::string build_id;
    const auto  wait_until = std::chrono::steady_clock::now() + std::chrono::seconds(BUILD_WAIT);
    while (build_id.empty() && std::chrono::steady_clock::now() < wait_until) {
        for (const json& b : builds_titled(title)) {
            const double created = iso_time(b.value("created_at", ""));
            if (!b.value("sliced", false) || created <= 0 || created < started - 120)
                continue;
            // Two uploads with the same title can race: when the build lists its parts, it
            // must hold the part this upload made.
            if (!part_id.is_null() && b.contains("parts") && b["parts"].is_array()) {
                const json& parts = b["parts"];
                const bool  ours  = std::any_of(parts.begin(), parts.end(), [&part_id](const json& p) {
                    return p == part_id || (p.is_object() && p.contains("id") && p["id"] == part_id);
                });
                if (!ours)
                    continue;
            }
            build_id = b["id"].is_string() ? b["id"].get<std::string>() : b["id"].dump();
            break;
        }
        if (build_id.empty()) {
            report(80, std::string());
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    }
    if (build_id.empty()) {
        // This runs on a worker thread; wx may only open the browser from the UI thread.
        if (wxTheApp != nullptr)
            wxTheApp->CallAfter([] { wxLaunchDefaultBrowser(EIGER_WEB); });
        throw std::runtime_error(_u8L("Eiger sliced the part but made no build for it. Add the part to a build in Eiger to print it."));
    }

    report(90, _u8L("Sending the build to the printer…"));
    if (action == "backlog") {
        post("/backlog/" + Http::url_encode(build_id), json::object());
        return _u8L("Sent to the Eiger backlog.");
    }
    const std::string state = action == "now" ? this->device(device).value("state", "") : std::string();
    if (action == "now" && state == "Ready") {
        post("/devices/" + Http::url_encode(device), {{"build", build_id}});
        return _u8L("Print started");
    }
    // queue, or the printer is busy
    post("/devices/" + Http::url_encode(device) + "/queue", {{"build", build_id}});
    return _u8L("Added to the printer's queue.");
}

} // namespace Slic3r
