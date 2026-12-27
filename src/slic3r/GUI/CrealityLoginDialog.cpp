#include "CrealityLoginDialog.hpp"

#include <exception>
#include <memory>
#include <string>
#include <thread>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/clipbrd.h>
#include <wx/colour.h>
#include <wx/dataobj.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#include "BusyWork.hpp"
#include "DeviceHub/CloudAccounts.hpp"
#include "DeviceHub/CloudPrinterProvider.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "HttpServer.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/HyperLink.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/TextInput.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/CrealityCloud.hpp"
#include "slic3r/Utils/Http.hpp"

namespace Slic3r { namespace GUI {

namespace CC = CrealityCloud;

namespace {

constexpr int RESULT_CHINA = wxID_HIGHEST + 1;

// Without address reuse, which on Windows would let two programs listen on one port.
bool port_is_free(unsigned short port)
{
    using boost::asio::ip::tcp;
    try {
        boost::asio::io_context io;
        tcp::acceptor(io, tcp::endpoint(boost::asio::ip::address_v4::loopback(), port), false);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

// Accounts on crealitycloud.cn: e-mail or phone number, and password.
class CrealityChinaLoginDialog : public DPIDialog
{
public:
    explicit CrealityChinaLoginDialog(wxWindow* parent)
        : DPIDialog(parent, wxID_ANY, _L("Sign in to Creality Cloud (China)"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(::Label::Body_14);
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        auto* grid  = new wxFlexGridSizer(2, FromDIP(8), FromDIP(10));
        grid->AddGrowableCol(1, 1);
        grid->Add(new ::Label(this, _L("E-mail or phone number")), 0, wxALIGN_CENTER_VERTICAL);
        m_account = new ::TextInput(this, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, FromDIP(wxSize(300, 28)));
        // TRN Tooltip of the account field in the Creality Cloud (China) sign-in.
        m_account->SetToolTip(_L("Write a phone number with its country code, e.g. +8613800000000."));
        grid->Add(m_account, 1, wxEXPAND);
        grid->Add(new ::Label(this, _L("Password")), 0, wxALIGN_CENTER_VERTICAL);
        m_password = new ::TextInput(this, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, FromDIP(wxSize(300, 28)), wxTE_PASSWORD);
        grid->Add(m_password, 1, wxEXPAND);
        sizer->Add(grid, 0, wxEXPAND | wxALL, FromDIP(15));
        auto* buttons = new DialogButtons(this, {"OK", "Cancel"});
        buttons->GetOK()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { submit(); });
        sizer->Add(buttons, 0, wxEXPAND);
        SetSizerAndFit(sizer);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

protected:
    void on_dpi_changed(const wxRect&) override
    {
        m_account->Rescale();
        m_password->Rescale();
        GetSizer()->SetSizeHints(this);
        Refresh();
    }

private:
    void submit()
    {
        const std::string account  = into_u8(m_account->GetTextCtrl()->GetValue().Trim().Trim(false));
        const std::string password = into_u8(m_password->GetTextCtrl()->GetValue());
        if (account.empty() || password.empty())
            return;
        CC::Session session;
        std::string error;
        int         code = CC::CODE_NETWORK;
        run_busy(this, GetTitle(), _L("Signing in…"),
                 [&] { code = CC::Client::login(CC::Region::China, boost::contains(account, "@") ? 2 : 1, account, password, session, error); });
        if (code == CC::CODE_OK && session.valid()) {
            CC::SessionStore::set(session);
            EndModal(wxID_OK);
            return;
        }
        MessageDialog(this, error.empty() ? _L("Sign-in failed. Check the account and password.") : from_u8(error), GetTitle(), wxOK | wxICON_WARNING)
            .ShowModal();
    }

    ::TextInput* m_account{nullptr};
    ::TextInput* m_password{nullptr};
};

} // namespace

CrealityLoginDialog::CrealityLoginDialog(wxWindow* parent)
    : DPIDialog(parent ? parent : static_cast<wxWindow*>(wxGetApp().mainframe),
                wxID_ANY,
                _L("Sign in to Creality Cloud"),
                wxDefaultPosition,
                wxDefaultSize,
                wxCAPTION | wxCLOSE_BOX)
    , m_state(boost::uuids::to_string(boost::uuids::random_generator()()))
{
    SetBackgroundColour(*wxWHITE);
    SetFont(::Label::Body_14);
    const int width = FromDIP(400);
    auto*     sizer = new wxBoxSizer(wxVERTICAL);

    auto add_text = [this, sizer, width](const wxString& text) {
        auto* label = new ::Label(this, text);
        label->Wrap(width);
        sizer->Add(label, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(15));
        return label;
    };
    add_text(_L("You sign in on Creality's own page in your web browser. Unified Slicer never sees your password."));
    if (CloudAccountSet::adding())
        add_text(_L("If the page shows an account you have already added, choose another account there, or open the link in a private window."));

    auto* row = new wxBoxSizer(wxHORIZONTAL);
    m_open    = new ::Button(this, _L("Open sign-in page"));
    m_open->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_open->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (wxLaunchDefaultBrowser(from_u8(m_page.url)))
            set_status(_L("Waiting for you to sign in in the browser…"));
        else
            set_status(_L("The browser didn't open. Copy the link and open it yourself."));
    });
    row->Add(m_open, 0, wxRIGHT, FromDIP(10));
    m_copy = new ::Button(this, _L("Copy link"));
    m_copy->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_copy->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (!wxTheClipboard->Open())
            return;
        wxTheClipboard->SetData(new wxTextDataObject(from_u8(m_page.url)));
        wxTheClipboard->Close();
        set_status(_L("Link copied. Open it in a browser on this computer."));
    });
    row->Add(m_copy, 0);
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(15));

    m_status = add_text(" ");

    auto* china = new HyperLink(this, _L("My account is on Creality's China server"));
    china->SetFont(::Label::Body_13);
    china->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) { CallAfter([this] { EndModal(RESULT_CHINA); }); });
    sizer->Add(china, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(15));

    sizer->Add(new DialogButtons(this, {"Cancel"}), 0, wxEXPAND);

    if (!start_listening()) {
        m_open->Enable(false);
        m_copy->Enable(false);
        m_status->SetLabel(_L("Sign-in can't start because other programs use the ports it needs on this computer."));
        m_status->Wrap(width);
    }

    SetSizerAndFit(sizer);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
}

bool CrealityLoginDialog::start_listening()
{
    // Runs on the server's thread.
    std::weak_ptr<bool> alive = m_alive;
    m_server.set_request_handler([this, alive, state = m_state](const std::string& url) -> std::shared_ptr<HttpServer::Response> {
        if (!boost::starts_with(url, "/login?") || url_get_param(url, "state") != state)
            return std::make_shared<HttpServer::ResponseNotFound>();
        const std::string code = Http::url_decode(url_get_param(url, "code"));
        if (code.empty())
            return std::make_shared<HttpServer::ResponseNotFound>();
        wxGetApp().CallAfter([this, alive, code] {
            if (!alive.expired()) // the window is destroyed on this thread, so it can't go in between
                finish(code);
        });
        return std::make_shared<HttpServer::ResponseHtml>("<html><head><meta charset=\"utf-8\"></head><body style=\"font-family:sans-serif;margin:32px\"><p>" +
                                                          _u8L("You can close this tab and return to Unified Slicer.") + "</p></body></html>");
    });
    for (const unsigned short port : {18765, 18766, 18767, 28765, 38765}) {
        if (!port_is_free(port))
            continue;
        m_server.set_port(port);
        try {
            m_server.start();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "Creality sign-in: can't listen on port " << port << ": " << e.what();
            continue;
        }
        m_page = CC::browser_sign_in(port, m_state);
        return true;
    }
    return false;
}

void CrealityLoginDialog::finish(const std::string& code)
{
    if (m_exchanging)
        return;
    m_exchanging = true;
    set_status(_L("Signing in…"));
    std::weak_ptr<bool> alive = m_alive;
    std::thread([this, alive, code, redirect_uri = m_page.redirect_uri] {
        CC::Session session;
        std::string error;
        const int   result = CC::Client::login_with_code(code, redirect_uri, session, error);
        wxGetApp().CallAfter([this, alive, result, session, error] {
            if (alive.expired())
                return;
            m_exchanging = false;
            if (result == CC::CODE_OK && session.valid()) {
                CC::SessionStore::set(session);
                EndModal(wxID_OK);
                return;
            }
            BOOST_LOG_TRIVIAL(warning) << "Creality sign-in failed (" << result << "): " << error;
            set_status(result == CC::CODE_NETWORK ? _L("Could not reach Creality Cloud.") :
                                                    _L("Creality didn't accept the sign-in. Open the sign-in page and try again."));
        });
    }).detach();
}

void CrealityLoginDialog::set_status(const wxString& text)
{
    m_status->SetLabel(text);
    m_status->Wrap(FromDIP(400));
    GetSizer()->SetSizeHints(this);
    Layout();
}

void CrealityLoginDialog::on_dpi_changed(const wxRect&)
{
    m_open->Rescale();
    m_copy->Rescale();
    GetSizer()->SetSizeHints(this);
    Refresh();
}

bool CrealityLoginDialog::sign_in(wxWindow* parent)
{
    if (!prepare_sign_in(parent, CREALITY_CLOUD_PROVIDER))
        return false;
    int result = wxID_CANCEL;
    {
        CrealityLoginDialog dlg(parent);
        result = dlg.ShowModal();
    }
    if (result == RESULT_CHINA) {
        CrealityChinaLoginDialog dlg(parent ? parent : static_cast<wxWindow*>(wxGetApp().mainframe));
        result = dlg.ShowModal();
    }
    return result == wxID_OK;
}

}} // namespace Slic3r::GUI
