#pragma once

#include <string>

#include <wx/string.h>

#include "PrintHost.hpp"

namespace Slic3r {

class DynamicPrintConfig;

// Creality Halot resin printers on the local network, as HALOT BOX sends to them: a websocket on port 18188
// that takes the print file in one binary message after a START_FILE command, then starts it with
// START_PRINT. Commands other than the upload carry a token made from the printer's HALOT BOX password.
// The protocol follows the MIT-licensed HalotMageProSharp library; it is not published by Creality.
// HalotMageProSharp (github.com/mrtska/HalotMageProSharp): Copyright (c) 2024 mrtska, MIT License.
class HalotLink : public PrintHost
{
public:
    static constexpr const char *PORT = "18188";

    explicit HalotLink(DynamicPrintConfig *config);
    ~HalotLink() override = default;

    const char *get_name() const override { return "Halot"; }

    bool     test(wxString &msg) const override;
    wxString get_test_ok_msg() const override;
    wxString get_test_failed_msg(wxString &msg) const override;
    bool     upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool     has_auto_discovery() const override { return false; }
    bool     can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string get_host() const override { return m_host; }

    // The token for a password of 1 to 8 characters: its first DES-CBC block under the HALOT BOX key, with a
    // fixed second half for passwords longer than 4 characters, in base64. Empty for an invalid password.
    static std::string token(const std::string &password);

private:
    std::string m_host;
    std::string m_password;
};

} // namespace Slic3r
