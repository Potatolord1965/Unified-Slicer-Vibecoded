#pragma once

#include <string>

#include <boost/filesystem/path.hpp>
#include <wx/string.h>

#include "PrintHost.hpp"

namespace Slic3r {

class DynamicPrintConfig;

// Formlabs printers print only PreForm's own jobs. "Sending" to one opens the plate's models in the
// installed PreForm, which orients, supports, slices and prints them. The printer address, when set,
// becomes PreForm's upload target (its --printer option); the user still chooses the resin and starts
// the print in PreForm.
class PreFormLink : public PrintHost
{
public:
    explicit PreFormLink(DynamicPrintConfig *config);
    ~PreFormLink() override = default;

    const char *get_name() const override { return "PreForm"; }

    bool                       test(wxString &msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString &msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return false; }
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return {}; }
    std::string                get_host() const override { return m_printer.empty() ? std::string("PreForm") : m_printer; }

    // The installed PreForm: the app config's "preform_path" when it names an existing file, else
    // the default install location. Empty when none is found.
    static boost::filesystem::path find_preform();

private:
    std::string m_printer;
};

} // namespace Slic3r
