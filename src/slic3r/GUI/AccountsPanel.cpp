#include "AccountsPanel.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include <wx/colour.h>
#include <wx/dcbuffer.h>
#include <wx/defs.h>
#include <wx/brush.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textdlg.h>
#include <wx/timer.h>

#include "slic3r/GUI/DeviceHub/BambuLiveAccounts.hpp"
#include "slic3r/GUI/DeviceHub/CloudPrinterProvider.hpp"
#include "slic3r/GUI/DeviceHub/DeviceHubPanel.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/ModelSiteView.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/PhoneSignInDialog.hpp"
#include "slic3r/GUI/WebViewDialog.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/SecretBox.hpp"

namespace Slic3r { namespace GUI {

namespace {

constexpr int REFRESH_INTERVAL_MS = 2000;
constexpr int CHECK_SIGN_INS_TICKS = 30; // every minute

// Opens `site` on the Home tab's model-site pane and returns its view.
ModelSiteView* show_model_site(const std::string& site)
{
    wxGetApp().mainframe->select_tab(wxString(TAB_ID_HOME));
    WebViewPanel* home = WebViewPanel::ensure();
    if (home == nullptr)
        return nullptr;
    home->set_model_site(site);
    return home->model_view(site, false);
}

// What each printer service's account is used for, by provider id.
wxString provider_purpose(const std::string& id)
{
    static const std::map<std::string, std::string> purposes = {
        {"bbl", L("Bambu Lab printers and MakerWorld")},
        {"elegoo", L("Elegoo printers and Nexprint")},
        {"creality", L("Creality Cloud printers")},
        {"snapmaker", L("Snapmaker printers")},
        {"anycubic", L("Anycubic printers (Anycubic Cloud)")},
        {"ultimaker", L("UltiMaker printers (Digital Factory)")},
        {"markforged", L("Markforged printers (Eiger)")},
    };
    const auto it = purposes.find(id);
    return it != purposes.end() ? _(it->second) : _L("Printers");
}

// The line from a service down to one of its accounts: a vertical line under the service's brand
// swatch, ending at this row for the last account, and a short line across to the account.
class BranchLine : public wxPanel
{
public:
    BranchLine(wxWindow* parent, const wxColour& colour, bool last)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(parent->FromDIP(32), -1)), m_colour(colour), m_last(last)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) { paint(); });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
            Refresh();
            e.Skip();
        });
    }

private:
    void paint()
    {
        wxAutoBufferedPaintDC dc(this);
        // The tab's own colour, which follows the theme.
        dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        dc.Clear();
        const wxSize size  = GetClientSize();
        const int    width = FromDIP(4); // as wide as the swatch of the service row it hangs from
        const int    mid   = size.y / 2;
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(m_colour));
        const int    top   = mid - width / 2;
        dc.DrawRectangle(0, 0, width, m_last ? top + width : size.y);
        dc.DrawRectangle(0, top, size.x - FromDIP(3), width);
    }

    wxColour m_colour;
    bool     m_last;
};

wxString orca_account_name()
{
    NetworkAgent* agent = wxGetApp().getAgent();
    if (agent == nullptr)
        return {};
    std::shared_ptr<ICloudServiceAgent> cloud = agent->get_cloud_agent(ORCA_CLOUD_PROVIDER);
    if (!cloud || !cloud->is_user_login())
        return {};
    std::string name = cloud->get_user_nickname();
    if (name.empty())
        name = cloud->get_user_name();
    return from_u8(name);
}

} // namespace

AccountsPanel::AccountsPanel(wxWindow* parent)
    : wxScrolledWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL), m_timer(this)
{
    SetBackgroundColour(*wxWHITE);
    SetScrollRate(0, FromDIP(10));
    CloudPrinterProviders::register_builtin();

    auto* outer = new wxBoxSizer(wxVERTICAL);
    auto* header = new wxBoxSizer(wxHORIZONTAL);
    auto* title  = new wxStaticText(this, wxID_ANY, _L("Accounts"));
    title->SetFont(Label::Head_18);
    header->Add(title, 0, wxALIGN_CENTER_VERTICAL);
    header->AddStretchSpacer();
    // Syncs the printer-service accounts with the Unified Monitor phone app, with one QR scan.
    m_phone_button = new Button(this, _L("Sync accounts"));
    m_phone_button->SetMinSize(wxSize(FromDIP(100), -1));
    m_phone_button->SetStyle(ButtonStyle::Regular, ButtonType::Window);
    m_phone_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        PhoneSignInDialog dlg(this);
        dlg.ShowModal();
    });
    header->Add(m_phone_button, 0, wxALIGN_CENTER_VERTICAL);
    outer->Add(header, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(24));
    auto* intro = new wxStaticText(this, wxID_ANY, _L("Every account Unified Slicer signs in to. Each one is separate: signing out of one leaves the others signed in."));
    intro->SetFont(Label::Body_13);
    intro->SetForegroundColour(wxColour("#6B6B6B"));
    outer->Add(intro, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    if (!SecretBox::can_encrypt()) {
        auto* plain = new wxStaticText(this, wxID_ANY,
                                       _L("This computer has no keychain, so sign-ins are saved unencrypted, in files only your user account can open."));
        plain->SetFont(Label::Body_13);
        plain->SetForegroundColour(wxColour("#B26A00"));
        outer->Add(plain, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    }

    m_list = new wxBoxSizer(wxVERTICAL);
    outer->Add(m_list, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(24));
    SetSizer(outer);

    Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (++m_ticks >= CHECK_SIGN_INS_TICKS)
            check_sign_ins();
        update_rows();
    }, m_timer.GetId());
    m_listener = CloudPrinterProviders::listen([this](const std::string& provider_id) {
        if (provider_id.empty() && m_busy == 0)
            rebuild();
        else
            update_rows();
    });
    rebuild();
}

AccountsPanel::~AccountsPanel() { CloudPrinterProviders::unlisten(m_listener); }

bool AccountsPanel::Show(bool show)
{
    const bool changed = wxScrolledWindow::Show(show);
    // Sign-ins finish in their own windows, so the list follows them while it is in view.
    if (show) {
        // Also before a phone sync hands the sign-ins over.
        check_sign_ins();
        update_rows();
        m_timer.Start(REFRESH_INTERVAL_MS);
    } else {
        m_timer.Stop();
    }
    return changed;
}

void AccountsPanel::check_sign_ins()
{
    m_ticks = 0;
    // With saved accounts, also while the service itself is signed out: they are asked one by one.
    for (const CloudPrinterProviderPtr& p : CloudPrinterProviders::all())
        if (p->has_account() && p->is_available() && (p->is_logged_in() || !p->accounts().empty()))
            p->refresh_printers([](std::vector<CloudPrinter>, wxString) {});
}

void AccountsPanel::rebuild()
{
    Freeze();
    m_list->Clear(true);
    m_rows.clear();

    add_section(_L("Printer services"));
    for (const CloudPrinterProviderPtr& p : CloudPrinterProviders::all()) {
        if (!p->has_account())
            continue;
        std::weak_ptr<CloudPrinterProvider> wp = p;
        Row row;
        row.name               = p->display_name();
        row.purpose            = provider_purpose(p->id());
        row.brand              = p->brand_colour();
        row.signed_in          = [wp] { auto s = wp.lock(); return s && s->is_logged_in() && !s->sign_in_refused(); };
        row.account            = [wp] { auto s = wp.lock(); return s ? s->account_name() : wxString(); };
        row.sign_in            = [wp](wxWindow* parent) { if (auto s = wp.lock()) s->sign_in(parent); };
        row.sign_out           = [wp] { if (auto s = wp.lock()) s->sign_out(); };
        row.available          = [wp] { auto s = wp.lock(); return s && s->is_available(); };
        row.unavailable_reason = [wp] { auto s = wp.lock(); return s ? s->unavailable_reason() : wxString(); };
        row.install            = [wp](wxWindow* parent) { if (auto s = wp.lock()) s->install_or_enable(parent); };
        row.has_accounts       = true;
        if (!p->supports_multiple_accounts()) {
            const Row service = row;
            add_row(std::move(row));
            add_single_account(service);
            continue;
        }

        // Several accounts: the service row adds one, and each account has a row of its own. Saved
        // accounts are listed while the service's own sign-in is gone too (an expired token), so
        // they can still be logged out of.
        const std::vector<CloudAccountInfo> accounts = p->accounts();
        row.signed_in   = [wp] { auto s = wp.lock(); return s && (s->is_logged_in() || !s->accounts().empty()); };
        row.add_account = [wp](wxWindow* parent) { if (auto s = wp.lock()) s->add_account(parent); };
        // Bambu Lab's plug-in connects one account; Open Bambu Networking connects them all.
        if (p->id() == BBL_CLOUD_PROVIDER && BambuLiveAccounts::available())
            row.extras.push_back({[wp] {
                                      auto s = wp.lock();
                                      if (!s || !s->is_available() || !s->is_logged_in())
                                          return wxString();
                                      if (BambuLiveAccounts::loaded())
                                          return _L("Use Bambu plug-in");
                                      return s->accounts().size() > 1 ? _L("Keep all live") : wxString();
                                  },
                                  [](wxWindow* parent) {
                                      if (BambuLiveAccounts::loaded())
                                          BambuLiveAccounts::restore(parent);
                                      else
                                          BambuLiveAccounts::install(parent);
                                  }});
        add_row(std::move(row));
        for (size_t n = 0; n < accounts.size(); ++n) {
            const CloudAccountInfo& a = accounts[n];
            Row acc;
            acc.name   = a.label;
            acc.brand  = p->brand_colour();
            acc.branch = n + 1 == accounts.size() ? Row::Branch::Last : Row::Branch::Middle;
            // Every account is used at once: nothing to switch to, only to log out of. A service whose
            // own code takes one account at a time (Bambu's plug-in) is switched to a printer's account
            // when that printer is opened.
            acc.sign_out  = [wp, key = a.key] { if (auto s = wp.lock()) s->sign_out(key); };
            // Read when shown, so a switch on the Device tab shows without a rebuild.
            auto info = [wp, key = a.key]() -> CloudAccountInfo {
                if (auto s = wp.lock())
                    for (const CloudAccountInfo& i : s->accounts())
                        if (i.key == key)
                            return i;
                return {};
            };
            // The service may have ended the sign-in (expired, or renewed on another device).
            acc.signed_in = [info] { return info().signed_in; };
            acc.sign_in   = [wp, info](wxWindow* parent) {
                auto s = wp.lock();
                if (!s)
                    return;
                // Another account in use is set aside first, so that it stays signed in.
                if (s->is_logged_in() && !info().active)
                    s->add_account(parent);
                else
                    s->sign_in(parent);
            };
            acc.signed_in_status = [info] {
                const CloudAccountInfo i = info();
                if (!i.enabled)
                    return _L("Off: its printers are hidden");
                // TRN %1% is the name of a signed-in account.
                return i.has_nickname ? format_wxstr(_L("Signed in as %1%"), i.service_name) : _L("Signed in");
            };
            acc.extras.push_back({[] { return _L("Rename"); }, [wp, info](wxWindow* parent) {
                                      auto s = wp.lock();
                                      if (!s)
                                          return;
                                      const CloudAccountInfo i = info();
                                      // TRN %1% is the account's own name at the service, e.g. an e-mail address.
                                      wxTextEntryDialog dlg(parent, format_wxstr(_L("Name for %1%, such as \"Work\". Leave it empty to use the account's own name."), i.service_name),
                                                            _L("Rename account"), i.has_nickname ? i.label : wxString());
                                      if (dlg.ShowModal() == wxID_OK)
                                          s->rename_account(i.key, dlg.GetValue());
                                  }});
            // The last account that is on can't be turned off: log out of it instead.
            acc.extras.push_back({[wp, info] {
                                      const CloudAccountInfo i = info();
                                      if (!i.enabled)
                                          return _L("Turn on");
                                      auto s = wp.lock();
                                      int  on = 0;
                                      if (s)
                                          for (const CloudAccountInfo& o : s->accounts())
                                              on += o.enabled ? 1 : 0;
                                      return on > 1 ? _L("Turn off") : wxString();
                                  },
                                  [wp, info](wxWindow* parent) {
                                      auto s = wp.lock();
                                      if (!s)
                                          return;
                                      const CloudAccountInfo i = info();
                                      if (!s->set_account_enabled(i.key, !i.enabled) && i.enabled && i.active)
                                          // TRN %1% is a printer service such as "Bambu Lab".
                                          MessageDialog(parent, format_wxstr(_L("Could not switch to another %1% account. Sign in to it again, then try again."), s->display_name()),
                                                        s->display_name(), wxOK | wxICON_WARNING)
                                              .ShowModal();
                                  }});
            // While signed in the main button logs out.
            acc.extras.push_back({[info] { return info().signed_in ? wxString() : _L("Remove"); },
                                  [sign_out = acc.sign_out](wxWindow*) { sign_out(); }});
            add_row(std::move(acc));
        }
    }

    add_section(_L("Model sites"));
    {
        Row row;
        row.name      = "Unlayered Universe";
        row.purpose   = _L("Unlayered account, for Universe on the Home tab");
        row.signed_in = [] { return ModelSiteView::unlayered_signed_in(); };
        row.sign_in   = [](wxWindow*) {
            if (ModelSiteView* view = show_model_site("unlayered"))
                view->unlayered_start_sign_in();
        };
        row.sign_out = [] {
            ModelSiteView::unlayered_sign_out();
            if (WebViewPanel* home = WebViewPanel::if_built())
                if (ModelSiteView* view = home->model_view("unlayered", false); view != nullptr && view->loaded())
                    view->load_home();
        };
        add_row(std::move(row));
    }
    // MakerWorld and Nexprint sign in with the printer service's account, as in their own slicers.
    const std::pair<const char*, const char*> shared[] = {{"MakerWorld", "bbl"}, {"Nexprint", "elegoo"}};
    for (const auto& [site, provider_id] : shared) {
        CloudPrinterProviderPtr p = CloudPrinterProviders::get(provider_id);
        if (!p)
            continue;
        std::weak_ptr<CloudPrinterProvider> wp = p;
        Row row;
        row.name = site;
        // TRN %1% is a printer brand whose account a model site signs in with, e.g. "Bambu Lab".
        row.purpose            = format_wxstr(_L("Uses your %1% account"), p->display_name());
        row.brand              = p->brand_colour();
        row.signed_in          = [wp] { auto s = wp.lock(); return s && s->is_logged_in(); };
        row.account            = [wp] { auto s = wp.lock(); return s ? s->account_name() : wxString(); };
        // Logged out of on the service's own row: here it would log out of one of its accounts.
        row.sign_in            = [wp](wxWindow* parent) { if (auto s = wp.lock()) s->sign_in(parent); };
        row.available          = [wp] { auto s = wp.lock(); return s && s->is_available(); };
        row.unavailable_reason = [wp] { auto s = wp.lock(); return s ? s->unavailable_reason() : wxString(); };
        row.install            = [wp](wxWindow* parent) { if (auto s = wp.lock()) s->install_or_enable(parent); };
        add_row(std::move(row));
    }
    {
        Row row;
        row.name         = "Snapmaker Space";
        row.purpose      = _L("Signs in on its own page on the Home tab");
        row.action_label = _L("Open");
        row.sign_in      = [](wxWindow*) { show_model_site("snapmaker"); };
        add_row(std::move(row));
    }
    {
        Row row;
        row.name         = "Thingiverse";
        row.purpose      = _L("Signs in on its own page on the Home tab");
        row.action_label = _L("Open");
        row.sign_in      = [](wxWindow*) { show_model_site("thingiverse"); };
        add_row(std::move(row));
    }

    add_section(_L("Slicer"));
    {
        Row row;
        row.name      = "OrcaCloud";
        row.purpose   = _L("Sync of your own presets");
        row.signed_in = [] { return wxGetApp().getAgent() != nullptr && wxGetApp().is_user_login(ORCA_CLOUD_PROVIDER); };
        row.account   = [] { return orca_account_name(); };
        row.sign_in   = [](wxWindow*) { wxGetApp().request_login(true, ORCA_CLOUD_PROVIDER); };
        row.sign_out  = [] { wxGetApp().request_user_logout(ORCA_CLOUD_PROVIDER, true); };
        row.available = [] { return wxGetApp().getAgent() != nullptr; };
        row.unavailable_reason = [] { return _L("Not available while the app's network features are off."); };
        row.has_accounts       = true;
        const Row service      = row;
        add_row(std::move(row));
        add_single_account(service);
    }

    m_accounts_shown = accounts_signature();
    update_rows();
    FitInside();
    Layout();
    Thaw();
}

std::string AccountsPanel::accounts_signature() const
{
    std::string sig;
    for (const CloudPrinterProviderPtr& p : CloudPrinterProviders::all())
        if (p->has_account() && p->supports_multiple_accounts())
            for (const CloudAccountInfo& a : p->accounts())
                sig += p->id() + "/" + a.key + into_u8(a.label) + "\n";
    return sig;
}

void AccountsPanel::add_section(const wxString& title)
{
    auto* label = new wxStaticText(this, wxID_ANY, title);
    label->SetFont(Label::Head_14);
    m_list->Add(label, 0, wxTOP | wxBOTTOM, FromDIP(8));
    m_list->AddSpacer(FromDIP(4));
}

void AccountsPanel::add_row(Row row)
{
    const size_t index   = m_rows.size();
    const bool   account = row.branch != Row::Branch::None;
    // Brand colour; the app's grey for accounts without one.
    const wxColour brand = row.brand.IsOk() ? row.brand : wxColour("#9E9E9E");

    auto* line = new wxBoxSizer(wxHORIZONTAL);
    if (account) {
        line->Add(new BranchLine(this, brand, row.branch == Row::Branch::Last), 0, wxEXPAND);
        row.name_text = new wxStaticText(this, wxID_ANY, row.name, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
        row.name_text->SetFont(Label::Body_13);
        // Its status lines up with the service rows' (swatch, gap and names: 316 DIP).
        row.name_text->SetMinSize(wxSize(FromDIP(276), -1));
        row.name_text->SetMaxSize(wxSize(FromDIP(276), -1));
        row.name_text->SetToolTip(row.name);
        line->Add(row.name_text, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
    } else {
        auto* swatch = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(4), FromDIP(36)));
        swatch->SetBackgroundColour(brand);
        line->Add(swatch, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));

        auto* names = new wxBoxSizer(wxVERTICAL);
        row.name_text = new wxStaticText(this, wxID_ANY, row.name);
        row.name_text->SetFont(Label::Head_13);
        auto* purpose = new wxStaticText(this, wxID_ANY, row.purpose);
        purpose->SetFont(Label::Body_12);
        purpose->SetForegroundColour(wxColour("#6B6B6B"));
        names->Add(row.name_text, 0, wxBOTTOM, FromDIP(2));
        names->Add(purpose, 0);
        names->SetMinSize(wxSize(FromDIP(300), -1));
        line->Add(names, 0, wxALIGN_CENTER_VERTICAL);
    }

    row.status = new wxStaticText(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(260), -1), wxST_ELLIPSIZE_END);
    row.status->SetFont(Label::Body_13);
    line->Add(row.status, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(16));
    line->AddStretchSpacer();

    row.button = new Button(this, row.action_label.empty() ? _L("Sign in") : row.action_label);
    row.button->SetMinSize(wxSize(FromDIP(100), -1));
    row.button->Bind(wxEVT_BUTTON, [this, index](wxCommandEvent&) {
        if (index >= m_rows.size())
            return;
        // Sign-ins run modal windows, whose event loop may deliver a refresh: no rebuild meanwhile,
        // it would destroy this button under its own handler.
        ++m_busy;
        Row& r = m_rows[index];
        if (r.available && !r.available()) {
            if (r.install)
                r.install(this);
        } else if (r.signed_in && r.signed_in()) {
            if (r.add_account)
                r.add_account(this);
            else if (r.sign_out)
                r.sign_out();
        } else if (r.sign_in) {
            r.sign_in(this);
        }
        --m_busy;
        // The rows may have been rebuilt meanwhile (a provider list change).
        CallAfter([this] { update_rows(); });
    });
    for (size_t e = 0; e < row.extras.size(); ++e) {
        auto* extra = new Button(this, row.extras[e].label());
        extra->SetMinSize(wxSize(FromDIP(100), -1));
        extra->SetStyle(ButtonStyle::Regular, ButtonType::Window);
        extra->Bind(wxEVT_BUTTON, [this, index, e](wxCommandEvent&) {
            ++m_busy;
            if (index < m_rows.size() && e < m_rows[index].extras.size())
                m_rows[index].extras[e].action(this);
            --m_busy;
            CallAfter([this] { update_rows(); });
        });
        line->Add(extra, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
        row.extras[e].button = extra;
    }
    // The main button (Sign in, Add account, Log out) last, where every row has it.
    line->Add(row.button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(row.extras.empty() ? 16 : 8));
    // Account rows have their spacing inside the row, so their branch lines join up.
    if (account)
        line->SetMinSize(wxSize(-1, FromDIP(44)));

    // A service row sits on its accounts' branches; a gap only above it.
    m_list->Add(line, 0, wxEXPAND | (account ? 0 : wxTOP), account ? 0 : FromDIP(12));
    row.line = line;
    m_rows.push_back(std::move(row));
}

void AccountsPanel::add_single_account(const Row& service)
{
    Row acc;
    acc.brand  = service.brand;
    acc.branch = Row::Branch::Last;
    acc.visible = [signed_in = service.signed_in, available = service.available] {
        return (!available || available()) && signed_in && signed_in();
    };
    acc.signed_in = service.signed_in;
    acc.title     = [account = service.account] {
        const wxString name = account ? account() : wxString();
        return name.empty() ? _L("Signed in") : name;
    };
    acc.signed_in_status = [] { return wxString(); };
    acc.sign_out         = service.sign_out;
    add_row(std::move(acc));
}

void AccountsPanel::update_rows()
{
    // An account was added, switched to or logged out of: its rows come and go.
    if (m_busy == 0 && accounts_signature() != m_accounts_shown) {
        rebuild();
        return;
    }
    bool changed = false;
    for (Row& row : m_rows) {
        const wxString before = row.shown;
        update_row(row);
        changed |= row.shown != before;
    }
    if (changed) {
        FitInside();
        Layout();
    }
}

void AccountsPanel::update_row(Row& row)
{
    const bool     visible = !row.visible || row.visible();
    const wxString title   = visible && row.title ? row.title() : row.name;
    wxString       status, label;
    bool           primary = false;
    if (!visible) {
        // Nothing else shown.
    } else if (row.available && !row.available()) {
        status  = row.unavailable_reason ? row.unavailable_reason() : _L("Not available");
        label   = row.install ? _L("Install") : wxString();
        primary = true;
    } else if (!row.signed_in) {
        label = row.action_label;
    } else if (row.signed_in()) {
        const wxString name = row.account ? row.account() : wxString();
        // A service with account rows shows its accounts there.
        if (!row.has_accounts)
            // TRN %1% is the name of a signed-in account.
            status = row.signed_in_status ? row.signed_in_status() : name.empty() ? _L("Signed in") : format_wxstr(_L("Signed in as %1%"), name);
        label = row.add_account ? _L("Add account") : row.has_accounts || !row.sign_out ? wxString() : _L("Log out");
    } else {
        status  = _L("Not signed in");
        label   = _L("Sign in");
        primary = true;
    }

    wxString extras;
    for (const Row::Extra& e : row.extras)
        extras += "\n" + (visible ? e.label() : wxString());
    const wxString shown = wxString(visible ? "1" : "0") + title + "\n" + status + "\n" + label + (primary ? "1" : "0") + extras;
    if (shown == row.shown)
        return;
    row.shown = shown;
    if (row.visible)
        m_list->Show(row.line, visible);
    if (!visible)
        return;
    if (row.title) {
        row.name_text->SetLabel(title);
        row.name_text->SetToolTip(title);
    }
    for (Row::Extra& e : row.extras) {
        const wxString extra_label = e.label();
        e.button->Show(!extra_label.empty());
        e.button->SetLabel(extra_label);
    }

    row.status->SetLabel(status);
    row.status->SetToolTip(status);
    row.button->Show(!label.empty());
    row.button->SetLabel(label);
    if (primary)
        style_primary(row.button, ButtonType::Window, row.brand);
    else
        row.button->SetStyle(ButtonStyle::Regular, ButtonType::Window);
}

void AccountsPanel::msw_rescale()
{
    m_phone_button->SetMinSize(wxSize(FromDIP(100), -1));
    m_phone_button->Rescale();
    // Every row's sizes are in DIPs: build them again, unless a button's sign-in is still running.
    if (m_busy == 0)
        rebuild();
    else
        Layout();
}

void AccountsPanel::on_sys_color_changed()
{
    for (Row& row : m_rows)
        row.shown.clear();
    update_rows();
    Refresh();
}

}} // namespace Slic3r::GUI
