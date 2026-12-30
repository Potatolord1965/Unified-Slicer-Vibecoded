#pragma once

#include <string>

#include <boost/filesystem/path.hpp>
#include <wx/string.h>

#include "PrintHost.hpp"

namespace Slic3r {

class DynamicPrintConfig;

// Prints on an Anycubic printer without the app's own Anycubic Cloud sign-in ("Save file instead" in the send
// dialog of AnycubicCloudHost): "sending" saves the sliced file in the download folder and tells the user to
// print it from Anycubic's app or website (GUI/AnycubicHandoffDialog). Nothing is sent to Anycubic.
class AnycubicHandoff : public PrintHost
{
public:
    explicit AnycubicHandoff(DynamicPrintConfig *config);
    ~AnycubicHandoff() override = default;

    const char *get_name() const override { return "Anycubic"; }

    bool                       test(wxString &msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString &msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return false; }
    bool                       can_test() const override { return false; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return {}; }
    std::string                get_host() const override { return "Anycubic"; }

    // The installed Anycubic Photon Workshop (Windows and macOS), in its default install location.
    // Empty when none is found.
    static boost::filesystem::path find_photon_workshop();

private:
    boost::filesystem::path m_dir;
    bool                    m_resin{false};
};

} // namespace Slic3r
