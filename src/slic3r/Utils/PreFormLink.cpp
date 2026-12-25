#include "PreFormLink.hpp"

#include <cstdlib>
#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <wx/string.h>
#include <wx/utils.h>

#include "Http.hpp"
#include "PrintHost.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

#ifdef __APPLE__
#include "BoostProcessCompat.hpp"
#endif

namespace fs = boost::filesystem;

namespace Slic3r {

PreFormLink::PreFormLink(DynamicPrintConfig *config) : m_printer(config->opt_string("print_host")) {}

fs::path PreFormLink::find_preform()
{
#if !defined(_WIN32) && !defined(__APPLE__)
    // PreForm has no Linux version and upload() can't start it here, so a configured path doesn't count.
    return {};
#else
    boost::system::error_code ec;
    if (GUI::wxGetApp().app_config != nullptr) {
        const fs::path configured(GUI::into_path(GUI::from_u8(GUI::wxGetApp().app_config->get("preform_path"))));
        if (!configured.empty() && fs::exists(configured, ec))
            return configured;
    }
#if defined(_WIN32)
    for (const char *env : {"ProgramW6432", "ProgramFiles"})
        if (const char *dir = std::getenv(env); dir != nullptr) {
            const fs::path exe = fs::path(dir) / "Formlabs" / "PreForm" / "PreForm.exe";
            if (fs::exists(exe, ec))
                return exe;
        }
#elif defined(__APPLE__)
    const fs::path app("/Applications/PreForm.app");
    if (fs::exists(app, ec))
        return app;
#endif
    return {};
#endif
}

bool PreFormLink::test(wxString &msg) const
{
    if (find_preform().empty()) {
        msg = _L("PreForm was not found. Install PreForm from formlabs.com.");
        return false;
    }
    return true;
}

wxString PreFormLink::get_test_ok_msg() const { return _L("PreForm is installed."); }

wxString PreFormLink::get_test_failed_msg(wxString &msg) const
{
    return GUI::format_wxstr(_L("Could not find PreForm: %1%"), msg);
}

bool PreFormLink::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn) const
{
    const fs::path preform = find_preform();
    if (preform.empty()) {
        error_fn(_L("PreForm was not found. Install PreForm from formlabs.com."));
        return false;
    }

    // The upload queue deletes its source file, while PreForm reads the file after it starts.
    boost::system::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "UnifiedSlicer-PreForm";
    fs::create_directories(dir, ec);
    const fs::path file = dir / upload_data.upload_path.filename();
    fs::copy_file(upload_data.source_path, file, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error_fn(GUI::format_wxstr(_L("Could not write %1%: %2%"), GUI::from_path(file), GUI::from_u8(ec.message())));
        return false;
    }

#ifdef __APPLE__
    // As for starting another slicer instance, wxExecute fails on macOS.
    std::vector<std::string> open_args{"-a", preform.string(), file.string()};
    if (!m_printer.empty())
        open_args.insert(open_args.end(), {"--args", "--printer", m_printer});
    try {
        boost::process::spawn("/usr/bin/open", open_args);
    } catch (const std::exception &ex) {
        error_fn(GUI::format_wxstr(_L("Could not start PreForm: %1%"), GUI::from_u8(ex.what())));
        return false;
    }
#elif defined(_WIN32)
    std::vector<wxString> args{GUI::from_path(preform), GUI::from_path(file)};
    if (!m_printer.empty()) {
        args.emplace_back("--printer");
        args.emplace_back(GUI::from_u8(m_printer));
    }
    // wxExecute must run on the UI thread; the upload runs on the upload queue's.
    GUI::wxGetApp().CallAfter([args]() {
        std::vector<const wxChar *> argv;
        for (const wxString &arg : args)
            argv.emplace_back(arg.wc_str());
        argv.emplace_back(nullptr);
        if (wxExecute(const_cast<wxChar **>(argv.data()), wxEXEC_ASYNC) <= 0) {
            BOOST_LOG_TRIVIAL(error) << "Failed to start PreForm " << args.front().ToUTF8().data();
            GUI::show_error(nullptr, _L("Could not start PreForm."));
        }
    });
#else
    // PreForm has no Linux version; find_preform() finds nothing there.
    error_fn(_L("PreForm was not found. Install PreForm from formlabs.com."));
    return false;
#endif

    bool cancel = false;
    progress_fn(Http::Progress(0, 0, 1, 1, std::string()), cancel);
    return true;
}

} // namespace Slic3r
