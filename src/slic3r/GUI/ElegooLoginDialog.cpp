#include "ElegooLoginDialog.hpp"

#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>

#include <wx/button.h>
#include <wx/choice.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/utils.h>
#include <wx/webview.h>

#include "DeviceHub/CloudAccounts.hpp"
#include "DeviceHub/CloudPrinterProvider.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Widgets/WebView.hpp"
#include "libslic3r/AppConfig.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/ElegooCloud.hpp"
#include "slic3r/Utils/Http.hpp"

namespace Slic3r { namespace GUI {

using json = nlohmann::json;

ElegooLoginDialog::ElegooLoginDialog(wxWindow* parent)
    : DPIDialog(parent, wxID_ANY, _L("Sign in to Elegoo"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
{
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    auto* bar = new wxBoxSizer(wxHORIZONTAL);
    bar->Add(new wxStaticText(this, wxID_ANY, _L("Region")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    auto* region = new wxChoice(this, wxID_ANY);
    region->Append(_L("Global"));
    region->Append(_L("Mainland China"));
    region->SetSelection(ElegooCloud::instance().region() == "CN" ? 1 : 0);
    region->Bind(wxEVT_CHOICE, [this, region](wxCommandEvent&) {
        ElegooCloud::instance().set_region(region->GetSelection() == 1 ? "CN" : "global");
        load_page();
    });
    bar->Add(region, 0, wxALIGN_CENTER_VERTICAL);
    bar->AddStretchSpacer();
#ifdef _WIN32
    auto* import = new wxButton(this, wxID_ANY, _L("Use ElegooSlicer sign-in"));
    import->SetToolTip(_L("Copy the Elegoo account that ElegooSlicer is signed in to on this computer."));
    import->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        check_sign_in([](std::string& error) { return ElegooCloud::instance().import_from_elegooslicer(error); },
                      [this](bool ok, const std::string& error) {
                          if (ok)
                              EndModal(wxID_OK);
                          else
                              wxMessageBox(wxString::FromUTF8(error), _L("Sign in to Elegoo"), wxOK | wxICON_WARNING, this);
                      });
    });
    bar->Add(import, 0, wxALIGN_CENTER_VERTICAL);
#endif
    sizer->Add(bar, 0, wxEXPAND | wxALL, FromDIP(10));

    m_browser = WebView::CreateWebView(this, wxEmptyString);
    if (m_browser != nullptr) {
        m_browser->SetUserAgent(wxString::FromUTF8(ElegooCloud::login_user_agent(wxGetApp().dark_mode())));
        // The sign-in is trusted by the top-level page's origin, so a sub-frame must not report one.
        m_frame_token = WebView::AddTopFrameMessageToken(m_browser);
        Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &ElegooLoginDialog::on_script_message, this, m_browser->GetId());
        Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent& e) { WebView::OpenExternalLink(e.GetURL()); }, m_browser->GetId());
        sizer->Add(m_browser, 1, wxEXPAND);
    } else {
        sizer->Add(new wxStaticText(this, wxID_ANY, _L("The web view needed for signing in is not available.")), 1, wxALL, FromDIP(20));
    }
    SetSizer(sizer);
    SetSize(FromDIP(wxSize(500, 760)));
    sizer->SetSizeHints(this);
    SetSize(FromDIP(wxSize(500, 760)));
    CentreOnParent();
    // Deferred, so CreateWebView's queued setup (the "wx" handler the user script above wraps) runs
    // before the first load.
    // Adding an account: the page starts signed out, so it doesn't sign the account in use back in.
    if (m_browser != nullptr)
        m_browser->CallAfter([this, signed_out = CloudAccountSet::adding()] {
            if (signed_out)
                WebView::LoadUrlSignedOut(m_browser, wxString::FromUTF8(ElegooCloud::instance().login_url(wxGetApp().dark_mode(), device_id())));
            else
                load_page();
        });
}

void ElegooLoginDialog::load_page()
{
    if (m_browser != nullptr)
        WebView::LoadUrl(m_browser, wxString::FromUTF8(ElegooCloud::instance().login_url(wxGetApp().dark_mode(), device_id())));
}

// The page and the tokens it issues are tied to a stable device id; keep one per installation.
std::string ElegooLoginDialog::device_id()
{
    AppConfig*  cfg = wxGetApp().app_config;
    std::string id  = cfg->get("vendor_send", "elegoo_device_id");
    if (id.empty()) {
        id = boost::uuids::to_string(boost::uuids::random_generator()());
        cfg->set("vendor_send", "elegoo_device_id", id);
    }
    return id;
}

void ElegooLoginDialog::on_dpi_changed(const wxRect&) { Layout(); }

void ElegooLoginDialog::check_sign_in(std::function<bool(std::string&)> work, std::function<void(bool, const std::string&)> done)
{
    if (m_checking)
        return;
    m_checking                = true;
    std::weak_ptr<bool> alive = m_alive;
    std::thread([this, alive, work = std::move(work), done = std::move(done)] {
        std::string error;
        bool        ok = false;
        try {
            ok = work(error);
        } catch (const std::exception& e) {
            error = e.what();
        }
        wxGetApp().CallAfter([this, alive, ok, error, done] {
            if (alive.expired()) // the window is destroyed on this thread, so it can't go in between
                return;
            m_checking = false;
            done(ok, error);
        });
    }).detach();
}

void ElegooLoginDialog::respond(const wxString& id, const wxString& method, bool ok, const wxString& message)
{
    const json reply = {{"id", id.ToUTF8().data()},
                        {"method", method.ToUTF8().data()},
                        {"type", "response"},
                        {"code", ok ? 0 : -1},
                        {"message", ok ? "success" : message.ToUTF8().data()},
                        {"data", json::object()}};
    WebView::RunScript(m_browser, wxString::FromUTF8("window.HandleStudio && window.HandleStudio(" + reply.dump() + ")"));
}

// The page talks the same small JSON request/response protocol ElegooSlicer's pages use.
void ElegooLoginDialog::on_script_message(wxWebViewEvent& evt)
{
    // A page can send any JSON; a field of the wrong type makes json::value() throw, which must
    // not reach the event loop and end the app.
    try {
        handle_script_message(evt);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Elegoo sign-in: malformed page message ignored: " << e.what();
    }
}

void ElegooLoginDialog::handle_script_message(wxWebViewEvent& evt)
{
    wxString body = evt.GetString();
    if (!WebView::TakeTopFrameMessage(body, m_frame_token))
        return;
    const json msg = json::parse(body.ToUTF8().data(), nullptr, false);
    if (!msg.is_object())
        return;
    const std::string type   = msg.value("type", "request");
    const std::string method = msg.value("method", "");
    const wxString    id     = wxString::FromUTF8(msg.contains("id") && msg["id"].is_string() ? msg["id"].get<std::string>() : "");
    if (type != "request")
        return;
    // The sign-in is accepted from Elegoo's own pages only, not from one the window was led to.
    // The account report can come from any of them, as in ElegooSlicer: the sign-in can finish on
    // another Elegoo host than the login URL, and the tokens reported are checked with Elegoo's API.
    const std::string url = m_browser->GetCurrentURL().utf8_string();
    if (!ElegooCloud::is_elegoo_page(url)) {
        BOOST_LOG_TRIVIAL(warning) << "Elegoo sign-in: message from a foreign page ignored (" << Http::https_host(url) << ")";
        return;
    }
    if (method == "report.userInfo") {
        BOOST_LOG_TRIVIAL(info) << "Elegoo sign-in: account report from " << Http::https_host(url);
        const json params = msg.value("params", json::object());
        check_sign_in([params](std::string& error) { return ElegooCloud::instance().accept_login_report(params, error); },
                      [this, id, method](bool ok, const std::string& error) {
                          respond(id, method, ok, wxString::FromUTF8(error));
                          if (ok) {
                              EndModal(wxID_OK);
                              return;
                          }
                          // Without this the page sits on its loading screen and the window never closes.
                          BOOST_LOG_TRIVIAL(warning) << "Elegoo sign-in not accepted: " << error;
                          wxMessageBox(wxString::FromUTF8(error), _L("Sign in to Elegoo"), wxOK | wxICON_WARNING, this);
                          load_page();
                      });
    } else if (method == "report.ready") {
        respond(id, method, true, {});
        const json event = {{"method", "client.setDeviceId"}, {"type", "event"}, {"data", {{"deviceId", device_id()}}}};
        WebView::RunScript(m_browser, wxString::FromUTF8("window.HandleStudio && window.HandleStudio(" + event.dump() + ")"));
    } else if (method == "report.websiteOpen") {
        respond(id, method, true, {});
        const std::string url = msg.value("params", json::object()).value("url", "");
        if (url.rfind("https://", 0) == 0)
            wxLaunchDefaultBrowser(wxString::FromUTF8(url));
    } else if (method == "reload") {
        respond(id, method, true, {});
        CallAfter([this]() { load_page(); });
    } else {
        respond(id, method, true, {});
    }
}

bool ElegooLoginDialog::sign_in(wxWindow* parent)
{
    if (!prepare_sign_in(parent, ELEGOO_CLOUD_PROVIDER))
        return false;
    ElegooLoginDialog dlg(parent);
    dlg.ShowModal();
    return ElegooCloud::instance().signed_in();
}

}} // namespace Slic3r::GUI
