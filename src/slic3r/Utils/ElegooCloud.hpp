#pragma once

// Native client for the Elegoo cloud (the "cloud" printers of an Elegoo account, e.g. Centauri Carbon 2).
//
// The protocol follows Elegoo's open-source elegoo-link SDK:
//   * REST on matrix.elegoo.com with a Bearer token (account, device list, object storage slot);
//   * the sliced file is PUT to object storage, then the printer is told over Agora RTM 2.x
//     (user-channel messages to "<agoraUserId><serial>") to download it (1057, progress 6006)
//     and to start the print (1020). Canvas (multi-material) status is method 2005.
//
// Agora RTM is a proprietary runtime. It is never bundled: it is loaded at run time from an
// ElegooSlicer install or downloaded from the elegoo-link repository, like the Bambu network plugin.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

#include "PrintHost.hpp"

namespace Slic3r {

class ElegooCloudError : public std::runtime_error
{
public:
    explicit ElegooCloudError(const std::string& what, int api_code = 0) : std::runtime_error(what), api_code(api_code) {}
    int api_code; // the API's own "code" when it answered with one, else 0 (network or parse failure)
};

// The cloud no longer accepts the saved sign-in (expired, revoked, or replaced by a newer login).
class ElegooAuthError : public ElegooCloudError
{
public:
    explicit ElegooAuthError(const std::string& what) : ElegooCloudError(what) {}
};

struct ElegooCloudAccount
{
    std::string region{"global"}; // "global" or "CN"
    std::string access_token;
    std::string refresh_token;
    int64_t     access_expire_ms{0};
    std::string user_id;
    std::string nickname;
    std::string email;
    std::string avatar;
};

struct ElegooCloudPrinter
{
    std::string serial;
    std::string model; // Elegoo product code, e.g. "CC2"
    std::string name;
    int         state{-1}; // machine_status.status from the cloud report: 1 idle, 2 printing, -1 unknown
};

// What a printer last reported to the cloud, which keeps it after the printer went offline.
struct ElegooPrinterReport
{
    int state{-1};    // machine_status.status: 1 idle, 2 printing, -1 unknown
    int progress{-1}; // percent of the running job, -1 without one
};

struct ElegooCanvasTray
{
    int         canvas_id{0};
    int         tray_id{0};
    std::string filament_type;
    std::string filament_name;
    std::string brand;
    std::string color; // "#RRGGBB"
    int         status{0}; // 0 empty, 1 loaded, 2 unknown, 3 loaded (RFID)
    bool        loaded() const { return status == 1 || status == 3; }
};

struct ElegooCanvasInfo
{
    bool                          connected{false};
    bool                          auto_refill{false};
    std::vector<ElegooCanvasTray> trays;
};

struct ElegooSlotMapEntry
{
    int t{0};         // project filament index
    int canvas_id{0};
    int tray_id{0};
};

struct ElegooPrintOptions
{
    bool                            start_print{true};
    bool                            bed_leveling{true};
    bool                            timelapse{false};
    bool                            auto_refill{false};
    bool                            set_auto_refill{false}; // send method 2004 before printing
    char                            plate_side{'A'};        // "print_layout": A = textured PEI, B = smooth PTE
    std::vector<ElegooSlotMapEntry> slot_map;
};

// Live printer status (method 1002), as the printer reports it.
struct ElegooPrinterStatus
{
    std::string state{"UNKNOWN"}; // IDLE, PREPARE, RUNNING, PAUSE, FINISH, FAILED, UNKNOWN
    int         progress{0};   // percent
    int         remaining_s{0};
    int         layer{0};
    int         total_layers{0};
    std::string filename;
    double      nozzle{0}, nozzle_target{0};
    double      bed{0}, bed_target{0};
    double      chamber{-1}; // -1: no sensor
    int         fan_percent{-1};
    bool        has_light{false};
    bool        light_on{false};
};

enum class ElegooCommand { Pause, Resume, Stop };

// Reports progress 0..100 and a status line; returns true to cancel.
using ElegooProgressFn = std::function<bool(int percent, const std::string& status)>;

class ElegooCloud
{
public:
    static ElegooCloud& instance();
    // A client for a saved account other than the signed-in one (several Elegoo accounts): it
    // neither reads nor writes the saved sign-in, so read refreshed tokens back with account().
    // Only for the REST calls (printers, state, Canvas); printing and live status go through instance().
    static std::unique_ptr<ElegooCloud> for_account(const ElegooCloudAccount& account);
    // A saved account as JSON and back (CloudAccountSet keeps them so), and the key that tells
    // accounts apart: the user id, or the e-mail of a sign-in saved without one.
    static nlohmann::json     account_to_json(const ElegooCloudAccount& account);
    static ElegooCloudAccount account_from_json(const nlohmann::json& j);
    static std::string        account_key(const ElegooCloudAccount& account);

    // Called (on any thread) when the cloud ends a sign-in of this client on its own: `renewed` is null
    // when it refused to renew `before`, which is then signed out. Else it holds the tokens that
    // replaced `before`'s after another account was signed in, which only the listener can still save.
    using SignInChangedFn = std::function<void(const ElegooCloudAccount& before, const ElegooCloudAccount* renewed)>;
    void set_sign_in_listener(SignInChangedFn fn);

    // Replaces the HTTPS calls of the REST API in tests: fills `reply` and returns the HTTP status (0: no
    // connection). Null goes back to the network.
    using Transport = std::function<unsigned(const std::string& method, const std::string& path, const std::string& token,
                                             const nlohmann::json* body, std::string& reply)>;
    static void set_transport(Transport transport);

    bool               signed_in() const;
    ElegooCloudAccount account() const;
    std::string        account_label() const;
    void               set_account(const ElegooCloudAccount& account);
    void               sign_out();
    std::string        region() const;
    void               set_region(const std::string& region);

    // Login page of the Elegoo account site; it reports the tokens back over the WebView bridge.
    std::string        login_url(bool dark, const std::string& device_id) const;
    static std::string login_user_agent(bool dark);
    // Whether `url` is an https page of Elegoo's own sites (nexprint, elegoo): the only pages the
    // sign-in and online-models protocols are served to.
    static bool        is_elegoo_page(const std::string& url);
    // Fills the account from the tokens a login page reported ("report.userInfo" params), and
    // checks them with the cloud (blocking).
    bool accept_login_report(const nlohmann::json& params, std::string& error);

#ifdef _WIN32
    // Copies the sign-in ElegooSlicer saved (%APPDATA%\ElegooSlicer\user\user_info, DPAPI).
    bool import_from_elegooslicer(std::string& error);
#endif

    // All throw ElegooCloudError. Blocking: call them off the UI thread.
    // Asks the cloud whether it still accepts the sign-in: an expired access token is renewed, and a
    // sign-in that can't be is signed out.
    void                            check_sign_in();
    std::vector<ElegooCloudPrinter> printers();
    ElegooPrinterReport             printer_report(const std::string& serial);
    // The reply data of the report-data list: {"machine_status": [{"reportLinkKey", "reportValue"}, ...], ...}
    static ElegooPrinterReport      parse_report(const nlohmann::json& data);
    // Whether the printer is connected to the Elegoo cloud now: 1 online, 0 offline, -1 unknown.
    int                             printer_online(const std::string& serial);
    ElegooCanvasInfo                canvas_info(const std::string& serial);
    // Over the account's messaging session, which stays open between calls for the same printer.
    ElegooPrinterStatus             live_status(const std::string& serial);
    void                            command(const std::string& serial, ElegooCommand cmd);
    // Ends instance()'s messaging session kept for live_status(), on a worker thread because logging
    // out blocks. Only a session opened before the call is closed: one opened since, for another
    // account or another printer page, stays open.
    static void                     close_live_session_later();

    // For ElegooSlicer's cloud printer page, which talks to the printer itself through the app.
    // Every message the printer sends on the kept session goes to the listener (worker thread).
    using RawMessageFn = std::function<void(const std::string& serial, const std::string& message)>;
    void           set_raw_listener(RawMessageFn fn);
    // Publishes a message to the printer as is (opens the kept session if needed), no wait.
    void           send_raw(const std::string& serial, const std::string& message);
    // The 1002 status result as the printer reports it.
    nlohmann::json live_status_raw(const std::string& serial);
    // Video call token for the camera: {rtcToken, userId, rtcTokenExpireTime}.
    nlohmann::json rtc_token();
    // Authenticated REST calls on the device API; return the reply's "data".
    nlohmann::json api_get(const std::string& path_and_query);
    nlohmann::json api_delete(const std::string& path_and_query);
    // Signed download address of a stored object (thumbnails); empty when unavailable.
    std::string    object_url(const std::string& object_name);
    void send(const boost::filesystem::path& file, const std::string& display_name, const std::string& serial,
              const ElegooPrintOptions& options, const ElegooProgressFn& progress);

    static std::string user_agent();
    static boost::filesystem::path data_folder();

    ~ElegooCloud();

private:
    ElegooCloud();
    explicit ElegooCloud(const ElegooCloudAccount& account);
    struct LiveSession;
    // Takes m_rtm_mutex for a live call; throws when a print send keeps it longer than a few seconds.
    std::unique_lock<std::timed_mutex> live_lock();
    // Request over the kept session; opens it, or reopens it once after a failure. Needs m_rtm_mutex held.
    nlohmann::json live_request(const std::string& serial, int method, const nlohmann::json& params, int timeout_s = 10);
    std::string    api_base() const;
    nlohmann::json request(const std::string& method, const std::string& path, const nlohmann::json* body, bool auth);
    nlohmann::json call(const std::string& method, const std::string& path, const nlohmann::json* body = nullptr);
    void           ensure_token();
    // Renews the sign-in, unless `rejected` (the access token that no longer works) was replaced meanwhile.
    void           refresh(const std::string& rejected);
    // Another running copy of the app shares the saved sign-in and may have renewed it, which retires
    // the tokens this one holds: takes over the saved ones. `newer`: only when they expire later.
    bool           adopt_saved(const ElegooCloudAccount& current, bool newer);
    // The cloud refused `account`: signs out, unless another sign-in replaced it meanwhile.
    void           refused(const ElegooCloudAccount& account);
    // Checks the sign-in and fills in the nickname and email from the account profile.
    void           load_profile();
    static ElegooCloudAccount read_saved();
    void           save() const;
    std::string    upload_to_storage(const std::string& server_name, const boost::filesystem::path& file,
                                     const std::string& md5_base64, const ElegooProgressFn& progress);
    nlohmann::json file_detail(const std::string& serial, const std::string& filename);

    mutable std::recursive_mutex m_mutex;
    // Serializes token refreshes; m_mutex is never held across a network call.
    std::mutex m_refresh_mutex;
    ElegooCloudAccount           m_account;
    bool                         m_detached{false}; // for_account(): never saved
    SignInChangedFn              m_sign_in_listener; // guarded by m_mutex
    // One RTM session per account at a time: the cloud allows a single messaging login.
    // Held by a print send for the whole printer download (one messaging login per account), so
    // the live calls wait for it only briefly and then report that a send is in progress.
    std::timed_mutex             m_rtm_mutex;
    std::unique_ptr<LiveSession> m_live; // guarded by m_rtm_mutex
    // Bumped by close_live_session_later(): a kept session from an older epoch is not reused.
    std::atomic<uint64_t>        m_live_epoch{0};
    std::mutex                   m_raw_mutex;
    RawMessageFn                 m_raw_listener; // guarded by m_raw_mutex
};

// PrintHost that sends through ElegooCloud, so cloud jobs use the regular upload queue.
// The target printer and the print options travel in PrintHostUpload::extended_info
// (see ElegooCloudHost::to_extended_info).
class ElegooCloudHost : public PrintHost
{
public:
    ElegooCloudHost() = default;
    ~ElegooCloudHost() override = default;

    const char*                get_name() const override { return "Elegoo Cloud"; }
    bool                       test(wxString& curl_msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString& msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return false; }
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return "matrix.elegoo.com"; }
    bool                       is_cloud() const override { return true; }
    bool                       is_logged_in() const override { return ElegooCloud::instance().signed_in(); }

    static void               to_extended_info(const std::string& serial, const ElegooPrintOptions& options,
                                               std::map<std::string, std::string>& info);
    static ElegooPrintOptions from_extended_info(const PrintHostUpload& upload, std::string& serial);

protected:
    // upload() through `cloud`: instance(), or a client of another saved account.
    static bool upload_with(ElegooCloud& cloud, const PrintHostUpload& upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn);
};

} // namespace Slic3r
