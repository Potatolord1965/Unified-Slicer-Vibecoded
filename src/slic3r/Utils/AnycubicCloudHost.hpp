#pragma once

#include <string>

#include <wx/string.h>

#include "AnycubicHandoff.hpp"
#include "PrintHost.hpp"

namespace Slic3r {

class DynamicPrintConfig;

// Prints on an Anycubic printer through Anycubic Cloud (slic3r/Utils/AnycubicCloud): uploads the sliced
// file as a temporary cloud file and has the cloud start it on the printer. The printer and the account
// come from the send dialog, in the upload's extended info: "anycubic_printer_id" and "anycubic_session"
// (Anycubic::Session::to_json()). Without them it prints with the signed-in account to the printer named
// by the preset's print_host (an Anycubic printer id), when set. With SAVE_FILE_KEY it saves the file for
// the user to print from Anycubic's own app or website instead (AnycubicHandoff).
class AnycubicCloudHost : public PrintHost
{
public:
    static constexpr const char *PRINTER_KEY = "anycubic_printer_id";
    static constexpr const char *SESSION_KEY = "anycubic_session";
    static constexpr const char *SAVE_FILE_KEY = "anycubic_save_file";

    explicit AnycubicCloudHost(DynamicPrintConfig *config);
    ~AnycubicCloudHost() override = default;

    const char *get_name() const override { return "Anycubic Cloud"; }

    // Checks the signed-in account.
    bool                       test(wxString &msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString &msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return false; }
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return "cloud-universe.anycubic.com"; }
    bool                       is_cloud() const override { return true; }

private:
    std::string     m_printer_id;
    AnycubicHandoff m_handoff;
};

} // namespace Slic3r
