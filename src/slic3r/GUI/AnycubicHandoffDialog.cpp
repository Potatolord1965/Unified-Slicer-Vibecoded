#include "AnycubicHandoffDialog.hpp"

#include <exception>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <wx/button.h>
#include <wx/defs.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/utils.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "format.hpp"
#include "slic3r/Utils/AnycubicHandoff.hpp"

#ifdef __APPLE__
#include "slic3r/Utils/BoostProcessCompat.hpp"
#endif

namespace Slic3r { namespace GUI {

namespace {

// Anycubic Cloud's own website, where the user uploads the file and starts the print.
constexpr const char* ANYCUBIC_CLOUD_URL = "https://cloud-universe.anycubic.com/file";

bool open_in_photon_workshop(const boost::filesystem::path& app, const boost::filesystem::path& file)
{
#ifdef __APPLE__
    // As for PreForm, wxExecute fails on macOS.
    try {
        boost::process::spawn("/usr/bin/open", std::vector<std::string>{"-a", app.string(), file.string()});
        return true;
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Failed to start Photon Workshop: " << ex.what();
        return false;
    }
#elif defined(_WIN32)
    const wxString             exe = from_path(app), arg = from_path(file);
    std::vector<const wxChar*> argv{exe.wc_str(), arg.wc_str(), nullptr};
    return wxExecute(const_cast<wxChar**>(argv.data()), wxEXEC_ASYNC) > 0;
#else
    // Photon Workshop has no Linux version; find_photon_workshop() finds nothing there.
    (void) app;
    (void) file;
    return false;
#endif
}

class AnycubicHandoffDialog : public DPIDialog
{
public:
    AnycubicHandoffDialog(wxWindow* parent, const boost::filesystem::path& file, const boost::filesystem::path& workshop)
        : DPIDialog(parent, wxID_ANY, wxString("Anycubic"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    {
        const int gap = FromDIP(10);
        auto*     s   = new wxBoxSizer(wxVERTICAL);
        s->Add(new wxStaticText(this, wxID_ANY, _L("The print file is saved:")), 0, wxLEFT | wxRIGHT | wxTOP, gap);
        auto* path = new wxStaticText(this, wxID_ANY, from_path(file));
        path->Wrap(FromDIP(460));
        s->Add(path, 0, wxLEFT | wxRIGHT | wxTOP, gap);
        auto* hint = new wxStaticText(this, wxID_ANY, _L("To print it, upload it in Anycubic's app or on the Anycubic Cloud website."));
        hint->Wrap(FromDIP(460));
        s->Add(hint, 0, wxALL, gap);

        auto* bar = new wxBoxSizer(wxHORIZONTAL);
        auto* web = new wxButton(this, wxID_ANY, _L("Open Anycubic Cloud"));
        web->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { wxLaunchDefaultBrowser(ANYCUBIC_CLOUD_URL); });
        bar->Add(web, 0, wxRIGHT, gap);
        auto* show = new wxButton(this, wxID_ANY, _L("Show file"));
        show->Bind(wxEVT_BUTTON, [file](wxCommandEvent&) { desktop_open_any_folder(into_u8(from_path(file))); });
        bar->Add(show, 0, wxRIGHT, gap);
        if (!workshop.empty()) {
            auto* open = new wxButton(this, wxID_ANY, _L("Open in Photon Workshop"));
            open->Bind(wxEVT_BUTTON, [this, workshop, file](wxCommandEvent&) {
                if (open_in_photon_workshop(workshop, file))
                    EndModal(wxID_OK);
                else
                    show_error(this, _L("Could not start Photon Workshop."));
            });
            bar->Add(open, 0, wxRIGHT, gap);
        }
        bar->AddStretchSpacer();
        bar->Add(new wxButton(this, wxID_CANCEL, _L("Close")), 0);
        s->Add(bar, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);

        SetSizerAndFit(s);
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

protected:
    void on_dpi_changed(const wxRect&) override { Fit(); }
};

} // namespace

void show_anycubic_handoff(const boost::filesystem::path& file, bool resin)
{
    // Photon Workshop opens resin files only.
    const boost::filesystem::path workshop = resin ? AnycubicHandoff::find_photon_workshop() : boost::filesystem::path();
    AnycubicHandoffDialog         dlg(wxGetApp().mainframe, file, workshop);
    dlg.ShowModal();
}

}} // namespace Slic3r::GUI
