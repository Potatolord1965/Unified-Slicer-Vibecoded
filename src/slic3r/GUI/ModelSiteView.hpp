#pragma once

#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/string.h>

class wxBitmapButton;
class wxButton;
class wxDialog;
class wxWebView;
class wxWebViewEvent;

namespace Slic3r { namespace GUI {

// One model site of the Home tab (Unlayered Universe, MakerWorld, Nexprint, Snapmaker Space, Thingiverse)
// in its own web view, shown beside the homepage nav column by WebViewPanel::set_model_site. Each site gets its
// own view so switching between them never reloads a page. A view is created the first time its
// tab is opened and never before: every web view runs its own browser processes.
//
// Each site is hosted the way its own slicer hosts it:
//   unlayered   - Unlayered Slicer's Universe tab: its address, plus the subset of its web-app
//                 bridge (window.__slicerBridge, WEB_APP_BRIDGE.md in the Unlayered Slicer
//                 source) the Universe page uses to open models and install printer profiles.
//   makerworld  - Bambu Studio's "Online Models": the /studio/webview page, the Back / Refresh /
//                 Open in browser toolbar above it, the Bambu sign-in carried over through a bind
//                 ticket, and the page's wx commands (makerworld_model_open, ...) handled by the app.
//   nexprint    - ElegooSlicer's "Online Models": its slicer user agent and URL parameters, and its
//                 page protocol (report.* requests, client.* events) with the Elegoo account.
//   snapmaker   - Snapmaker Space, the plain site with the toolbar.
//   thingiverse - the plain site.
// On every site, model files and "Open in slicer" links are imported into the plater.
class ModelSiteView : public wxPanel
{
public:
    ModelSiteView(wxWindow* parent, const std::string& site);
    ~ModelSiteView() override;

    // Ids of the sites, in nav order; and whether `site` is one of them.
    static const std::vector<std::string>& sites();
    static bool is_site(const std::string& site);

    const std::string& site() const { return m_site; }
    // Loads the site's start page. The first call happens when the view is created.
    void load_home();
    // True once the start page has been asked for (on first open).
    bool loaded() const { return m_loaded; }

    // Unlayered account: whether this installation holds a device token, and forgetting it.
    static bool unlayered_signed_in();
    static void unlayered_sign_out();
    // Unlayered: starts the device sign-in; the view then shows its start page signed in.
    void unlayered_start_sign_in();

private:
    wxString home_url() const;
    void     create_toolbar();
    void     update_toolbar();
    void     apply_user_agent();
    // Thingiverse: loads the web link on the clipboard (a sign-in link from an email) in the pane.
    void     open_clipboard_link();

    void on_webview_event(wxWebViewEvent& evt);
    void on_script_message(const std::string& body);
    void handle_script_message(const std::string& body);
    void run_script(const wxString& script);

    // MakerWorld: page commands go to the app's homepage command handler.
    void makerworld_message(const std::string& body);
    // Loads `target` signed in to MakerWorld when the Bambu account is signed in.
    void makerworld_load(const wxString& target);

    // Nexprint: ElegooSlicer's request/response/event protocol.
    void nexprint_message(const nlohmann::json& msg);
    void nexprint_respond(const std::string& id, const std::string& method, int code, const nlohmann::json& data,
                          const std::string& message = "success");
    void nexprint_event(const std::string& method, const nlohmann::json& data);
    // Runs a protocol script only while the page is still a Nexprint page.
    void nexprint_run(const wxString& script);
    nlohmann::json nexprint_user_info() const;
    // Checks the app's Elegoo sign-in with the cloud, renewing it if needed, then answers with it.
    // Opens the Elegoo sign-in when there is none and `ask` is set.
    void nexprint_renew(const std::string& id, const std::string& method, bool ask);

    // Unlayered Universe: the web-app bridge subset.
    bool unlayered_trusted(const wxString& url) const;
    void unlayered_inject_bridge();
    void unlayered_message(const nlohmann::json& msg);
    void unlayered_respond(const std::string& id, const std::string& method, int code, const std::string& message,
                           const nlohmann::json& data = nlohmann::json::object());
    void unlayered_event(const std::string& id, const std::string& method, const nlohmann::json& data);
    void unlayered_open_from_url(const std::string& id, const nlohmann::json& params);
    void unlayered_install_preset(const std::string& id, const nlohmann::json& params);
    void unlayered_select_preset(const std::string& id, const nlohmann::json& params);
    // Unlayered account (Unlayered Slicer's account provider protocol, §2 and §6).
    static bool        is_unlayered_login(const wxString& url);
    static std::string unlayered_login_next(const wxString& url);
    void               unlayered_sign_in(const std::string& next);
    // Loads `next` (a provider path) signed in; `fallback` loads instead when that fails.
    void               unlayered_web_session(const std::string& next, const wxString& fallback);

    std::string m_site;
    wxWebView*  m_browser{nullptr};
    bool        m_loaded{false};
    // Unlayered: per-document bridge token, minted on each load of the trusted origin.
    std::string m_bridge_token;
    // MakerWorld, Nexprint: the token the top frame's messages carry (WebView::AddTopFrameMessageToken).
    std::string m_frame_token;
    bool        m_bridge_busy{false};
    bool        m_signing_in{false};
    wxDialog*   m_sign_in_dialog{nullptr};
    // Cleared on destruction; async downloads check it before touching the view.
    std::shared_ptr<bool> m_alive;

    wxPanel*        m_toolbar{nullptr};
    wxBitmapButton* m_back_btn{nullptr};
    wxBitmapButton* m_refresh_btn{nullptr};
    wxBitmapButton* m_open_browser_btn{nullptr};
    wxButton*       m_open_link_btn{nullptr};
};

}} // namespace Slic3r::GUI
