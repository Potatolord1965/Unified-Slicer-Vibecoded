#include "UltiMaker.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/ip/host_name.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <exception>
#include <string>
#include <utility>

#include "Http.hpp"
#include "PrintHost.hpp"
#include "UltimakerCloud.hpp"
#include "UltimakerFormats.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include <wx/string.h>

namespace fs = boost::filesystem;
using nlohmann::json;

namespace Slic3r {

UltiMaker::UltiMaker(DynamicPrintConfig *config)
    : m_host(config->opt_string("print_host"))
    , m_api_username(config->opt_string("printhost_user"))
    , m_api_password(config->opt_string("printhost_password"))
    , m_ssl_revoke_best_effort(config->opt_bool("printhost_ssl_ignore_revoke"))
{}

const char* UltiMaker::get_name() const { return "UltiMaker"; }

std::string UltiMaker::base_url() const { return Ultimaker::LanClient(m_host).base_url(); }

bool UltiMaker::test(wxString &msg) const
{
    if (msg == "generate_auth_creds")
        return generate_auth_creds(msg);

    Ultimaker::SystemInfo info;
    std::string           error;
    const int             code = Ultimaker::LanClient(m_host).system(info, error);
    if (code != Ultimaker::CODE_OK) {
        msg = GUI::from_u8(error);
        return false;
    }
    // Every Griffin printer reports its model here: "Ultimaker 3", "Ultimaker S5", "UltiMaker Factor 4", ...
    if (!boost::icontains(info.variant, "ultimaker")) {
        // TRN %1% is what the device at the address reported as its model.
        msg = GUI::format_wxstr(_L("The device is not an UltiMaker printer (it reports \"%1%\")."), info.variant);
        return false;
    }
    BOOST_LOG_TRIVIAL(info) << "UltiMaker: found " << info.variant << " \"" << info.name << "\", firmware " << info.firmware;
    return true;
}

wxString UltiMaker::get_test_ok_msg() const { return _L("Connection to UltiMaker works correctly."); }

wxString UltiMaker::get_test_failed_msg(wxString &msg) const
{
    return GUI::from_u8((boost::format("%s: %s") % _u8L("Could not connect to UltiMaker") % std::string(msg.ToUTF8())).str());
}

#pragma region Auth

void UltiMaker::set_auth(Http &http) const { http.auth_digest(m_api_username, m_api_password); }

bool UltiMaker::has_auth_creds() const { return !m_api_username.empty() && !m_api_password.empty(); }

bool UltiMaker::is_authorized() const
{
    bool rtn  = false;
    auto http = Http::get(base_url() + "/api/v1/auth/verify");
    set_auth(http);
    http.on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "UltiMaker: credential check failed: " << error << ", HTTP " << status << ", body: " << body;
        })
        .on_complete([&](std::string body, unsigned) {
            const json j = json::parse(body, nullptr, false);
            rtn          = (j.is_string() && j.get<std::string>() == "ok") ||
                  (j.is_object() && j.value("message", std::string()) == "ok");
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();
    return rtn;
}

std::string UltiMaker::auth_status() const
{
    // "authorized", "unauthorized", "waiting", or "ERROR: unknown value"
    std::string rtn  = "ERROR: unknown value";
    auto        http = Http::get(base_url() + "/api/v1/auth/check/" + m_api_username);
    set_auth(http);
    http.on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "UltiMaker: auth status failed: " << error << ", HTTP " << status << ", body: " << body;
        })
        .on_complete([&](std::string body, unsigned) {
            const json        j       = json::parse(body, nullptr, false);
            const std::string message = j.is_object() ? j.value("message", std::string()) : std::string();
            if (message == "unknown")
                rtn = "waiting";
            else if (message == "authorized" || message == "unauthorized")
                rtn = message;
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();
    return rtn;
}

bool UltiMaker::generate_auth_creds(wxString &msg) const
{
    bool ret  = true;
    auto http = Http::post(base_url() + "/api/v1/auth/request");
    // The printer shows "application" and "user" in its approval prompt.
    http.form_add("application", "Unified Slicer");
    http.form_add("user", boost::asio::ip::host_name());
    http.on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "UltiMaker: credential request failed: " << error << ", HTTP " << status << ", body: " << body;
            msg = _L("Error generating credentials! See the log for details.");
            ret = false;
        })
        .on_complete([&](std::string body, unsigned) {
            const json        j   = json::parse(body, nullptr, false);
            const std::string id  = j.is_object() ? j.value("id", std::string()) : std::string();
            const std::string key = j.is_object() ? j.value("key", std::string()) : std::string();
            if (id.empty() || key.empty()) {
                // TRN %1% and %2% are the ID and KEY returned by the printer.
                msg = GUI::format_wxstr(_L("ERROR: Either ID or KEY is empty. ID=%1% KEY=%2%"), id, key);
                ret = false;
            } else {
                // TRN Generated API credentials. %1% is the username, %2% the password.
                msg = GUI::format_wxstr(_L("Username: %1%  Password: %2%"), id, key);
            }
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();
    return ret;
}

std::string UltiMaker::test_auth() const
{
    if (!has_auth_creds())
        return _u8L("Error: No authentication credentials found!");
    const std::string status = auth_status();
    if (status == "waiting")
        return _u8L("Authentication credentials are waiting for approval. Please approve access via the dialog box on the printer's screen.");
    if (status == "authorized" && is_authorized())
        return "OK";
    return _u8L("Invalid authentication credentials");
}

#pragma endregion Auth

bool UltiMaker::upload_legacy(const PrintHostUpload &upload_data, ProgressFn progress_fn, ErrorFn error_fn) const
{
    const std::string auth = test_auth();
    if (auth != "OK") {
        error_fn(GUI::from_u8(auth));
        return false;
    }
    bool res  = false;
    auto http = Http::post(base_url() + "/api/v1/print_job");
    set_auth(http);
    http.form_add("jobname", upload_data.upload_path.stem().string());
    http.form_add_file("file", upload_data.source_path, upload_data.upload_path.filename().string());
    http.on_complete([&](std::string body, unsigned status) {
            BOOST_LOG_TRIVIAL(info) << "UltiMaker: print job sent: HTTP " << status << ": " << body;
            res = true;
        })
        .on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "UltiMaker: print job failed: " << error << ", HTTP " << status << ", body: " << body;
            error_fn(format_error(body, error, status));
        })
        .on_progress([&](Http::Progress progress, bool &cancel) {
            progress_fn(std::move(progress), cancel);
            if (cancel)
                res = false;
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();
    return res;
}

bool UltiMaker::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const
{
    std::string error;
    if (!Ultimaker::make_griffin_compatible(upload_data.source_path, error)) {
        error_fn(GUI::from_u8(error));
        return false;
    }

    // Package as UFP, as Cura does, so the printer shows the preview.
    const fs::path ufp = upload_data.source_path.parent_path() / (upload_data.source_path.stem().string() + ".ufp");
    struct Cleanup
    {
        fs::path path;
        ~Cleanup()
        {
            boost::system::error_code ec;
            fs::remove(path, ec);
        }
    } cleanup{ufp};
    if (!Ultimaker::write_ufp(upload_data.source_path, ufp, error)) {
        error_fn(GUI::from_u8(error));
        return false;
    }
    const std::string name = upload_data.upload_path.stem().string() + ".ufp";

    if (info_fn)
        info_fn(L"set_status", _L("Sending to the printer…"));
    bool      cancelled = false;
    const std::string dummy;
    const int code = Ultimaker::LanClient(m_host).upload(
        ufp.string(), name, "Unified Slicer@" + boost::asio::ip::host_name(), upload_data.extended("um_require_printer"),
        [&](int pct) {
            bool cancel = false;
            progress_fn(Http::Progress(0, 0, 100, size_t(pct), dummy), cancel);
            cancelled = cancelled || cancel;
        },
        [&] { return cancelled; }, error);
    if (code == Ultimaker::CODE_OK)
        return true;
    if (code == Ultimaker::CODE_CANCELLED)
        return false;
    // Firmware older than 4.0 has no group API.
    if (code == 404 || code == 405) {
        BOOST_LOG_TRIVIAL(info) << "UltiMaker: no group API on " << m_host << ", sending through /api/v1/print_job";
        return upload_legacy(upload_data, std::move(progress_fn), std::move(error_fn));
    }
    error_fn(GUI::from_u8(error.empty() ? _u8L("The printer did not accept the print.") : error));
    return false;
}

}
