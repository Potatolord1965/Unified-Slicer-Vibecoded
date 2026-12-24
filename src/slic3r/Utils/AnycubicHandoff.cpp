#include "AnycubicHandoff.hpp"

#include <cstdlib>
#include <string>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <wx/string.h>

#include "Http.hpp"
#include "PrintHost.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/AnycubicHandoffDialog.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

namespace fs = boost::filesystem;

namespace Slic3r {

namespace {

// `name` in `dir`, numbered "name (2).ext" and up when a file of that name is there already, so a print
// saved earlier, or a file of the user's, is never overwritten.
fs::path unused_path(const fs::path &dir, const fs::path &name)
{
    boost::system::error_code ec;
    fs::path                  path = dir / name;
    for (int i = 2; fs::exists(path, ec) && i < 1000; ++i)
        path = dir / (name.stem().string() + " (" + std::to_string(i) + ")" + name.extension().string());
    return path;
}

} // namespace

// Built on the UI thread (the send command), which reads the app config; upload() runs on the upload queue's.
AnycubicHandoff::AnycubicHandoff(DynamicPrintConfig *config)
{
    if (config != nullptr)
        if (const auto *tech = config->option<ConfigOptionEnum<PrinterTechnology>>("printer_technology"); tech != nullptr)
            m_resin = tech->value == ptSLA;
    // The download folder set in Preferences, which the browser's and Anycubic's file choosers find easily.
    if (GUI::wxGetApp().app_config != nullptr)
        m_dir = GUI::into_path(GUI::from_u8(GUI::wxGetApp().app_config->get("download_path")));
    boost::system::error_code ec;
    if (m_dir.empty() || !fs::is_directory(m_dir, ec))
        m_dir = fs::temp_directory_path(ec) / "UnifiedSlicer-Anycubic";
}

bool AnycubicHandoff::test(wxString &) const { return true; }

wxString AnycubicHandoff::get_test_ok_msg() const
{
    return _L("Nothing to connect: Print saves the file for you to print from Anycubic's app or website.");
}

wxString AnycubicHandoff::get_test_failed_msg(wxString &msg) const { return msg; }

fs::path AnycubicHandoff::find_photon_workshop()
{
    boost::system::error_code ec;
#if defined(_WIN32)
    // The installer's default folder for Photon Workshop 3.
    for (const char *env : {"ProgramW6432", "ProgramFiles"})
        if (const char *dir = std::getenv(env); dir != nullptr) {
            const fs::path exe = fs::path(dir) / "AnycubicPhotonWorkshop" / "AnycubicPhotonWorkshop.exe";
            if (fs::exists(exe, ec))
                return exe;
        }
#elif defined(__APPLE__)
    // The app is named after its bundle id, com.anycubic.AnycubicPhotonWorkshop.
    const fs::path app("/Applications/AnycubicPhotonWorkshop.app");
    if (fs::exists(app, ec))
        return app;
    if (const char *home = std::getenv("HOME"); home != nullptr) {
        const fs::path user_app = fs::path(home) / "Applications" / "AnycubicPhotonWorkshop.app";
        if (fs::exists(user_app, ec))
            return user_app;
    }
#endif
    // Photon Workshop has no Linux version.
    return {};
}

bool AnycubicHandoff::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn) const
{
    // The upload queue deletes its source file, and the user prints this one later, so it goes to a
    // folder that keeps it.
    boost::system::error_code ec;
    fs::create_directories(m_dir, ec);
    const fs::path file = unused_path(m_dir, upload_data.upload_path.filename());
    fs::copy_file(upload_data.source_path, file, fs::copy_options::none, ec);
    if (ec) {
        error_fn(GUI::format_wxstr(_L("Could not write %1%: %2%"), GUI::from_path(file), GUI::from_u8(ec.message())));
        return false;
    }

    bool cancel = false;
    progress_fn(Http::Progress(0, 0, 1, 1, std::string()), cancel);
    // The dialog must open on the UI thread.
    const bool resin = m_resin;
    GUI::wxGetApp().CallAfter([file, resin] { GUI::show_anycubic_handoff(file, resin); });
    return true;
}

} // namespace Slic3r
