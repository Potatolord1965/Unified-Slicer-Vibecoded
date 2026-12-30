#include "AnycubicDialogs.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#include <wx/button.h>
#include <wx/choice.h>
#include <wx/defs.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gauge.h>
#include <wx/gdicmn.h>
#include <wx/hyperlink.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/textdlg.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/utils.h>
#include <wx/webview.h>

#include "BusyWork.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"
#include "DeviceHub/CloudAccounts.hpp"
#include "DeviceHub/CloudPrinterProvider.hpp"
#include "Widgets/WebView.hpp"
#include "libslic3r/AppConfig.hpp"
#include "slic3r/Utils/AnycubicCloud.hpp"
#include "slic3r/Utils/AnycubicCloudHost.hpp"
#include "slic3r/Utils/PrintHost.hpp"

namespace Slic3r { namespace GUI {

namespace AC = Anycubic;
using json   = nlohmann::json;

namespace {

constexpr const char* PROVIDER_ID = "anycubic";

// Checks a sign-in with the cloud and makes it the active account. Blocking.
int accept_session(AC::Session session, std::string& error)
{
    AC::Client client(std::move(session));
    if (client.session().mode == AC::AuthMode::Slicer && !client.session().valid()) {
        if (const int code = client.sign_in_with_access_token(error); code != AC::CODE_OK)
            return code;
    }
    const int code = client.user_info(error);
    if (code == AC::CODE_OK)
        AC::SessionStore::set(client.session());
    return code;
}

wxString sign_in_error(int code, const std::string& error)
{
    if (code == AC::CODE_UNAUTHORIZED || code == AC::CODE_NO_LOGIN)
        return _L("Anycubic Cloud did not accept this sign-in. Sign in again.");
    return format_wxstr(_L("Could not reach Anycubic Cloud: %1%"), from_u8(error));
}

// The sign-in window: the Anycubic Cloud website, whose own sign-in leaves the user token in its
// localStorage ("XX-Token"). The window reads it from there, from the website's pages only.
class AnycubicLoginDialog : public DPIDialog
{
public:
    explicit AnycubicLoginDialog(wxWindow* parent)
        : DPIDialog(parent, wxID_ANY, _L("Sign in to Anycubic Cloud"), wxDefaultPosition, wxDefaultSize,
                    wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
        , m_timer(this)
    {
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        auto* intro = new wxStaticText(this, wxID_ANY, _L("Sign in with your Anycubic account. This window closes by itself once you are signed in."));
        intro->Wrap(FromDIP(560));
        sizer->Add(intro, 0, wxALL, FromDIP(10));

        m_browser = WebView::CreateWebView(this, wxEmptyString);
        if (m_browser != nullptr) {
            Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &AnycubicLoginDialog::on_script_message, this, m_browser->GetId());
            Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent& e) { WebView::OpenExternalLink(e.GetURL()); }, m_browser->GetId());
            Bind(wxEVT_WEBVIEW_LOADED, [this](wxWebViewEvent&) { on_loaded(); }, m_browser->GetId());
            sizer->Add(m_browser, 1, wxEXPAND);
        } else {
            sizer->Add(new wxStaticText(this, wxID_ANY, _L("The web view needed for signing in is not available. Paste a token instead.")), 1,
                       wxALL, FromDIP(20));
        }

        auto* bar = new wxBoxSizer(wxHORIZONTAL);
#ifdef _WIN32
        auto* import = new wxButton(this, wxID_ANY, _L("Use Anycubic Slicer Next sign-in"));
        import->SetToolTip(_L("Use the Anycubic account that Anycubic Slicer Next is signed in to on this computer."));
        import->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { import_slicer_next(); });
        bar->Add(import, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
#endif
        auto* paste = new wxButton(this, wxID_ANY, _L("Paste a token…"));
        paste->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { paste_token(); });
        bar->Add(paste, 0, wxALIGN_CENTER_VERTICAL);
        bar->AddStretchSpacer();
        bar->Add(new wxButton(this, wxID_CANCEL, _L("Cancel")), 0, wxALIGN_CENTER_VERTICAL);
        sizer->Add(bar, 0, wxEXPAND | wxALL, FromDIP(10));

        SetSizer(sizer);
        SetSize(FromDIP(wxSize(1000, 760)));
        sizer->SetSizeHints(this);
        SetSize(FromDIP(wxSize(1000, 760)));
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);

        if (m_browser != nullptr) {
            // Adding an account: the site's cookies would sign the account set aside straight back in.
            if (CloudAccountSet::adding())
                WebView::LoadUrlSignedOut(m_browser, from_u8(AC::website_url()));
            else
                WebView::LoadUrl(m_browser, from_u8(AC::website_url()));
            // The website's own sign-in finishes without reloading the page, so look for the token now and then.
            Bind(wxEVT_TIMER, [this](wxTimerEvent&) { ask_for_token(); }, m_timer.GetId());
            m_timer.Start(1500);
        }
    }

    ~AnycubicLoginDialog() override { m_timer.Stop(); }

protected:
    void on_dpi_changed(const wxRect&) override { Layout(); }

private:
    void on_loaded()
    {
        // The web view keeps the website's storage between runs, so it may still hold the token of an
        // account signed in before (the one signed in now, when adding another). The first page drops
        // it, so the window takes only the account the user signs in to now.
        if (m_first_load) {
            // The empty page shown before the site.
            if (const wxString url = m_browser->GetCurrentURL(); url.empty() || url.StartsWith("about:"))
                return;
            m_first_load = false;
            if (AC::is_website_page(into_u8(m_browser->GetCurrentURL()))) {
                WebView::RunScript(m_browser, "try{window.localStorage.removeItem('XX-Token');}catch(e){}window.location.reload();");
                return;
            }
        }
        ask_for_token();
    }

    void ask_for_token()
    {
        if (m_browser == nullptr || m_first_load || m_checking || !AC::is_website_page(into_u8(m_browser->GetCurrentURL())))
            return;
        // The script runs in the top frame only; its nonce tells its reply from a sub-frame's message.
        WebView::RunScript(m_browser, wxString::FromUTF8("(function(){try{var t=window.localStorage.getItem('XX-Token');"
                                                         "if(t&&window.wx&&window.wx.postMessage)window.wx.postMessage(JSON.stringify("
                                                         "{anycubic_token:t,nonce:'" + m_nonce + "'}));"
                                                         "}catch(e){}})();"));
    }

    void on_script_message(wxWebViewEvent& evt)
    {
        // Taken from the website's own pages only, not from one the window was led to.
        if (m_browser == nullptr || !AC::is_website_page(into_u8(m_browser->GetCurrentURL())))
            return;
        const json msg = json::parse(evt.GetString().ToUTF8().data(), nullptr, false);
        if (!msg.is_object() || !msg.contains("anycubic_token") || !msg["anycubic_token"].is_string() ||
            !msg.contains("nonce") || !msg["nonce"].is_string() || msg["nonce"].get<std::string>() != m_nonce)
            return;
        std::string token = msg["anycubic_token"].get<std::string>();
        // localStorage may hold the JSON string form.
        if (token.size() > 1 && token.front() == '"' && token.back() == '"')
            token = token.substr(1, token.size() - 2);
        // A token that failed once (an old sign-in left in the page's storage) is not tried again.
        if (token.empty() || !m_tried.insert(token).second)
            return;
        AC::Session session;
        session.token = token;
        check(session, false);
    }

    // Checks a sign-in off the GUI thread; closes the window when it works.
    void check(const AC::Session& session, bool tell_failure)
    {
        if (m_checking)
            return;
        m_checking                = true;
        std::weak_ptr<bool> alive = m_alive;
        std::thread([this, alive, session, tell_failure] {
            std::string error;
            int         code = AC::CODE_NETWORK;
            try {
                code = accept_session(session, error);
            } catch (const std::exception& e) {
                error = e.what();
            }
            wxGetApp().CallAfter([this, alive, code, error, tell_failure] {
                if (alive.expired())
                    return;
                m_checking = false;
                if (code == AC::CODE_OK) {
                    EndModal(wxID_OK);
                    return;
                }
                BOOST_LOG_TRIVIAL(warning) << "Anycubic sign-in not accepted: " << error;
                if (tell_failure)
                    MessageDialog(this, sign_in_error(code, error), GetTitle(), wxOK | wxICON_WARNING).ShowModal();
            });
        }).detach();
    }

    void paste_token()
    {
        wxTextEntryDialog dlg(this,
                              _L("On cloud-universe.anycubic.com, signed in, open the browser's developer tools and run "
                                 "window.localStorage[\"XX-Token\"] in the console. Paste the text it shows here."),
                              _L("Anycubic Cloud token"), wxEmptyString, wxOK | wxCANCEL | wxTE_PASSWORD);
        if (dlg.ShowModal() != wxID_OK)
            return;
        std::string token = into_u8(dlg.GetValue().Trim().Trim(false));
        if (token.size() > 1 && (token.front() == '"' || token.front() == '\'') && token.back() == token.front())
            token = token.substr(1, token.size() - 2);
        if (token.empty())
            return;
        AC::Session session;
        session.token = token;
        check(session, true);
    }

    void import_slicer_next()
    {
        AC::Session session;
        session.mode         = AC::AuthMode::Slicer;
        session.access_token = AC::slicer_next_access_token(AC::slicer_next_dir());
        if (session.access_token.empty()) {
            MessageDialog(this, _L("No Anycubic Slicer Next sign-in was found on this computer. Sign in there and open its printer page, or sign in here."), GetTitle(),
                          wxOK | wxICON_INFORMATION)
                .ShowModal();
            return;
        }
        check(session, true);
    }

    wxWebView*            m_browser{nullptr};
    wxTimer               m_timer;
    bool                  m_first_load{true};
    bool                  m_checking{false};
    std::set<std::string> m_tried;
    const std::string     m_nonce{boost::uuids::to_string(boost::uuids::random_generator()())};
    std::shared_ptr<bool> m_alive{std::make_shared<bool>(true)}; // expires with the window
};

// One printer in the send dialog.
struct Choice
{
    AC::Printer printer;
    AC::Session session;
    wxString    account;
};

class AnycubicSendDialog : public DPIDialog
{
public:
    AnycubicSendDialog(wxWindow* parent, const wxString& file_name, bool resin)
        : DPIDialog(parent, wxID_ANY, _L("Print with Anycubic Cloud"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
        , m_resin(resin)
    {
        const int gap = FromDIP(10);
        auto*     s   = new wxBoxSizer(wxVERTICAL);
        auto*     grid = new wxFlexGridSizer(2, FromDIP(8), gap);
        grid->AddGrowableCol(1, 1);
        grid->Add(new wxStaticText(this, wxID_ANY, _L("Printer")), 0, wxALIGN_CENTER_VERTICAL);
        m_printers = new wxChoice(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(380), -1));
        grid->Add(m_printers, 1, wxEXPAND);
        grid->Add(new wxStaticText(this, wxID_ANY, _L("File name")), 0, wxALIGN_CENTER_VERTICAL);
        m_name = new wxTextCtrl(this, wxID_ANY, file_name);
        grid->Add(m_name, 1, wxEXPAND);
        s->Add(grid, 0, wxEXPAND | wxALL, gap);
        m_note = new wxStaticText(this, wxID_ANY, _L("Looking for your printers…"));
        s->Add(m_note, 0, wxLEFT | wxRIGHT, gap);
        auto* hint = new wxStaticText(this, wxID_ANY,
                                      resin ? _L("The file goes to Anycubic Cloud, which starts it on the printer and deletes it afterwards. "
                                                 "Make sure the vat holds enough resin and the build plate is clean.") :
                                              _L("The file goes to Anycubic Cloud, which starts it on the printer and deletes it afterwards. "
                                                 "Make sure the build plate is clean."));
        hint->Wrap(FromDIP(460));
        s->Add(hint, 0, wxALL, gap);
        auto* extra = new wxBoxSizer(wxHORIZONTAL);
        m_sign_in   = new wxButton(this, wxID_ANY, _L("Sign in"));
        m_sign_in->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (prepare_sign_in(this, PROVIDER_ID) && anycubic_sign_in(this)) {
                CloudPrinterProviders::notify_changed(PROVIDER_ID);
                load();
            }
        });
        m_sign_in->Hide();
        extra->Add(m_sign_in, 0, wxRIGHT, gap);
        auto* save = new wxButton(this, wxID_ANY, _L("Save file instead"));
        save->SetToolTip(_L("Save the print file on this computer and print it from Anycubic's app or website."));
        save->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            m_save_file = true;
            EndModal(wxID_OK);
        });
        extra->Add(save);
        s->Add(extra, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);
        auto* buttons = CreateStdDialogButtonSizer(wxOK | wxCANCEL);
        s->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
        if (auto* ok = FindWindow(wxID_OK)) {
            ok->SetLabel(_L_CONTEXT("Print", "Verb"));
            ok->Disable();
        }
        SetSizerAndFit(s);
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);

        m_printers->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { update_ok(); });
        load();
    }

    ~AnycubicSendDialog() override { *m_alive = false; }

    const Choice* selected() const
    {
        const int i = m_printers->GetSelection();
        return i >= 0 && i < int(m_choices.size()) ? &m_choices[size_t(i)] : nullptr;
    }
    // The user chose to save the file rather than print it from here.
    bool     save_file() const { return m_save_file; }
    wxString file_name() const { return m_name->GetValue().Trim().Trim(false); }

protected:
    void on_dpi_changed(const wxRect&) override { Fit(); }

private:
    void load()
    {
        m_choices.clear();
        m_printers->Clear();
        const std::vector<AC::Session> sessions = anycubic_sessions();
        m_sign_in->Show(sessions.empty());
        m_note->SetLabel(sessions.empty() ? _L("Sign in to Anycubic Cloud to see your printers.") : _L("Looking for your printers…"));
        update_ok();
        Fit();
        if (sessions.empty())
            return;
        std::shared_ptr<std::atomic<bool>> alive = m_alive;
        std::thread([this, alive, resin = m_resin, sessions] {
            auto        found = std::make_shared<std::vector<Choice>>();
            bool        expired = false;
            std::string error;
            for (const AC::Session& session : sessions) {
                AC::Client               client(session);
                std::vector<AC::Printer> printers;
                std::string              err;
                if (const int code = client.printers(printers, err); code != AC::CODE_OK) {
                    expired |= code == AC::CODE_UNAUTHORIZED || code == AC::CODE_NO_LOGIN;
                    error = err;
                    continue;
                }
                for (AC::Printer& p : printers)
                    // A resin file goes to resin printers only, G-code to the others.
                    if (p.type.empty() || p.resin() == resin)
                        found->push_back({std::move(p), client.session(), from_u8(session.label())});
            }
            wxGetApp().CallAfter([this, alive, found, error, expired, accounts = sessions.size()] {
                if (*alive)
                    show(std::move(*found), error, expired, accounts);
            });
        }).detach();
    }

    void show(std::vector<Choice> found, const std::string& error, bool expired, size_t accounts)
    {
        m_choices = std::move(found);
        // Ready printers first.
        std::stable_sort(m_choices.begin(), m_choices.end(), [](const Choice& a, const Choice& b) {
            return (a.printer.online && !a.printer.busy) > (b.printer.online && !b.printer.busy);
        });
        const std::string last = wxGetApp().app_config->get("anycubic_cloud", "last_printer");
        int               pick = m_choices.empty() ? -1 : 0;
        for (size_t i = 0; i < m_choices.size(); ++i) {
            const AC::Printer& p     = m_choices[i].printer;
            wxString           label = from_u8(p.name);
            if (!p.model.empty() && p.model != p.name)
                label += " (" + from_u8(p.model) + ")";
            label += "  " + anycubic_status_text(p, nullptr);
            if (accounts > 1)
                label += "  " + m_choices[i].account;
            m_printers->Append(label);
            if (p.id == last && p.online)
                pick = int(i);
        }
        if (pick >= 0)
            m_printers->SetSelection(pick);
        m_sign_in->Show(expired);
        if (m_choices.empty())
            m_note->SetLabel(expired ? _L("The Anycubic Cloud sign-in has expired. Sign in again.") :
                             !error.empty() ? format_wxstr(_L("Could not list your printers: %1%"), from_u8(error)) :
                                              m_resin ? _L("No Anycubic resin printer is bound to your Anycubic account. Add it in the Anycubic app first.") :
                                                        _L("No Anycubic FDM printer is bound to your Anycubic account. Add it in the Anycubic app first."));
        else
            m_note->SetLabel(wxEmptyString);
        update_ok();
        Fit();
    }

    void update_ok()
    {
        const Choice* c = selected();
        if (auto* ok = FindWindow(wxID_OK))
            ok->Enable(c != nullptr && c->printer.online && !c->printer.busy);
        if (c != nullptr && !c->printer.online)
            m_note->SetLabel(_L("This printer is offline. Turn it on and connect it to Wi-Fi."));
        else if (c != nullptr && c->printer.busy)
            m_note->SetLabel(_L("This printer is busy. Wait until its current print ends."));
        else if (c != nullptr)
            m_note->SetLabel(wxEmptyString);
        Layout();
    }

    bool                               m_resin{true};
    bool                               m_save_file{false};
    wxButton*                          m_sign_in{nullptr};
    wxChoice*                          m_printers{nullptr};
    wxTextCtrl*                        m_name{nullptr};
    wxStaticText*                      m_note{nullptr};
    std::vector<Choice>                m_choices;
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};
};

class AnycubicPrinterDialog : public DPIDialog
{
public:
    AnycubicPrinterDialog(wxWindow* parent, AnycubicPrinterRef printer)
        : DPIDialog(parent, wxID_ANY, from_u8(printer.name.empty() ? std::string("Anycubic") : printer.name), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
        , m_printer(std::move(printer))
        , m_timer(this)
    {
        const int gap = FromDIP(10);
        auto*     s   = new wxBoxSizer(wxVERTICAL);
        m_status      = new wxStaticText(this, wxID_ANY, _L("Connecting…"));
        m_status->SetFont(m_status->GetFont().Bold());
        s->Add(m_status, 0, wxALL, gap);
        m_job = new wxStaticText(this, wxID_ANY, wxEmptyString);
        s->Add(m_job, 0, wxLEFT | wxRIGHT, gap);
        m_progress = new wxGauge(this, wxID_ANY, 100, wxDefaultPosition, wxSize(FromDIP(400), -1));
        s->Add(m_progress, 0, wxEXPAND | wxALL, gap);

        auto* buttons = new wxBoxSizer(wxHORIZONTAL);
        m_pause       = new wxButton(this, wxID_ANY, _L("Pause"));
        m_stop        = new wxButton(this, wxID_ANY, _L("Stop"));
        buttons->Add(m_pause, 0, wxRIGHT, gap);
        buttons->Add(m_stop, 0, wxRIGHT, gap);
        buttons->AddStretchSpacer();
        buttons->Add(new wxHyperlinkCtrl(this, wxID_ANY, _L("Open Anycubic Cloud"), from_u8(AC::website_url())), 0, wxALIGN_CENTER_VERTICAL);
        s->Add(buttons, 0, wxEXPAND | wxALL, gap);
        s->Add(CreateStdDialogButtonSizer(wxCLOSE), 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, gap);
        SetSizerAndFit(s);
        SetEscapeId(wxID_CLOSE);
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);

        m_pause->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { act(m_project.paused ? AC::Order::Resume : AC::Order::Pause); });
        m_stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (MessageDialog(this, _L("Stop this print? It can't be resumed."), GetTitle(), wxYES_NO | wxICON_QUESTION).ShowModal() == wxID_YES)
                act(AC::Order::Stop);
        });
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refresh(); }, m_timer.GetId());
        update_buttons();
        refresh();
        m_timer.Start(15000);
    }

    ~AnycubicPrinterDialog() override
    {
        m_timer.Stop();
        *m_alive = false;
    }

protected:
    void on_dpi_changed(const wxRect&) override { Fit(); }

private:
    struct Snapshot
    {
        bool        found{false};
        AC::Printer printer;
        AC::Project project;
        bool        has_project{false};
        std::string error;
        AC::Session session; // the client's, with a renewed token
    };

    void refresh()
    {
        if (m_busy.exchange(true))
            return;
        std::shared_ptr<std::atomic<bool>> alive = m_alive;
        std::thread([this, alive, ref = m_printer] {
            auto                     snap = std::make_shared<Snapshot>();
            AC::Client               client(ref.session);
            std::vector<AC::Printer> printers;
            if (client.printers(printers, snap->error) == AC::CODE_OK)
                for (const AC::Printer& p : printers)
                    if (p.id == ref.id) {
                        snap->found   = true;
                        snap->printer = p;
                    }
            std::vector<AC::Project> projects;
            if (snap->found && client.printing_projects(projects, snap->error) == AC::CODE_OK)
                for (const AC::Project& p : projects)
                    if (p.printer_id == ref.id) {
                        snap->project     = p;
                        snap->has_project = true;
                        break;
                    }
            snap->session = client.session();
            if (snap->found)
                AC::SessionStore::keep_renewed(snap->session);
            wxGetApp().CallAfter([this, alive, snap] {
                if (!*alive)
                    return;
                m_busy = false;
                // Later refreshes and commands use the renewed token instead of renewing again.
                if (snap->found)
                    m_printer.session = snap->session;
                show(*snap);
            });
        }).detach();
    }

    void show(const Snapshot& snap)
    {
        if (!snap.found) {
            m_status->SetLabel(!snap.error.empty() ? format_wxstr(_L("Could not reach Anycubic Cloud: %1%"), from_u8(snap.error)) :
                                                     _L("This printer is no longer bound to the account."));
            Layout();
            return;
        }
        m_project = snap.has_project ? snap.project : AC::Project();
        m_status->SetLabel(anycubic_status_text(snap.printer, snap.has_project ? &snap.project : nullptr));
        if (!snap.has_project) {
            m_job->SetLabel(_L("No print running."));
            m_progress->SetValue(0);
        } else {
            wxString job = from_u8(m_project.name.empty() ? _u8L("Current print") : m_project.name);
            if (m_project.remain_minutes > 0)
                // TRN %1% is the print's name, %2% the minutes left.
                job = format_wxstr(_L_PLURAL("%1%, %2% minute left", "%1%, %2% minutes left", m_project.remain_minutes), job,
                                   m_project.remain_minutes);
            m_job->SetLabel(job);
            m_progress->SetValue(std::clamp(m_project.progress, 0, 100));
        }
        update_buttons();
        Layout();
    }

    void act(AC::Order order)
    {
        if (m_project.id.empty())
            return;
        int               code = AC::CODE_NETWORK;
        std::string       error;
        const std::string project = m_project.id;
        const AC::Session session = m_printer.session;
        const std::string printer = m_printer.id;
        AC::Session       renewed;
        run_busy(this, GetTitle(), _L("Sending to the printer…"), [&] {
            AC::Client client(session);
            code = client.control(order, printer, project, error);
            if (code == AC::CODE_OK) {
                renewed = client.session();
                AC::SessionStore::keep_renewed(renewed);
            }
        });
        // The refresh below and later commands use the renewed token instead of renewing again.
        if (code == AC::CODE_OK)
            m_printer.session = renewed;
        if (code != AC::CODE_OK)
            MessageDialog(this, from_u8(error.empty() ? _u8L("The printer did not accept the command.") : error), GetTitle(), wxOK | wxICON_WARNING)
                .ShowModal();
        refresh();
    }

    void update_buttons()
    {
        const bool has_job = !m_project.id.empty();
        m_pause->Enable(has_job);
        m_pause->SetLabel(m_project.paused ? _L("Resume") : _L("Pause"));
        m_stop->Enable(has_job);
    }

    AnycubicPrinterRef                 m_printer;
    AC::Project                        m_project;
    wxTimer                            m_timer;
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};
    std::atomic<bool>                  m_busy{false};
    wxStaticText*                      m_status{nullptr};
    wxStaticText*                      m_job{nullptr};
    wxGauge*                           m_progress{nullptr};
    wxButton*                          m_pause{nullptr};
    wxButton*                          m_stop{nullptr};
};

} // namespace

bool anycubic_sign_in(wxWindow* parent)
{
    AnycubicLoginDialog dlg(parent);
    dlg.ShowModal();
    return AC::SessionStore::get().valid();
}

std::vector<AC::Session> anycubic_sessions()
{
    std::vector<AC::Session> out;
    const AC::Session        active = AC::SessionStore::get();
    if (active.valid())
        out.push_back(active);
    if (CloudPrinterProviderPtr provider = CloudPrinterProviders::get(PROVIDER_ID); provider && provider->account_set())
        for (const SavedCloudAccount& account : provider->account_set()->saved()) {
            if (!account.enabled || account.key == active.user_id)
                continue;
            AC::Session s = AC::Session::from_json(account.data);
            if (s.valid() || !s.access_token.empty())
                out.push_back(std::move(s));
        }
    return out;
}

bool choose_anycubic_printer(wxWindow* parent, const wxString& file_name, bool resin, PrintHostUpload& upload)
{
    AnycubicSendDialog dlg(parent, file_name, resin);
    if (dlg.ShowModal() != wxID_OK)
        return false;
    wxString name = dlg.file_name();
    if (name.empty())
        name = file_name;
    if (dlg.save_file()) {
        upload.upload_path                                   = boost::filesystem::path(into_u8(name));
        upload.extended_info[AnycubicCloudHost::SAVE_FILE_KEY] = "1";
        return true;
    }
    const Choice* c = dlg.selected();
    if (c == nullptr)
        return false;
    wxGetApp().app_config->set("anycubic_cloud", "last_printer", c->printer.id);
    upload.upload_path                                         = boost::filesystem::path(into_u8(name));
    upload.post_action                                         = PrintHostPostUploadAction::StartPrint;
    upload.extended_info[AnycubicCloudHost::PRINTER_KEY]       = c->printer.id;
    upload.extended_info[AnycubicCloudHost::SESSION_KEY]       = c->session.to_json().dump();
    return true;
}

void show_anycubic_printer(wxWindow* parent, const AnycubicPrinterRef& printer)
{
    AnycubicPrinterDialog dlg(parent, printer);
    dlg.ShowModal();
}

wxString anycubic_status_text(const AC::Printer& printer, const AC::Project* project)
{
    if (!printer.online)
        return _L("Offline");
    if (project != nullptr && project->paused)
        return _L("Paused");
    if (project != nullptr && project->progress >= 0)
        // TRN Printer state with the print's progress; %1% is a percentage such as "42%".
        return format_wxstr(_L("Printing %1%"), std::to_string(project->progress) + "%");
    if (printer.busy)
        return _L("Printing");
    return _L("Idle");
}

}} // namespace Slic3r::GUI
