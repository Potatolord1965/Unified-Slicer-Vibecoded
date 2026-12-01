#ifndef slic3r_UltiMaker_hpp_
#define slic3r_UltiMaker_hpp_

#include <string>
#include <wx/string.h>

#include "PrintHost.hpp"

namespace Slic3r {

class DynamicPrintConfig;
class Http;

// Print host for UltiMaker printers on the local network (S-series, Factor 4, UM3).
//
// Sends the way UltiMaker Cura does: the G-code gets a Griffin header, goes into a UFP package and is
// queued through the printer's group API (POST /cluster-api/v1/print_jobs/), which needs no sign-in.
// The printer starts it once its build plate is confirmed clear. Firmware without the group API gets
// the G-code through the older /api/v1/print_job, which needs the digest credentials the "Generate API
// Key" button asks the printer for. See UltimakerCloud.hpp for the protocol.
class UltiMaker : public PrintHost
{
public:
    explicit UltiMaker(DynamicPrintConfig *config);
    ~UltiMaker() override = default;

    const char* get_name() const override;

    // test("generate_auth_creds") asks the printer for API credentials instead of testing.
    bool test(wxString &curl_msg) const override;
    wxString get_test_ok_msg() const override;
    wxString get_test_failed_msg(wxString &msg) const override;

    bool has_auth_creds() const;
    bool is_authorized() const;
    std::string auth_status() const;
    bool generate_auth_creds(wxString &msg) const;
    std::string test_auth() const;

    bool upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool has_auto_discovery() const override { return true; }
    bool can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string get_host() const override { return m_host; }
    const std::string& get_api_username() const { return m_api_username; }
    const std::string& get_api_password() const { return m_api_password; }

private:
    std::string base_url() const;
    void        set_auth(Http &http) const;
    // Sends the plain G-code through /api/v1/print_job (firmware without the group API).
    bool        upload_legacy(const PrintHostUpload &upload_data, ProgressFn progress_fn, ErrorFn error_fn) const;

    std::string m_host;
    // username and password for HTTP Digest Authentication (RFC 2617), from the printer's /api/v1/auth/request
    std::string m_api_username;
    std::string m_api_password;
    bool        m_ssl_revoke_best_effort;
};

}

#endif
