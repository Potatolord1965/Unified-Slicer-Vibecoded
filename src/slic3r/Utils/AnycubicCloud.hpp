#pragma once
// Client for Anycubic Cloud (the "Anycubic" phone app and the cloud-universe.anycubic.com website),
// which is the only way to send a print to Anycubic's Wi-Fi resin printers: they have no protocol on
// the local network. Anycubic publishes no API; the calls follow what the website does, as documented
// by the GPL-licensed hass-anycubic_cloud project.
// API calls and signing follow hass-anycubic_cloud (github.com/WaresWichall/hass-anycubic_cloud):
// Copyright (c) WaresWichall and contributors, GPL-3.0.
//
// Base https://cloud-universe.anycubic.com/p/p/workbench/api. Every call carries signed headers
// (auth_headers()) and, once signed in, the user token as "XX-Token". Replies are
// {"code": 1, "msg": "...", "data": ...}; data is null when the call failed.
//
//   GET  /user/profile/userInfo                  the signed-in user (id, user_email, user_nickname)
//   POST /v3/public/loginWithAccessToken         {"device_type": "pcf", "access_token"} -> data.token
//                                                (exchanges an Anycubic Slicer Next sign-in for a user token)
//   GET  /work/printer/getPrinters               the account's printers
//   GET  /work/project/getProjects?print_status=1&page=1&limit=..  jobs running now
//   POST /v2/cloud_storage/lockStorageSpace      {"name", "size", "is_temp_file": 1} -> data.id, data.preSignUrl
//   PUT  <preSignUrl>                            the file itself (signed storage: no token)
//   POST /v2/profile/newUploadFile               {"user_lock_space_id"} -> data.id, the cloud file id
//   POST /v2/cloud_storage/unlockStorageSpace    {"id", "is_delete_cos"}
//   POST /work/operation/sendOrder               {"order_id", "printer_id", "project_id", "data"}
//                                                order 1 starts a print of a cloud file, 2 pauses, 3 resumes,
//                                                4 stops the project
//
// Signing in: the website keeps the user token in localStorage["XX-Token"], so the sign-in window
// reads it from there once the user has signed in on the real site. Anycubic Slicer Next on Windows
// keeps a longer-lived access token, which loginWithAccessToken trades for a user token. Up to 1.4.0 it
// is in its config file; later versions encrypt it there but still write it to their debug log. That that sign-in uses the slicer's header values (AuthMode::Slicer).
//
// Parsing is kept in free functions so it can be unit tested; Client wraps them with HTTP.

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r { namespace Anycubic {

constexpr int CODE_OK           = 0;
constexpr int CODE_UNAUTHORIZED = 401;
constexpr int CODE_NETWORK      = -1;
constexpr int CODE_PARSE        = -2;
constexpr int CODE_CANCELLED    = -3;
constexpr int CODE_NO_LOGIN     = -4;
constexpr int CODE_FILE         = -5;
constexpr int CODE_REFUSED      = -6; // the cloud answered, without data (its message is the error)

// What sendOrder's order_id means.
enum class Order : int { StartPrint = 1, Pause = 2, Resume = 3, Stop = 4 };

using ProgressFn  = std::function<void(int percent)>;
using CancelledFn = std::function<bool()>;

// Which Anycubic client the headers present: the website, or Anycubic Slicer Next (whose access
// token only works with its own values).
enum class AuthMode { Web, Slicer };

struct Session
{
    std::string token;        // user token ("XX-Token")
    AuthMode    mode{AuthMode::Web};
    std::string access_token; // Slicer mode: the Slicer Next access token, traded for a new user token when it expires
    std::string user_id;
    std::string email;
    std::string nickname;

    bool           valid() const { return !token.empty(); }
    // E-mail, else nickname, else the user id.
    std::string    label() const;
    nlohmann::json to_json() const;
    static Session from_json(const nlohmann::json& j);
};

struct Printer
{
    std::string id;
    std::string name;
    std::string model;        // "Photon Mono M7 Pro"
    std::string type;         // "LCD" for resin printers, "FDM" otherwise, as the cloud reports it
    int         machine_type{0};
    bool        online{false};
    bool        busy{false};  // printing (or otherwise occupied)
    std::string reason;       // the cloud's own words for the state, when it gives some

    bool resin() const;
};

// A job a printer is running.
struct Project
{
    std::string id;
    std::string printer_id;
    std::string name;
    int         progress{-1};   // 0..100
    int         print_status{0}; // 1 printing, 2 done, 3 cancelled, 4 downloading, 5 checking, 6 preheating, 7 slicing
    bool        paused{false};
    int         remain_minutes{-1};
};

// --- Signing (unit tested) ----------------------------------------------------------------------

// The signature Anycubic checks: md5 of app id + timestamp + version + secret + nonce + app id, in hex.
std::string signature(const std::string& app_id, const std::string& timestamp_ms, const std::string& version, const std::string& secret,
                      const std::string& nonce);
// The signed headers of one call, without the user token.
std::map<std::string, std::string> auth_headers(AuthMode mode, long long timestamp_ms, const std::string& nonce);

// --- Parsing (unit tested) ----------------------------------------------------------------------

// The "data" of a reply; null when the call failed, with the cloud's message in `message`.
nlohmann::json reply_data(const std::string& body, std::string& message);
bool           parse_user(const std::string& body, Session& session);
bool           parse_printers(const std::string& body, std::vector<Printer>& out);
bool           parse_projects(const std::string& body, std::vector<Project>& out);
// The "data" of a sendOrder that starts a print of a cloud file, as the website sends it.
nlohmann::json start_print_data(const std::string& file_id, bool delete_after);
// The body of a sendOrder.
nlohmann::json order_body(Order order, const std::string& printer_id, const std::string& project_id, const nlohmann::json& data);
// The Slicer Next access token in the text of its config file (any "access_token" in the JSON); empty if none.
std::string    find_access_token(const std::string& config_text);
// The last access token (a JWT) written in a Slicer Next debug log, "accessToken = eyJ..." or "id_token=eyJ...".
std::string    find_log_access_token(const std::string& log_text);
// The access token in a Slicer Next settings folder: its config file, else its newest logs; empty if none.
std::string    slicer_next_access_token(const std::string& dir);
// The settings folder of Anycubic Slicer Next on this computer; empty where it has none.
std::string    slicer_next_dir();

// --- Sign-in ------------------------------------------------------------------------------------

std::string website_url(); // where users sign in: https://cloud-universe.anycubic.com/file
// Whether a URL is a page of the Anycubic Cloud website (https only), the one page a token is read from.
bool        is_website_page(const std::string& url);

// The active account's sign-in, kept encrypted in <data_dir>/anycubic_cloud.json between runs.
class SessionStore
{
public:
    static Session get();
    static void    set(const Session& session);
    static void    clear();
    // Saves a session whose user token a Client renewed, unless another account is active now.
    static void    keep_renewed(const Session& session);
    // Defaults to <data_dir>/anycubic_cloud.json; tests point it elsewhere.
    static void    set_file(const std::string& path);
};

// --- Client -------------------------------------------------------------------------------------

// One account's calls. Blocking; use it off the GUI thread. A Slicer-mode session whose user token
// expired gets a new one from its access token once; session() then holds it, for the caller to save.
class Client
{
public:
    explicit Client(Session session) : m_session(std::move(session)) {}

    const Session& session() const { return m_session; }

    // Slicer mode: trades the access token for a user token.
    int sign_in_with_access_token(std::string& error);
    // Checks the token and fills in the user's id, e-mail and nickname.
    int user_info(std::string& error);
    int printers(std::vector<Printer>& out, std::string& error);
    int printing_projects(std::vector<Project>& out, std::string& error);
    // Uploads a print file as a temporary cloud file (not kept in the user's cloud storage).
    int upload_temp(const std::string& path, const std::string& file_name, const ProgressFn& progress, const CancelledFn& cancelled,
                    std::string& file_id, std::string& error);
    // Starts printing an uploaded file on a printer; the cloud deletes a temporary file afterwards.
    int start_print(const std::string& printer_id, const std::string& file_id, std::string& error);
    // Pauses, resumes or stops a running job.
    int control(Order order, const std::string& printer_id, const std::string& project_id, std::string& error);

private:
    // One call to the API. data gets the reply's "data"; CODE_REFUSED when it is null.
    int call(const std::string& method, const std::string& path, const nlohmann::json& body, nlohmann::json& data, std::string& error,
             bool with_token = true);
    // call(), and once more after renewing an expired Slicer-mode token.
    int call_renewing(const std::string& method, const std::string& path, const nlohmann::json& body, nlohmann::json& data,
                      std::string& error);

    Session m_session;
    bool    m_renewed{false}; // a refused call after one renewal isn't an expired token
};

}} // namespace Slic3r::Anycubic
