#include "PhoneSignInDialog.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <wx/bitmap.h>
#include <wx/colour.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/image.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>
#include <qrcodegen.hpp>

#include "slic3r/GUI/DeviceHub/CloudAccounts.hpp"
#include "slic3r/GUI/DeviceHub/CloudPrinterProvider.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/PhoneSignIn.hpp"
#include "libslic3r/AppConfig.hpp"

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr std::chrono::seconds CODE_LIFETIME{180};
constexpr int                  QR_SIZE_DIP = 240;

struct Offer
{
    json                  accounts = json::array();
    std::vector<wxString> included;
    std::vector<wxString> missing;
};

wxString account_line(const CloudPrinterProvider& service, const wxString& account)
{
    return account.empty() ? service.display_name() : service.display_name() + " (" + account + ")";
}

// The printer-service sign-ins this computer has, in the shape the phone app reads (one object per
// account, "service" naming it). Model sites sign in with cookies in their own pages, which stay here.
Offer collect()
{
    Offer o;
    for (const CloudPrinterProviderPtr& p : CloudPrinterProviders::all()) {
        // Signed out, the accounts still saved hold sign-ins the service no longer takes.
        // A service the phone has no client for (Anycubic) is left out, not reported as expired.
        if (!PhoneSignIn::has_phone_client(p->id()) || !p->supports_multiple_accounts() || !p->is_logged_in())
            continue;
        for (const SavedCloudAccount& a : p->account_set()->accounts()) {
            json account = a.expired ? json() : PhoneSignIn::to_phone({p->id(), a.key, a.display_name(), a.data});
            // An expired sign-in is left out, so the phone sends its own to this account if it has one.
            // One saved without tokens was refused too; marking it lets the phone's replace it.
            if (a.expired || (account.is_null() && p->id() != BBL_CLOUD_PROVIDER)) {
                p->account_set()->set_expired(a.key, a.data, true);
                // TRN %1% is a printer service and account, e.g. "Elegoo (me@example.com)".
                o.missing.push_back(format_wxstr(_L("%1%: the sign-in expired. Your phone can renew it if it is signed in to this account."),
                                                 account_line(*p, from_u8(a.display_name()))));
                continue;
            }
            if (!account.is_null()) {
                o.accounts.push_back(std::move(account));
                o.included.push_back(account_line(*p, from_u8(a.display_name())));
            } else {
                // TRN Shown in the account sync window for a Bambu Lab sign-in made before this feature existed.
                o.missing.push_back(_L("Bambu Lab: sign out and back in on this computer once, then make a new code."));
            }
        }
    }
    return o;
}

wxString join_lines(const std::vector<wxString>& lines)
{
    wxString out;
    for (const wxString& l : lines)
        out += (out.empty() ? "" : "\n") + l;
    return out;
}

} // namespace

PhoneSignInDialog::PhoneSignInDialog(wxWindow* parent)
    : DPIDialog(parent, wxID_ANY, _L("Sync accounts with your phone"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX), m_timer(this)
{
    SetBackgroundColour(*wxWHITE);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    const int pad = FromDIP(20);

    auto* intro = new wxStaticText(this, wxID_ANY,
                                   _L("Scan this code with the Unified Monitor app. This computer and your phone each get the accounts they don't have yet. "
                                      "Your phone must be on the same Wi-Fi as this computer."));
    intro->SetFont(Label::Body_13);
    intro->Wrap(FromDIP(360));
    sizer->Add(intro, 0, wxLEFT | wxRIGHT | wxTOP, pad);
#ifdef _WIN32
    auto* firewall = new wxStaticText(this, wxID_ANY, _L("If Windows asks, allow Unified Slicer on private networks."));
    firewall->SetFont(Label::Body_12);
    firewall->SetForegroundColour(wxColour("#6B6B6B"));
    firewall->Wrap(FromDIP(360));
    sizer->Add(firewall, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
#endif

    m_qr = new wxStaticBitmap(this, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxSize(FromDIP(QR_SIZE_DIP), FromDIP(QR_SIZE_DIP)));
    sizer->Add(m_qr, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP | wxBOTTOM, pad);

    m_status = new wxStaticText(this, wxID_ANY, wxString(), wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL);
    m_status->SetFont(Label::Head_13);
    sizer->Add(m_status, 0, wxEXPAND | wxLEFT | wxRIGHT, pad);

    m_included = new wxStaticText(this, wxID_ANY, wxString());
    m_included->SetFont(Label::Body_13);
    sizer->Add(m_included, 0, wxLEFT | wxRIGHT | wxTOP, pad);
    m_missing = new wxStaticText(this, wxID_ANY, wxString());
    m_missing->SetFont(Label::Body_12);
    m_missing->SetForegroundColour(wxColour("#6B6B6B"));
    sizer->Add(m_missing, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(6));

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    buttons->AddStretchSpacer();
    m_new_code = new Button(this, _L("New code"));
    m_new_code->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_new_code->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { new_code(); });
    buttons->Add(m_new_code, 0, wxRIGHT, FromDIP(8));
    auto* close = new Button(this, _L("Close"));
    close->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CLOSE); });
    buttons->Add(close, 0);
    sizer->Add(buttons, 0, wxEXPAND | wxALL, pad);

    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { update_status(); }, m_timer.GetId());
    new_code();
    SetSizerAndFit(sizer);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
}

PhoneSignInDialog::~PhoneSignInDialog()
{
    m_timer.Stop();
    m_server.stop();
}

void PhoneSignInDialog::new_code()
{
    m_server.stop();
    m_qr_text.clear();
    Offer offer = collect();
    // TRN Heading of a list of accounts, in the window that syncs accounts with a phone.
    m_included->SetLabel(offer.included.empty() ? _L("This computer isn't signed in to any printer service yet. It gets the accounts on your phone.") :
                                                  _L("On this computer:") + "\n" + join_lines(offer.included));
    m_included->Wrap(FromDIP(360));
    set_note(offer.missing);

    // "sync" tells the phone app that this computer takes accounts back.
    json        payload = {{"v", 1}, {"sync", 1}, {"computer", into_u8(wxGetHostName())}, {"accounts", std::move(offer.accounts)}};
    std::string text    = payload.dump();
    std::string error;
    if (m_server.start(text, CODE_LIFETIME, error))
        m_qr_text = m_server.qr_text();
    else
        BOOST_LOG_TRIVIAL(warning) << "PhoneSignIn: could not offer sign-ins: " << error;
    std::fill(text.begin(), text.end(), '\0');
    m_deadline = std::chrono::steady_clock::now() + CODE_LIFETIME;
    show_qr(m_qr_text);
    update_status();
    if (m_server.state() == PhoneSignIn::Server::State::Waiting)
        m_timer.Start(500);
    Layout();
    Fit();
}

void PhoneSignInDialog::set_note(const std::vector<wxString>& lines)
{
    m_missing->SetLabel(join_lines(lines));
    m_missing->Wrap(FromDIP(360));
    m_missing->Show(!lines.empty());
}

// Saves the accounts the phone sent, which the person picked there. Accounts already here keep
// their own sign-in.
void PhoneSignInDialog::add_received()
{
    std::string                                   text     = m_server.take_received();
    const std::vector<PhoneSignIn::SyncedAccount> accounts = PhoneSignIn::from_phone(text);
    std::fill(text.begin(), text.end(), '\0');

    std::vector<wxString>       added, problems;
    std::map<std::string, bool> allowed; // by service: turned off ones take no sign-ins
    const bool                  china = wxGetApp().app_config != nullptr && wxGetApp().app_config->get_country_code() == "CN";
    for (const PhoneSignIn::SyncedAccount& a : accounts) {
        const CloudPrinterProviderPtr p = CloudPrinterProviders::get(a.provider);
        if (!p || !p->supports_multiple_accounts())
            continue;
        if (allowed.count(a.provider) == 0) {
            allowed[a.provider] = p->is_available() && prepare_sign_in(this, a.provider);
            if (!p->is_available())
                problems.push_back(p->unavailable_reason());
        }
        if (!allowed[a.provider])
            continue;
        const wxString line = account_line(*p, from_u8(a.label));
        // Bambu's plug-in signs in to the servers of the region the app is set to only.
        const bool other_region = a.provider == BBL_CLOUD_PROVIDER && (a.data.value("region", std::string()) == "CN") != china;
        const auto result = other_region ? CloudAccountSet::ImportResult::Failed : p->account_set()->import_account(a.key, a.label, a.data);
        if (result == CloudAccountSet::ImportResult::Added)
            added.push_back(line);
        else if (result == CloudAccountSet::ImportResult::Failed)
            // TRN %1% is a printer service and account, e.g. "Elegoo (me@example.com)".
            problems.push_back(format_wxstr(_L("%1%: could not sign in on this computer. Sign in to it on the Accounts tab."), line));
        CloudPrinterProviders::notify_changed(a.provider);
    }
    // TRN Heading of a list of accounts, after a phone sent them to this computer.
    m_included->SetLabel(added.empty() ? _L("No new accounts for this computer.") : _L("Added to this computer:") + "\n" + join_lines(added));
    m_included->Wrap(FromDIP(360));
    set_note(problems);
}

void PhoneSignInDialog::update_status()
{
    using State = PhoneSignIn::Server::State;
    const State state = m_server.state();
    wxString    status;
    bool        done = true;
    switch (state) {
    case State::Waiting: {
        const auto left = std::max<long long>(0, std::chrono::duration_cast<std::chrono::seconds>(m_deadline - std::chrono::steady_clock::now()).count());
        // TRN %1% is minutes, %2% seconds (two digits) until the QR code expires.
        status = format_wxstr(_L("Waiting for your phone. Code expires in %1%:%2%"), left / 60, wxString::Format("%02lld", left % 60));
        done   = false;
        break;
    }
    case State::Delivered:
        // TRN %1% is the network address of the device that fetched the sign-ins, e.g. "192.168.1.23".
        status = format_wxstr(_L("Connected to the device at %1%. Finish on your phone."), m_server.delivered_to());
        done   = false;
        break;
    case State::Unanswered: status = _L("Your phone sent no accounts back. Make a new code to try again."); break;
    case State::Received:
        // Before the accounts are added: that may open message windows, whose event loop runs this timer.
        m_timer.Stop();
        add_received();
        status = _L("Accounts synced.");
        break;
    case State::Expired: status = _L("This code expired. Make a new one to try again."); break;
    case State::Failed: status = _L("This code stopped working. Make a new one."); break;
    case State::Idle:
        status = _L("Couldn't share on the network. Check that this computer is on Wi-Fi or Ethernet.");
        break;
    }
    if (done)
        m_timer.Stop();
    if (state != State::Waiting && m_qr->IsShown()) {
        show_qr({});
        Layout();
        Fit();
    }
    // Also while the phone has the accounts: it may never answer (an older app, or the person left the screen).
    const bool offer_new = state != State::Waiting && state != State::Received;
    if (m_new_code->IsShown() != offer_new) {
        m_new_code->Show(offer_new);
        Layout();
        Fit();
    }
    if (m_status->GetLabel() != status) {
        m_status->SetLabel(status);
        Layout();
        if (state == State::Received)
            Fit();
    }
}

void PhoneSignInDialog::show_qr(const std::string& text)
{
    const int side = FromDIP(QR_SIZE_DIP);
    if (text.empty()) {
        m_qr->SetBitmap(wxNullBitmap);
        m_qr->SetMinSize(wxSize(side, side));
        m_qr->Hide();
        return;
    }
    const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    // Dark modules on white with the standard four-module quiet zone, in light and dark mode alike:
    // phone scanners expect that contrast.
    const int modules = qr.getSize() + 8;
    const int scale   = std::max(1, side / modules);
    const int px      = modules * scale;
    wxImage   img(px, px);
    img.SetRGB(wxRect(0, 0, px, px), 255, 255, 255);
    for (int y = 0; y < qr.getSize(); ++y)
        for (int x = 0; x < qr.getSize(); ++x)
            if (qr.getModule(x, y))
                img.SetRGB(wxRect((x + 4) * scale, (y + 4) * scale, scale, scale), 0, 0, 0);
    m_qr->SetBitmap(wxBitmap(img));
    m_qr->SetMinSize(wxSize(px, px));
    m_qr->Show();
}

void PhoneSignInDialog::on_dpi_changed(const wxRect&)
{
    show_qr(m_server.state() == PhoneSignIn::Server::State::Waiting ? m_qr_text : std::string());
    Layout();
    Fit();
}

}} // namespace Slic3r::GUI
