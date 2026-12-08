#include "WebViewDialog.hpp"

#include "CloudProvider.hpp"
#include "I18N.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "libslic3r_version.h"

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <utility>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/GUI.hpp"
#include "libslic3r/Utils.hpp"
#include <wx/log.h>
#include "libslic3r/Config.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "Plater.hpp"
#include "ModelSiteView.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/OtherSlicerImport.hpp"
#include "libslic3r/ProjectLibrary.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/format.hpp"
#include <boost/algorithm/string/trim.hpp>
#include <exception>
#include <thread>
#include <vector>
#include <wx/app.h>
#include <wx/base64.h>
#include <wx/datetime.h>
#include <wx/defs.h>
#include <wx/dirdlg.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <sstream>
#include <string>
#include <nlohmann/json.hpp>
#include <functional>
#include <cstddef>
#include <wx/dialog.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/textctrl.h>
#include <wx/toolbar.h>
#include <wx/textdlg.h>
#include <wx/toplevel.h>
#include <wx/url.h>
#include <wx/uri.h>
#include <wx/webview.h>
#include <boost/algorithm/string/predicate.hpp>
#include "slic3r/Utils/Http.hpp"
#include <wx/menu.h>
#include <wx/button.h>

#include <slic3r/GUI/Widgets/WebView.hpp>
#include <slic3r/GUI/Widgets/WebViewHostDialog.hpp>
#include <wx/webview.h>
#include <wx/utils.h>
#include <wx/window.h>

#ifdef __linux__
#include <webkit2/webkit2.h>
#endif
#include <wx/infobar.h>

namespace pt = boost::property_tree;
using json = nlohmann::json;

namespace Slic3r {
namespace GUI {
    wxDECLARE_EVENT(EVT_RESPONSE_MESSAGE, wxCommandEvent);

    wxDEFINE_EVENT(EVT_RESPONSE_MESSAGE, wxCommandEvent);

    #define LOGIN_INFO_UPDATE_TIMER_ID 10002

// OrcaCloud is a native pane of its own: the site refuses to be framed
// (x-frame-options: DENY / CSP frame-ancestors 'none').
static const char *const kCloudUrl = "https://cloud.orcaslicer.com";
// #LeftBoard in resources/web/homepage/css/home.css is a 262px column plus a 1px right
// border; the homepage keeps that width as the nav column while the cloud pane is open.
static const int kLeftNavWidth = 220 + 1; // 1px border
// The same column collapsed to its icons (body.nav-collapsed #LeftBoard).
static const int kLeftNavCollapsedWidth = 56 + 1;

// The home page's strings (resources/web/homepage), keyed by their data-i18n and T() ids.
static json home_page_strings()
{
    return {
        {"login", _u8L("Login")},
        // TRN Short badge on a recent project that was published (a published 3MF). Keep it about three letters long.
        {"published_badge", _u8L("PUB")},
        {"not_signed_in", _u8L("Not signed in")},
        {"plugin_not_detected", _u8L("Bambu Network plug-in not detected. Click <a>here</a> to install it.")},
        {"log_out", _u8L("Log Out")},
        {"recent", _u8L("Recent")},
        // TRN Homepage nav heading above the model-site tabs (MakerWorld, Thingiverse, ...).
        {"models", _u8L("Models")},
        // TRN Homepage nav heading above the resin model sites (MyMiniFactory, Cults3D).
        {"resin_models", _u8L("Resin models")},
        // TRN Homepage nav button that shrinks the left column to its icons.
        {"collapse_sidebar", _u8L("Collapse sidebar")},
        // TRN Tooltip of the same button while the column shows only icons.
        {"expand_sidebar", _u8L("Expand sidebar")},
        {"new_project", _u8L("New Project")},
        {"create_new_project", _u8L("Create new project")},
        {"open_project", _u8L("Open Project")},
        {"recently_opened", _u8L("Recently opened")},
        {"clear_all", _u8L("Clear all")},
        {"remove", _u8L("Remove")},
        {"show_in_folder", _u8L("Show in folder")},
        // TRN Home page heading of the list of every project file found on this computer.
        {"all_projects", _u8L("All projects")},
        {"add_folder", _u8L("Add folder")},
        {"remove_folder", _u8L("Remove folder")},
        {"refresh", _u8L("Refresh")},
        {"search_projects", _u8L("Search projects")},
        // TRN Shown while the home page looks through the chosen folders for project files.
        {"searching_projects", _u8L("Searching…")},
        {"card_view", _u8L("Card view")},
        {"list_view", _u8L("List view")},
        {"projects_add_folders", _u8L("Add the folders where you keep your projects. Projects you opened in this or another Orca-based slicer are listed here too.")},
        {"projects_none", _u8L("No projects found in these folders.")},
        {"projects_no_match", _u8L("No projects match your search.")},
        // TRN Column headings of the home page's project list.
        {"column_name", _u8L_CONTEXT("Name", "Project list")},
        {"column_location", _u8L_CONTEXT("Location", "Project list")},
        // TRN Column heading: the slicers whose recent list names the project.
        {"column_opened_in", _u8L_CONTEXT("Opened in", "Project list")},
        {"column_modified", _u8L_CONTEXT("Modified", "Project list")},
        {"column_created", _u8L_CONTEXT("Created", "Project list")},
        {"column_printer", _u8L_CONTEXT("Printer", "Project list")},
        // TRN Column heading: the size of the project file.
        {"column_size", _u8L_CONTEXT("Size", "Project list")},
        // TRN Sort options of the home page's All projects list.
        {"sort_projects", _u8L("Sort projects")},
        {"sort_modified", _u8L("Last modified")},
        {"sort_created", _u8L("Date created")},
        {"sort_size", _u8L("File size")},
        {"sort_reverse", _u8L("Reverse order")},
        // TRN Menu of a project on the home page.
        {"project_actions", _u8L("More actions")},
        {"rename_project", _u8L("Rename")},
        {"move_project", _u8L("Move to…")},
        // TRN Group heading for projects whose printer is not known (for example files stored only online).
        {"unknown_printer", _u8L("Unknown printer")},
        // TRN Tooltip of a project whose file is only in cloud storage (OneDrive and similar).
        {"cloud_only_file", _u8L("Stored online. Opening it downloads it.")},
    };
}

    BEGIN_EVENT_TABLE(WebViewPanel, wxPanel)
    EVT_TIMER(LOGIN_INFO_UPDATE_TIMER_ID, WebViewPanel::OnFreshLoginStatus)
    END_EVENT_TABLE()



WebViewPanel::WebViewPanel(wxWindow *parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize)
 {
    m_home_url = file_url_from_path(boost::filesystem::path(resources_dir()) / "web/homepage/index.html");
    wxString strlang = wxGetApp().current_language_code_safe();
    if (strlang != "")
        m_home_url += "?lang=" + strlang;

    wxBoxSizer* topsizer = new wxBoxSizer(wxVERTICAL);
    
#if !BBL_RELEASE_TO_PUBLIC
    // Create the button
    bSizer_toolbar = new wxBoxSizer(wxHORIZONTAL);

    m_button_back = new wxButton(this, wxID_ANY, _L_CONTEXT("Back", "Navigation"), wxDefaultPosition, wxDefaultSize, 0);
    m_button_back->Enable(false);
    bSizer_toolbar->Add(m_button_back, 0, wxALL, 5);

    m_button_forward = new wxButton(this, wxID_ANY, _L("Forward"), wxDefaultPosition, wxDefaultSize, 0);
    m_button_forward->Enable(false);
    bSizer_toolbar->Add(m_button_forward, 0, wxALL, 5);

    m_button_stop = new wxButton(this, wxID_ANY, _L("Stop"), wxDefaultPosition, wxDefaultSize, 0);

    bSizer_toolbar->Add(m_button_stop, 0, wxALL, 5);

    m_button_reload = new wxButton(this, wxID_ANY, _L("Reload"), wxDefaultPosition, wxDefaultSize, 0);
    bSizer_toolbar->Add(m_button_reload, 0, wxALL, 5);

    m_url = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    bSizer_toolbar->Add(m_url, 1, wxALL | wxEXPAND, 5);

    m_button_tools = new wxButton(this, wxID_ANY, _L("Tools"), wxDefaultPosition, wxDefaultSize, 0);
    bSizer_toolbar->Add(m_button_tools, 0, wxALL, 5);

    topsizer->Add(bSizer_toolbar, 0, wxEXPAND, 0);
    bSizer_toolbar->Show(false);

    // Create panel for find toolbar.
    wxPanel* panel = new wxPanel(this);
    topsizer->Add(panel, wxSizerFlags().Expand());

    // Create sizer for panel.
    wxBoxSizer* panel_sizer = new wxBoxSizer(wxVERTICAL);
    panel->SetSizer(panel_sizer);
#endif //BBL_RELEASE_TO_PUBLIC
    // Create the info panel
    m_info = new wxInfoBar(this);
    topsizer->Add(m_info, wxSizerFlags().Expand());
    // Create the webview
    create_browser();
    m_reset_on_show = WebView::NeedsRecreateOnShow();
    SetSizer(topsizer);

    // The homepage shell is the left nav column; when OrcaCloud opens, its page lives in a
    // second native pane beside it (the site refuses to be framed).
    m_content_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_content_sizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));
    topsizer->Add(m_content_sizer, wxSizerFlags().Expand().Proportion(1));

    // Log backend information
    /* m_browser->GetUserAgent() may lead crash
    if (wxGetApp().get_mode() == comDevelop) {
        wxLogMessage(wxWebView::GetBackendVersionInfo().ToString());
        wxLogMessage("Backend: %s Version: %s", m_browser->GetClassInfo()->GetClassName(),
            wxWebView::GetBackendVersionInfo().ToString());
        wxLogMessage("User Agent: %s", m_browser->GetUserAgent());
    }
    */

    // Create the Tools menu
    m_tools_menu = new wxMenu();
    wxMenuItem* viewSource = m_tools_menu->Append(wxID_ANY, _L("View Source"));
    wxMenuItem* viewText = m_tools_menu->Append(wxID_ANY, _L("View Text"));
    m_tools_menu->AppendSeparator();
    m_tools_handle_navigation = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Handle Navigation"));
    m_tools_handle_new_window = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Handle New Windows"));
    m_tools_menu->AppendSeparator();

    //Create an editing menu
    wxMenu* editmenu = new wxMenu();
    m_edit_cut = editmenu->Append(wxID_ANY, _L("Cut"));
    m_edit_copy = editmenu->Append(wxID_ANY, _L("Copy"));
    m_edit_paste = editmenu->Append(wxID_ANY, _L("Paste"));
    editmenu->AppendSeparator();
    m_edit_undo = editmenu->Append(wxID_ANY, _L("Undo"));
    m_edit_redo = editmenu->Append(wxID_ANY, _L("Redo"));
    editmenu->AppendSeparator();
    m_edit_mode = editmenu->AppendCheckItem(wxID_ANY, _L("Edit Mode"));
    m_tools_menu->AppendSubMenu(editmenu, "Edit");

    wxMenu* script_menu = new wxMenu;
    m_script_string = script_menu->Append(wxID_ANY, "Return String");
    m_script_integer = script_menu->Append(wxID_ANY, "Return integer");
    m_script_double = script_menu->Append(wxID_ANY, "Return double");
    m_script_bool = script_menu->Append(wxID_ANY, "Return bool");
    m_script_object = script_menu->Append(wxID_ANY, "Return JSON object");
    m_script_array = script_menu->Append(wxID_ANY, "Return array");
    m_script_dom = script_menu->Append(wxID_ANY, "Modify DOM");
    m_script_undefined = script_menu->Append(wxID_ANY, "Return undefined");
    m_script_null = script_menu->Append(wxID_ANY, "Return null");
    m_script_date = script_menu->Append(wxID_ANY, "Return Date");
    m_script_message = script_menu->Append(wxID_ANY, "Send script message");
    m_script_custom = script_menu->Append(wxID_ANY, "Custom script");
    m_tools_menu->AppendSubMenu(script_menu, _L("Run Script"));
    wxMenuItem* addUserScript = m_tools_menu->Append(wxID_ANY, _L("Add user script"));
    wxMenuItem* setCustomUserAgent = m_tools_menu->Append(wxID_ANY, _L("Set custom user agent"));

    //Selection menu
    wxMenu* selection = new wxMenu();
    m_selection_clear = selection->Append(wxID_ANY, _L("Clear Selection"));
    m_selection_delete = selection->Append(wxID_ANY, _L("Delete Selection"));
    wxMenuItem* selectall = selection->Append(wxID_ANY, _L("Select All"));

    editmenu->AppendSubMenu(selection, "Selection");

    wxMenuItem* loadscheme = m_tools_menu->Append(wxID_ANY, _L("Custom Scheme Example"));
    wxMenuItem* usememoryfs = m_tools_menu->Append(wxID_ANY, _L("Memory File System Example"));

    m_context_menu = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Enable Context Menu"));
    m_dev_tools = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Enable Dev Tools"));

    //By default we want to handle navigation and new windows
    m_tools_handle_navigation->Check();
    m_tools_handle_new_window->Check();

    //Zoom
    m_zoomFactor = 100;

    // Connect the button events
#if !BBL_RELEASE_TO_PUBLIC
    Bind(wxEVT_BUTTON, &WebViewPanel::OnBack, this, m_button_back->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnForward, this, m_button_forward->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnStop, this, m_button_stop->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnReload, this, m_button_reload->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnToolsClicked, this, m_button_tools->GetId());
    Bind(wxEVT_TEXT_ENTER, &WebViewPanel::OnUrl, this, m_url->GetId());

#endif //BBL_RELEASE_TO_PUBLIC

    // Connect the webview events
    Bind(wxEVT_WEBVIEW_NAVIGATING, &WebViewPanel::OnNavigationRequest, this);
    Bind(wxEVT_WEBVIEW_NAVIGATED, &WebViewPanel::OnNavigationComplete, this);
    Bind(wxEVT_WEBVIEW_LOADED, &WebViewPanel::OnDocumentLoaded, this);
    Bind(wxEVT_WEBVIEW_TITLE_CHANGED, &WebViewPanel::OnTitleChanged, this);
    Bind(wxEVT_WEBVIEW_ERROR, &WebViewPanel::OnError, this);
    Bind(wxEVT_WEBVIEW_NEWWINDOW, &WebViewPanel::OnNewWindow, this);
    Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &WebViewPanel::OnScriptMessage, this);
    Bind(EVT_RESPONSE_MESSAGE, &WebViewPanel::OnScriptResponseMessage, this);

    // Connect the menu events
    Bind(wxEVT_MENU, &WebViewPanel::OnViewSourceRequest, this, viewSource->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnViewTextRequest, this, viewText->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnCut, this, m_edit_cut->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnCopy, this, m_edit_copy->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnPaste, this, m_edit_paste->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnUndo, this, m_edit_undo->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRedo, this, m_edit_redo->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnMode, this, m_edit_mode->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptString, this, m_script_string->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptInteger, this, m_script_integer->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptDouble, this, m_script_double->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptBool, this, m_script_bool->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptObject, this, m_script_object->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptArray, this, m_script_array->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptDOM, this, m_script_dom->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptUndefined, this, m_script_undefined->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptNull, this, m_script_null->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptDate, this, m_script_date->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptMessage, this, m_script_message->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptCustom, this, m_script_custom->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnAddUserScript, this, addUserScript->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnSetCustomUserAgent, this, setCustomUserAgent->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnClearSelection, this, m_selection_clear->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnDeleteSelection, this, m_selection_delete->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnSelectAll, this, selectall->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnLoadScheme, this, loadscheme->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnUseMemoryFS, this, usememoryfs->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnEnableContextMenu, this, m_context_menu->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnEnableDevTools, this, m_dev_tools->GetId());

    //Connect the idle events
    Bind(wxEVT_IDLE, &WebViewPanel::OnIdle, this);
    Bind(wxEVT_CLOSE_WINDOW, &WebViewPanel::OnClose, this);

    m_LoginUpdateTimer = nullptr;
    update_mode();
 }

WebViewPanel::~WebViewPanel()
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << " Start";
    SetEvtHandlerEnabled(false);
    
    delete m_tools_menu;

    if (m_preload_timer != nullptr) {
        m_preload_timer->Stop();
        delete m_preload_timer;
        m_preload_timer = nullptr;
    }
    if (m_LoginUpdateTimer != nullptr) {
        m_LoginUpdateTimer->Stop();
        delete m_LoginUpdateTimer;
        m_LoginUpdateTimer = NULL;
    }
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << " End";
}


void WebViewPanel::create_browser()
{
    // Created empty and loaded after the strings are added, so the first load already has them.
    m_browser = WebView::CreateWebView(this, wxEmptyString);
    m_browser->AddUserScript(wxString::FromUTF8(WebViewHostDialog::localized_strings_script(home_page_strings())));
    WebView::LoadUrl(m_browser, m_home_url);
    m_browser->Hide();
}

// The cloud page gets its own native view, created on first use and kept alive afterwards
// so its session and scroll position survive hiding.
void WebViewPanel::create_cloud_browser()
{
    m_cloud_browser = WebView::CreateWebView(this, wxEmptyString);

#ifdef __linux__
    // The pane's web session is a cookie (guide §3), and WebKitGTK keeps cookies only in memory
    // unless a persistent store is set up, so without this the sign-in is lost on every restart
    // (and on every reset_browser). Each wxWebView has its own context, so give the cloud pane its
    // own store instead of sharing PrinterWebView's. Mirrors PrinterWebView::create_browser.
    if (auto* wv = static_cast<WebKitWebView*>(m_cloud_browser->GetNativeBackend())) {
        const auto cookies_path = boost::filesystem::path(data_dir() + "/cache/cloud_cookies.db");
        auto*      cookie_manager = webkit_web_context_get_cookie_manager(webkit_web_view_get_context(wv));
        webkit_cookie_manager_set_persistent_storage(cookie_manager, cookies_path.c_str(),
                                                     WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    }
#endif

    // Webview events are command events, so they would otherwise propagate up to the
    // panel's handlers, which drive the homepage view. Keep the cloud pane's events here.
    m_cloud_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &WebViewPanel::OnCloudWebViewEvent, this);
    m_cloud_browser->Bind(wxEVT_WEBVIEW_NAVIGATED, &WebViewPanel::OnCloudWebViewEvent, this);
    m_cloud_browser->Bind(wxEVT_WEBVIEW_LOADED, &WebViewPanel::OnCloudWebViewEvent, this);
    m_cloud_browser->Bind(wxEVT_WEBVIEW_TITLE_CHANGED, &WebViewPanel::OnCloudWebViewEvent, this);
    m_cloud_browser->Bind(wxEVT_WEBVIEW_ERROR, &WebViewPanel::OnCloudWebViewEvent, this);
    m_cloud_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, &WebViewPanel::OnCloudWebViewEvent, this);
    m_cloud_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &WebViewPanel::OnCloudWebViewEvent, this);

    m_cloud_browser->Hide();
    if (m_content_sizer)
        m_content_sizer->Add(m_cloud_browser, wxSizerFlags().Expand().Proportion(1));
}

// The scheme://host[:port] origin of an http(s) URL, lower-cased and with the default port
// dropped, or empty for any other scheme or a malformed URL. Comparing origins (not a string
// prefix) is what keeps a lookalike host such as "https://cloud.orcaslicer.com.evil.com" out.
static wxString http_origin_of(const wxString& url)
{
    const wxURI uri(url);
    if (!uri.HasScheme() || !uri.HasServer())
        return {};
    const wxString scheme = uri.GetScheme().Lower();
    if (scheme != "http" && scheme != "https")
        return {};
    wxString origin = scheme + "://" + uri.GetServer().Lower();
    const wxString port = uri.GetPort();
    if (!port.IsEmpty() && port != (scheme == "https" ? "443" : "80"))
        origin += ":" + port;
    return origin;
}

// Whether a NAVIGATING event will replace the pane's top-level document rather than load a
// subframe. Edge and macOS report the target frame; WebKitGTK does not (IsTargetMainFrame() is
// always false there), so a user-gesture navigation stands in: a page's own embedded frames load
// without a gesture and stay put, while a user following a link to another site does not.
static bool cloud_navigation_is_top_level(const wxWebViewEvent& evt)
{
#ifdef __WXGTK__
    return evt.GetNavigationAction() == wxWEBVIEW_NAV_ACTION_USER;
#else
    return evt.IsTargetMainFrame();
#endif
}

// Sends an off-site navigation to the system browser instead of embedding it. Deferred: this runs
// inside a native webview navigation callback, so launching must not re-enter it.
static void open_cloud_url_externally(const wxString& url)
{
    if (url.empty())
        return;
    BOOST_LOG_TRIVIAL(info) << "cloud pane: opening externally " << WebView::RedactUrl(url).ToUTF8().data();
    wxGetApp().CallAfter([url] { wxLaunchDefaultBrowser(url); });
}

// Consumed on the cloud view so it never reaches the homepage handlers. {web} pages stay in the
// pane; every other site (OAuth providers included) opens in the system browser (guide §3).
void WebViewPanel::OnCloudWebViewEvent(wxWebViewEvent& evt)
{
    const wxEventType event_type = evt.GetEventType();
    if (event_type == wxEVT_WEBVIEW_NAVIGATING) {
        const wxString url = evt.GetURL();
        // Guide §3: keep every {web} page in the pane and open other sites (OAuth providers
        // included) in the system browser. Only top-level navigations are diverted, and
        // should_divert_cloud_url() excludes same-origin URLs and internal schemes.
        if (should_divert_cloud_url(url) && cloud_navigation_is_top_level(evt)) {
            evt.Veto();
            open_cloud_url_externally(url);
        }
    } else if (event_type == wxEVT_WEBVIEW_NEWWINDOW) {
        const wxString url = evt.GetURL();
        if (!url.empty()) {
            if (is_cloud_origin(url))
                load_cloud_url(url);
            else
                open_cloud_url_externally(url);
        }
        evt.Veto();
    } else if (event_type == wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED) {
        on_cloud_script_message(evt.GetString().utf8_string());
    } else if (event_type == wxEVT_WEBVIEW_LOADED || event_type == wxEVT_WEBVIEW_ERROR) {
        // A Start URL deferred behind a sign-out (see load_cloud_after_signout).
        if (!m_cloud_after_signout_url.IsEmpty()) {
            const wxString next = std::exchange(m_cloud_after_signout_url, wxString());
            load_cloud_url(next);
        }
    }
}

// The page asks for a web session by posting JSON through window.wx; only the newest request
// counts (tracked in GUI_App). Nothing here touches the UI directly: the desktop login dialog and
// the network mint must not run on the webview's message-dispatch stack.
void WebViewPanel::on_cloud_script_message(const std::string& body)
{
    const json msg = json::parse(body, nullptr, false);
    if (msg.is_discarded() || !msg.is_object() || msg.value("command", std::string()) != "request_web_session")
        return;

    std::string state;
    if (msg.contains("data") && msg["data"].is_object())
        state = msg["data"].value("state", std::string());
    if (state.empty())
        return;

    wxGetApp().CallAfter([state = std::move(state)] { wxGetApp().request_cloud_web_session(state); });
}

void WebViewPanel::apply_cloud_layout(bool cloud_on)
{
    if (!m_content_sizer)
        return;

    // The model-site pane uses the same side-by-side layout as the cloud pane.
    cloud_on = cloud_on || shown_model_view() != nullptr;
    // Cloud mode pins the homepage to the nav column width; otherwise it fills the panel.
    if (m_browser) {
        if (wxSizerItem* item = m_content_sizer->GetItem(m_browser))
            item->SetProportion(cloud_on ? 0 : 1);
        // kLeftNavWidth is in DIP: the web view's CSS px are DIP, so scale to physical pixels.
        const int nav_width = m_nav_collapsed ? kLeftNavCollapsedWidth : kLeftNavWidth;
        m_browser->SetMinSize(cloud_on ? m_browser->FromDIP(wxSize(nav_width, -1)) : wxDefaultSize);
        m_browser->SetMaxSize(cloud_on ? m_browser->FromDIP(wxSize(nav_width, -1)) : wxDefaultSize);
    }
    Layout();
}

void WebViewPanel::set_nav_collapsed(bool collapsed)
{
    if (m_nav_collapsed == collapsed)
        return;
    m_nav_collapsed = collapsed;
    // The nav column width only matters while the homepage is pinned beside a pane.
    apply_cloud_layout(cloud_mode_active());
}

ModelSiteView* WebViewPanel::model_view(const std::string& site, bool create)
{
    if (auto it = m_model_views.find(site); it != m_model_views.end())
        return it->second;
    if (!create || !ModelSiteView::is_site(site))
        return nullptr;
    auto* view = new ModelSiteView(this, site);
    view->Hide();
    if (m_content_sizer)
        m_content_sizer->Add(view, wxSizerFlags().Expand().Proportion(1));
    m_model_views[site] = view;
    return view;
}

ModelSiteView* WebViewPanel::shown_model_view() const
{
    for (const auto& [site, view] : m_model_views)
        if (view->IsShown())
            return view;
    return nullptr;
}

void WebViewPanel::preload_model_sites()
{
    if (m_model_preload_started)
        return;
    m_model_preload_started = true;
    // Each site gets its own hidden view, loaded in the background, so opening a model tab shows a
    // page that is already there. One site per tick, so they do not all start with the homepage.
    m_preload_timer = new wxTimer(this, wxWindow::NewControlId());
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        for (const std::string& site : ModelSiteView::sites()) {
            ModelSiteView* view = model_view(site, true);
            if (view != nullptr && !view->loaded()) {
                view->load_home();
                return;
            }
        }
        m_preload_timer->Stop();
    }, m_preload_timer->GetId());
    m_preload_timer->Start(800);
}

void WebViewPanel::set_model_site(const std::string& site)
{
    ModelSiteView* view = ModelSiteView::is_site(site) ? model_view(site, true) : nullptr;
    for (auto& [id, other] : m_model_views)
        if (other != view)
            other->Hide();
    if (view == nullptr) {
        m_model_site.clear();
        apply_cloud_layout(cloud_mode_active());
        return;
    }

    // One side pane at a time.
    if (m_cloud_browser)
        m_cloud_browser->Hide();

    if (!view->loaded())
        view->load_home();
    m_model_site = site;
    view->Show();
    RunScript(wxString::Format("SetModelSiteMode('%s')", wxString::FromUTF8(site)));
    apply_cloud_layout(true);
}

void WebViewPanel::load_cloud_url(const wxString& url)
{
    if (url.empty())
        return;
    // Track the origin of whatever the pane is told to load (Start URL, Complete URL, sign-out or
    // the plain cloud fallback), so navigation policy has the right origin from the first load on.
    const wxString origin = http_origin_of(url);
    if (!origin.IsEmpty())
        m_cloud_base_url = origin;
    if (!m_cloud_browser)
        return;
    // Raw LoadURL: WebView::LoadUrl re-serialises through wxURI, which must not alter the
    // fragment that carries the one-time handoff token. Log only the redacted URL.
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << WebView::RedactUrl(url).ToUTF8().data();
    m_cloud_browser->LoadURL(url);
}

bool WebViewPanel::is_cloud_origin(const wxString& url) const
{
    const wxString origin = http_origin_of(url);
    return !origin.IsEmpty() && !m_cloud_base_url.IsEmpty() && origin == m_cloud_base_url;
}

bool WebViewPanel::should_divert_cloud_url(const wxString& url) const
{
    const wxString origin = http_origin_of(url);
    // Unknown cloud origin or a non-web scheme: never divert (the pane must keep working).
    if (origin.IsEmpty() || m_cloud_base_url.IsEmpty())
        return false;
    return origin != m_cloud_base_url;
}

// Explicit sign-out ends the pane's own web session. That session is a cookie JS cannot clear
// (HttpOnly, guide §3/§8) and ClearHistory() is a no-op on WebKitGTK, so drop the pane's stored
// data natively. wx 3.3.2 ignores the type mask on every backend (any non-zero mask clears
// everything) and needs an invalid `since` to delete cookies, so the default "all" call is used.
void WebViewPanel::clear_cloud_storage()
{
    if (m_cloud_browser)
        m_cloud_browser->ClearBrowsingData(wxWEBVIEW_BROWSING_DATA_ALL);
}

void WebViewPanel::load_cloud_after_signout(const wxString& url)
{
    if (m_cloud_pending_signout && !m_cloud_signout_url.IsEmpty()) {
        // The pane did not exist when the user signed out, so its persisted session must be
        // cleared before the sign-out page runs and `url` loads once that navigation finishes
        // (see OnCloudWebViewEvent).
        m_cloud_pending_signout    = false;
        m_cloud_after_signout_url  = url;
        clear_cloud_storage();
        load_cloud_url(m_cloud_signout_url);
        return;
    }
    load_cloud_url(url);
}

void WebViewPanel::schedule_cloud_load(const wxString& url)
{
    if (!m_cloud_browser) {
        load_cloud_after_signout(url);
        return;
    }
    // CreateWebView queues the "wx" handler add on the view (macOS/Linux); queue the load behind
    // it so the page's first scripts already see the bridge (guide §3).
    m_cloud_browser->CallAfter([this, url]() { load_cloud_after_signout(url); });
}

void WebViewPanel::cloud_signed_out(const wxString& signout_url)
{
    if (signout_url.empty())
        return;
    m_cloud_signout_url = signout_url;
    // The next Start URL must re-seed the pane (it now reflects the signed-out state), so forget
    // the previous seed regardless of which branch below runs.
    m_cloud_seed_url.clear();
    if (m_cloud_browser) {
        m_cloud_pending_signout = false;
        // Run the sign-out page (ends the server-side session), then clear the pane's stored data.
        load_cloud_url(signout_url);
        clear_cloud_storage();
    } else {
        // Pane never opened this run: clear the persisted session on its first open.
        m_cloud_pending_signout = true;
    }
}

void WebViewPanel::set_cloud_mode(bool on, const wxString& url, const wxString& page_url)
{
    if (on) {
        // load_cloud_url records the origin from whatever it loads, including the plain cloud
        // fallback used when `url` is empty.
        if (!m_cloud_browser) {
            create_cloud_browser();
            m_cloud_seed_url = url;
            schedule_cloud_load(url.empty() ? wxString(kCloudUrl) : url);
        } else if (!page_url.empty()) {
            // The pane already holds a session, so an explicit page loads straight in; the handoff is
            // only needed to establish one, not to reach an ordinary page.
            load_cloud_url(page_url);
        } else if (!url.empty() && url != m_cloud_seed_url) {
            // Re-seed only when the Start URL actually changed — a login, an account switch or a
            // sign-out changes it; an ordinary re-open does not (guide §8). Reloading an unchanged
            // Start URL re-runs the page's auth check on every open, which flashes "Signing you
            // in…" and re-requests a session (guide §10: mint when the page asks, not per open).
            // The pane is kept alive, so an unchanged open just shows the page it already holds.
            m_cloud_seed_url = url;
            load_cloud_after_signout(url);
        }
        // One side pane at a time.
        for (auto& [site, view] : m_model_views)
            view->Hide();
        m_cloud_browser->Show();
        // The homepage shell owns the nav highlight and the cloud-mode layout class. A native open
        // (not the page's own GotoCloud) must ask it to switch; the page's SetCloudMode no-ops if it
        // already did. OnDocumentLoaded re-applies this when the homepage was still loading.
        RunScript("SetCloudMode(true)");
    } else if (m_cloud_browser) {
        // Closing keeps the pane alive with its session, so re-opening does not have to sign in
        // again (guide §10). Nothing is cleared here.
        m_cloud_browser->Hide();
    }
    apply_cloud_layout(on && m_cloud_browser != nullptr);
}

void WebViewPanel::reset_browser()
{
    // Rebuild both views the same way, keeping the cloud pane's open/closed state.
    const bool cloud_on = m_cloud_browser && m_cloud_browser->IsShown();

    m_browser->Destroy(); // also removes it from the sizer
    create_browser();
    m_content_sizer->Insert(size_t(0), m_browser, wxSizerFlags().Expand().Proportion(1));

    if (m_cloud_browser) {
        m_cloud_browser->Destroy();
        m_cloud_browser = nullptr;
        create_cloud_browser();
        schedule_cloud_load(wxString(kCloudUrl));
        m_cloud_browser->Show(cloud_on);
        // The rebuilt pane holds no seed, so the next open loads the Start URL again.
        m_cloud_seed_url.clear();
    }

    apply_cloud_layout(cloud_on);
}

bool WebViewPanel::Show(bool show)
{
    if (show && std::exchange(m_reset_on_show, false))
        reset_browser();
    return wxPanel::Show(show);
}

void WebViewPanel::load_url(wxString& url)
{
    this->Show();
    this->Raise();
    m_url->ChangeValue(url);

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage(m_url->GetValue());
    m_browser->LoadURL(url);
    m_browser->SetFocus();
    UpdateState();
}

/**
    * Method that retrieves the current state from the web control and updates the GUI
    * the reflect this current state.
    */
void WebViewPanel::UpdateState()
{
#if !BBL_RELEASE_TO_PUBLIC
    if (m_browser->CanGoBack()) {
        m_button_back->Enable(true);
    }
    else {
        m_button_back->Enable(false);
    }
    if (m_browser->CanGoForward()) {
        m_button_forward->Enable(true);
    }
    else {
        m_button_forward->Enable(false);
    }
    if (m_browser->IsBusy())
    {
        m_button_stop->Enable(true);
    }
    else
    {
        m_button_stop->Enable(false);
    }

    //SetTitle(m_browser->GetCurrentTitle());
    m_url->SetValue(m_browser->GetCurrentURL());
#endif //BBL_RELEASE_TO_PUBLIC
}

void WebViewPanel::OnIdle(wxIdleEvent& WXUNUSED(evt))
{
#if !BBL_RELEASE_TO_PUBLIC
    if (m_browser->IsBusy())
    {
        wxSetCursor(wxCURSOR_ARROWWAIT);
        m_button_stop->Enable(true);
    }
    else
    {
        wxSetCursor(wxNullCursor);
        m_button_stop->Enable(false);
    }
#endif //BBL_RELEASE_TO_PUBLIC
}

/**
    * Callback invoked when user entered an URL and pressed enter
    */
void WebViewPanel::OnUrl(wxCommandEvent& WXUNUSED(evt))
{
    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage(m_url->GetValue());
    m_browser->LoadURL(m_url->GetValue());
    m_browser->SetFocus();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "back" button
    */
void WebViewPanel::OnBack(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->GoBack();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "forward" button
    */
void WebViewPanel::OnForward(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->GoForward();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "stop" button
    */
void WebViewPanel::OnStop(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Stop();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "reload" button
    */
void WebViewPanel::OnReload(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Reload();
    UpdateState();
}

void WebViewPanel::OnCut(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Cut();
}

void WebViewPanel::OnCopy(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Copy();
}

void WebViewPanel::OnPaste(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Paste();
}

void WebViewPanel::OnUndo(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Undo();
}

void WebViewPanel::OnRedo(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Redo();
}

void WebViewPanel::OnMode(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->SetEditable(m_edit_mode->IsChecked());
}

void WebViewPanel::OnLoadScheme(wxCommandEvent& WXUNUSED(evt))
{
    wxPathList pathlist;
    pathlist.Add(".");
    pathlist.Add("..");
    pathlist.Add("../help");
    pathlist.Add("../../../samples/help");

    wxFileName helpfile(pathlist.FindValidPath("doc.zip"));
    helpfile.MakeAbsolute();
    wxString path = helpfile.GetFullPath();
    //Under MSW we need to flip the slashes
    path.Replace("\\", "/");
    path = "wxfs:///" + path + ";protocol=zip/doc.htm";
    m_browser->LoadURL(path);
}

void WebViewPanel::OnUseMemoryFS(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->LoadURL("memory:page1.htm");
}

void WebViewPanel::OnEnableContextMenu(wxCommandEvent& evt)
{
    m_browser->EnableContextMenu(evt.IsChecked());
}

void WebViewPanel::OnEnableDevTools(wxCommandEvent& evt)
{
    m_browser->EnableAccessToDevTools(evt.IsChecked());
}

void WebViewPanel::OnClose(wxCloseEvent& evt)
{
    this->Hide();
}

void WebViewPanel::OnFreshLoginStatus(wxTimerEvent &event)
{
    if (WebViewPanel::if_built() == this) {
        auto* app_config = Slic3r::GUI::wxGetApp().app_config;
        if (app_config && app_config->get_stealth_mode()) return;
        Slic3r::GUI::wxGetApp().get_login_info(ORCA_CLOUD_PROVIDER);
        if (app_config && app_config->has_cloud_provider(BBL_CLOUD_PROVIDER)) {
            Slic3r::GUI::wxGetApp().get_login_info(BBL_CLOUD_PROVIDER);
        }
    }
}

void WebViewPanel::SetLoginPanelVisibility(bool bshow)
{
    wxString strJS = wxString::Format("SetLoginPanelVisibility(%s)", bshow ? "true" : "false");
    RunScript(strJS);
}
void WebViewPanel::SendRecentList(int images)
{
    boost::property_tree::wptree req;
    boost::property_tree::wptree data;
    wxGetApp().mainframe->get_recent_projects(data, images);
    req.put(L"sequence_id", "");
    req.put(L"command", L"get_recent_projects");
    req.put_child(L"response", data);
    std::wostringstream oss;
    pt::write_json(oss, req, false);
    RunScript(wxString::Format("window.postMessage(%s)", oss.str()));
}

// For the detached workers below: wxGetApp() is null once wx cleanup has started, so test the
// instance first. This narrows the shutdown window; the searches also poll it to stop early.
static bool app_closing() { return wxTheApp == nullptr || wxGetApp().is_closing(); }

// Posts `message` to the home page as JSON. Non-ASCII is escaped, so the text survives any
// conversion on the way, and file names that are not valid UTF-8 cannot make the dump throw.
static void post_to_home_page(const json& message)
{
    if (WebViewPanel* home = WebViewPanel::if_built())
        home->RunScript(wxString::Format("window.postMessage(%s)",
                                         wxString::FromUTF8(message.dump(-1, ' ', true, json::error_handler_t::replace))));
}

void WebViewPanel::SendAllProjects()
{
    AppConfig& config  = *wxGetApp().app_config;
    std::vector<std::string> folders = config.get_project_folders();
    std::vector<ProjectLibrary::RecentList> recent{{SLIC3R_APP_NAME, config.get_recent_projects()}};
    const boost::filesystem::path own_data_dir(data_dir());
    const unsigned request = ++m_projects_request;

    post_to_home_page({{"command", "all_projects_searching"}, {"folders", folders}});
    std::thread([folders, recent = std::move(recent), own_data_dir, request]() mutable {
        std::vector<ProjectLibrary::Project> projects;
        try {
            for (const OtherSlicers::AppLocation& location : OtherSlicers::find(own_data_dir))
                recent.push_back({OtherSlicers::app_name(location.app), OtherSlicers::recent_projects(location)});
            projects = ProjectLibrary::collect(folders, recent, {}, app_closing);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "home page: listing the projects failed: " << e.what();
        }
        if (app_closing())
            return;
        wxGetApp().CallAfter([folders = std::move(folders), projects = std::move(projects), request]() {
            WebViewPanel* home = app_closing() ? nullptr : WebViewPanel::if_built();
            if (home == nullptr || request != home->m_projects_request)
                return;
            json list = json::array();
            for (const ProjectLibrary::Project& project : projects)
                list.push_back({{"path", project.path},
                                {"project_name", boost::filesystem::path(project.path).filename().string()},
                                {"time", project.modified != 0 ? into_u8(wxDateTime(project.modified).FormatISOCombined(' ')) : ""},
                                {"opened_in", project.opened_in},
                                {"cloud_only", project.cloud_only},
                                // For the page's sort options; times in seconds since 1970, 0 if unknown.
                                {"modified", project.modified},
                                {"created", project.created},
                                {"size", project.size},
                                {"printer", project.printer},
                                {"recent_rank", project.recent_rank}});
            post_to_home_page({{"command", "all_projects"}, {"folders", folders}, {"projects", std::move(list)}});
        });
    }).detach();
}

void WebViewPanel::SendProjectThumbnails(std::vector<std::string> paths)
{
    // The page asks for the cards in view; this bounds a single answer.
    constexpr size_t max_batch = 64;
    if (paths.size() > max_batch)
        paths.resize(max_batch);
    std::thread([paths = std::move(paths)]() {
        json thumbnails = json::object();
        for (const std::string& path : paths) {
            if (app_closing())
                return;
            std::string png;
            try {
                // A cloud-only file would be downloaded just to show its picture.
                if (!ProjectLibrary::is_cloud_only(boost::filesystem::path(path)))
                    png = bbs_3mf_get_thumbnail(path.c_str());
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "home page: reading a project thumbnail failed: " << e.what();
            }
            thumbnails[path] = png.empty() ? std::string() :
                                             "data:image/png;base64," + into_u8(wxBase64Encode(png.data(), png.size()));
        }
        if (app_closing())
            return;
        wxGetApp().CallAfter([thumbnails = std::move(thumbnails)]() {
            if (!app_closing())
                post_to_home_page({{"command", "project_thumbnails"}, {"thumbnails", thumbnails}});
        });
    }).detach();
}

void WebViewPanel::AddProjectFolder()
{
    AppConfig& config = *wxGetApp().app_config;
    std::vector<std::string> folders = config.get_project_folders();
    wxDirDialog dialog(this, _L("Choose a folder where you keep projects"),
                       folders.empty() ? wxString() : from_u8(folders.back()), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;
    const std::string folder = into_u8(dialog.GetPath());
    if (std::find(folders.begin(), folders.end(), folder) == folders.end()) {
        folders.push_back(folder);
        config.set_project_folders(folders);
    }
    SendAllProjects();
}

void WebViewPanel::RemoveProjectFolder(const std::string& folder)
{
    AppConfig& config = *wxGetApp().app_config;
    std::vector<std::string> folders = config.get_project_folders();
    folders.erase(std::remove(folders.begin(), folders.end(), folder), folders.end());
    config.set_project_folders(folders);
    SendAllProjects();
}

bool WebViewPanel::relocate_project(const std::string& from, const boost::filesystem::path& to)
{
    const boost::filesystem::path source(from);
    std::string error;
    switch (ProjectLibrary::move_project(source, to, &error)) {
    case ProjectLibrary::MoveResult::moved: break;
    case ProjectLibrary::MoveResult::target_exists:
        show_error(this, format_wxstr(_L("There is already a file named \"%1%\" there."), to.filename().string()));
        return false;
    case ProjectLibrary::MoveResult::failed:
        // TRN %1% is a file name, %2% the reason the system gave.
        show_error(this, format_wxstr(_L("\"%1%\" could not be moved: %2%"), source.filename().string(), error));
        return false;
    }
    const std::string target = to.string();
    wxGetApp().mainframe->rename_recent_project(from, target);
    // The project open in the app saves to its new place.
    if (Plater* plater = wxGetApp().plater(); plater != nullptr &&
        ProjectLibrary::same_path(into_u8(plater->get_project_filename(".3mf")), from))
        plater->set_project_filename(from_u8(target));
    return true;
}

void WebViewPanel::RenameProject(const std::string& path, std::string name)
{
    boost::algorithm::trim(name);
    if (boost::algorithm::iends_with(name, ".3mf"))
        name.resize(name.size() - 4);
    if (!ProjectLibrary::is_valid_file_name(name)) {
        show_error(this, _L("A project name can't be empty, end with a dot or space, or contain any of these characters: \\ / : * ? \" < > |"));
        SendAllProjects();
        return;
    }
    const boost::filesystem::path source(path);
    const boost::filesystem::path target = source.parent_path() / (name + source.extension().string());
    if (target.filename() != source.filename())
        relocate_project(path, target);
    SendAllProjects();
}

void WebViewPanel::MoveProject(const std::string& path)
{
    const boost::filesystem::path source(path);
    wxDirDialog dialog(this, _L("Move the project to"), from_u8(source.parent_path().string()), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;
    const std::string                folder = into_u8(dialog.GetPath());
    const boost::filesystem::path    target = boost::filesystem::path(folder) / source.filename();
    if (ProjectLibrary::same_path(target.string(), path) || !relocate_project(path, target))
        return;

    // All projects lists the app's recent projects and the chosen folders: offer to add a folder that
    // would otherwise lose the project from the list.
    AppConfig& config = *wxGetApp().app_config;
    std::vector<std::string> folders = config.get_project_folders();
    const std::vector<std::string> recent = config.get_recent_projects();
    const bool listed = std::any_of(recent.begin(), recent.end(), [&target](const std::string& p) { return ProjectLibrary::same_path(p, target.string()); }) ||
                        std::any_of(folders.begin(), folders.end(), [&target](const std::string& f) { return ProjectLibrary::is_in_folder(target.string(), f); });
    if (!listed &&
        MessageDialog(this, _L("All projects doesn't search this folder, so the project will no longer be listed. Add the folder to All projects?"),
                      _L("Move project"), wxYES_NO | wxICON_QUESTION).ShowModal() == wxID_YES) {
        folders.push_back(folder);
        config.set_project_folders(folders);
    }
    SendAllProjects();
}

void WebViewPanel::SendDesignStaffpick(bool on)
{
    // if (on) {
    //     get_design_staffpick(0, 60, [this](std::string body) {
    //         if (body.empty() || body.front() != '{') {
    //             BOOST_LOG_TRIVIAL(warning) << "get_design_staffpick failed " + body;
    //             return;
    //         }
    //         CallAfter([this, body] {
    //             auto body2 = from_u8(body);
    //             body2.insert(1, "\"command\": \"modelmall_model_advise_get\", ");
    //             RunScript(wxString::Format("window.postMessage(%s)", body2));
    //         });
    //     });
    // } else {
    //     std::string body2 = "{\"total\":0, \"hits\":[]}";
    //     body2.insert(1, "\"command\": \"modelmall_model_advise_get\", ");
    //     RunScript(wxString::Format("window.postMessage(%s)", body2));
    // }
}

void WebViewPanel::OpenModelDetail(std::string id, NetworkAgent *agent)
{
    std::string url;
    if ((agent ? agent->get_model_mall_detail_url(&url, id, wxGetApp().get_printer_cloud_provider()) : get_model_mall_detail_url(&url, id)) == 0)
    {
        if (url.find("?") != std::string::npos) 
        { 
            url += "&from=orcaslicer";
        } else {
            url += "?from=orcaslicer";
        }
        
        wxLaunchDefaultBrowser(url); 
    }
}

void WebViewPanel::SendLoginInfo()
{
    if (wxGetApp().getAgent()) {
        std::string login_info = wxGetApp().getAgent()->build_login_info();
        wxString strJS = wxString::Format("window.postMessage(%s)", login_info);
        RunScript(strJS);
    }
}

void WebViewPanel::ShowNetpluginTip()
{
    // Install Network Plugin
    const auto bblnetwork_enabled =wxGetApp().app_config->get_bool("installed_networking");
    if(!bblnetwork_enabled) {
        return;
    }
    bool        bValid       = wxGetApp().is_compatibility_version();

    int nShow = 0;
    if (!bValid) nShow = 1;

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": bValid=%1%, nShow=%2%")%bValid %nShow;

    json m_Res           = json::object();
    m_Res["command"]     = "network_plugin_installtip";
    m_Res["sequence_id"] = "10001";
    m_Res["show"]        = nShow;

    wxString strJS = wxString::Format("window.postMessage(%s)", m_Res.dump(-1, ' ', false, json::error_handler_t::ignore));

    RunScript(strJS);
}

void WebViewPanel::SendCloudProvidersInfo()
{
    auto* app_config = wxGetApp().app_config;
    if (!app_config)
        return;

    json j;
    j["command"] = "cloud_providers_info";
    json data;
    json provider_array = json::array();

    if (!app_config->get_hide_login_side_panel()) {
        auto providers = app_config->get_cloud_providers();
        for (const auto& p : providers) {
            provider_array.push_back(p);
        }
    }

    data["providers"] = provider_array;
    j["data"] = data;

    wxString strJS = wxString::Format("window.postMessage(%s)", j.dump());
    RunScript(strJS);
}

void WebViewPanel::get_design_staffpick(int offset, int limit, std::function<void(std::string)> callback)
{
    // auto host = wxGetApp().get_http_url(wxGetApp().app_config->get_country_code(), "v1/design-service/design/staffpick");
    // std::string url = (boost::format("%1%/?offset=%2%&limit=%3%") % host % offset % limit).str();

    // Http http = Http::get(url);
    // http.header("accept", "application/json")
    //     .header("Content-Type", "application/json")
    //     .on_complete([this, callback](std::string body, unsigned status) { callback(body); })
    //     .on_error([this, callback](std::string body, std::string error, unsigned status) {
    //         callback(body);
    //     })
    //     .perform();
}

int WebViewPanel::get_model_mall_detail_url(std::string *url, std::string id)
{
    // https://makerhub-qa.bambu-lab.com/en/models/2077
    std::string h = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());
    auto l = wxGetApp().current_language_code_safe();
    if (auto n = l.find('_'); n != std::string::npos)
        l = l.substr(0, n);
    *url = (boost::format("%1%%2%/models/%3%") % h % l % id).str();
    return 0;
}

void WebViewPanel::update_mode()
{
    GetSizer()->Show(size_t(0), wxGetApp().app_config->get("internal_developer_mode") == "true");
    GetSizer()->Layout();
}

/**
    * Callback invoked when there is a request to load a new page (for instance
    * when the user clicks a link)
    */
void WebViewPanel::OnNavigationRequest(wxWebViewEvent& evt)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << WebView::RedactUrl(evt.GetURL()).ToUTF8().data();
    const wxString &url = evt.GetURL();
    if (url.StartsWith("File://") || url.StartsWith("file://")) {
        if (!url.Contains("/web/homepage/index.html")) {
            auto file = wxURL::Unescape(wxURL(url).GetPath());
#ifdef _WIN32
            if (file.StartsWith('/'))
                file = file.Mid(1);
            else
                file = "//" + file; // When file from network location
#endif
            wxGetApp().plater()->load_files(wxArrayString{1, &file});
            evt.Veto();
            return;
        }
    }

    if (m_info->IsShown())
    {
        m_info->Dismiss();
    }

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("%s", "Navigation request to '" + evt.GetURL() + "' (target='" +
            evt.GetTarget() + "')");

    //If we don't want to handle navigation then veto the event and navigation
    //will not take place, we also need to stop the loading animation
    if (!m_tools_handle_navigation->IsChecked())
    {
        evt.Veto();
        m_button_stop->Enable(false);
    }
    else
    {
        UpdateState();
    }
}

/**
    * Callback invoked when a navigation request was accepted
    */
void WebViewPanel::OnNavigationComplete(wxWebViewEvent& evt)
{
    m_browser->Show();
    Layout();
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << WebView::RedactUrl(evt.GetURL()).ToUTF8().data();
    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("%s", "Navigation complete; url='" + evt.GetURL() + "'");
    UpdateState();
    ShowNetpluginTip();
}

/**
    * Callback invoked when a page is finished loading
    */
void WebViewPanel::OnDocumentLoaded(wxWebViewEvent& evt)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetTarget().ToUTF8().data();
    // Only notify if the document is the main frame, not a subframe
    if (evt.GetURL() == m_browser->GetCurrentURL())
    {
        if (wxGetApp().get_mode() == comDevelop)
            wxLogMessage("%s", "Document loaded; url='" + evt.GetURL() + "'");
    }
    // A reloaded homepage loses its cloud-mode class; restore it if the pane is open.
    if (m_cloud_browser && m_cloud_browser->IsShown())
        RunScript("SetCloudMode(true)");
    else if (!model_site().empty())
        RunScript(wxString::Format("SetModelSiteMode('%s')", wxString::FromUTF8(model_site())));
    UpdateState();
    SendCloudProvidersInfo();
    // The homepage is up: start loading the model sites behind it.
    preload_model_sites();
}

void WebViewPanel::OnTitleChanged(wxWebViewEvent &evt)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetString().ToUTF8().data();
    // wxGetApp().CallAfter([this] { SendRecentList(); });
}

/**
    * On new window, we veto to stop extra windows appearing
    */
void WebViewPanel::OnNewWindow(wxWebViewEvent& evt)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << WebView::RedactUrl(evt.GetURL()).ToUTF8().data();
    wxString flag = " (other)";

    if (evt.GetNavigationAction() == wxWEBVIEW_NAV_ACTION_USER)
    {
        flag = " (user)";
    }

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("%s", "New window; url='" + evt.GetURL() + "'" + flag);

    //If we handle new window events then just load them in this window as we
    //are a single window browser
    if (m_tools_handle_new_window->IsChecked())
        m_browser->LoadURL(evt.GetURL());

    UpdateState();
}

void WebViewPanel::OnScriptMessage(wxWebViewEvent& evt)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetString().ToUTF8().data();
    // update login status
    if (m_LoginUpdateTimer == nullptr) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Create Timer";
        m_LoginUpdateTimer = new wxTimer(this, LOGIN_INFO_UPDATE_TIMER_ID);
        m_LoginUpdateTimer->Start(2000);
    }

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("Script message received; value = %s, handler = %s", evt.GetString(), evt.GetMessageHandler());
    std::string response = wxGetApp().handle_web_request(evt.GetString().ToUTF8().data());
    if (response.empty()) return;

    /* remove \n in response string */
    response.erase(std::remove(response.begin(), response.end(), '\n'), response.end());
    if (!response.empty()) {
        m_response_js = wxString::Format("window.postMessage('%s')", response);
        wxCommandEvent* event = new wxCommandEvent(EVT_RESPONSE_MESSAGE, this->GetId());
        wxQueueEvent(this, event);
    }
    else {
        m_response_js.clear();
    }
}

void WebViewPanel::OnScriptResponseMessage(wxCommandEvent& WXUNUSED(evt))
{
    if (!m_response_js.empty()) {
        RunScript(m_response_js);
    }
}

/**
    * Invoked when user selects the "View Source" menu item
    */
void WebViewPanel::OnViewSourceRequest(wxCommandEvent& WXUNUSED(evt))
{
    SourceViewDialog dlg(this, m_browser->GetPageSource());
    dlg.ShowModal();
}

/**
    * Invoked when user selects the "View Text" menu item
    */
void WebViewPanel::OnViewTextRequest(wxCommandEvent& WXUNUSED(evt))
{
    wxDialog textViewDialog(this, wxID_ANY, "Page Text",
        wxDefaultPosition, wxSize(700, 500),
        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);

    wxTextCtrl* text = new wxTextCtrl(this, wxID_ANY, m_browser->GetPageText(),
        wxDefaultPosition, wxDefaultSize,
        wxTE_MULTILINE |
        wxTE_RICH |
        wxTE_READONLY);

    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(text, 1, wxEXPAND);
    SetSizer(sizer);
    textViewDialog.ShowModal();
}

/**
    * Invoked when user selects the "Menu" item
    */
void WebViewPanel::OnToolsClicked(wxCommandEvent& WXUNUSED(evt))
{
    if (m_browser->GetCurrentURL() == "")
        return;

    m_edit_cut->Enable(m_browser->CanCut());
    m_edit_copy->Enable(m_browser->CanCopy());
    m_edit_paste->Enable(m_browser->CanPaste());

    m_edit_undo->Enable(m_browser->CanUndo());
    m_edit_redo->Enable(m_browser->CanRedo());

    m_selection_clear->Enable(m_browser->HasSelection());
    m_selection_delete->Enable(m_browser->HasSelection());

    m_context_menu->Check(m_browser->IsContextMenuEnabled());
    m_dev_tools->Check(m_browser->IsAccessToDevToolsEnabled());

    wxPoint position = ScreenToClient(wxGetMousePosition());
    PopupMenu(m_tools_menu, position.x, position.y);
}

void WebViewPanel::RunScript(const wxString& javascript)
{
    // Remember the script we run in any case, so the next time the user opens
    // the "Run Script" dialog box, it is shown there for convenient updating.
    m_javascript = javascript;

    if (!m_browser) return;

    WebView::RunScript(m_browser, javascript);
}

void WebViewPanel::OnRunScriptString(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("setCount(345);");
}

void WebViewPanel::OnRunScriptInteger(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(a){return a;}f(123);");
}

void WebViewPanel::OnRunScriptDouble(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(a){return a;}f(2.34);");
}

void WebViewPanel::OnRunScriptBool(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(a){return a;}f(false);");
}

void WebViewPanel::OnRunScriptObject(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){var person = new Object();person.name = 'Foo'; \
    person.lastName = 'Bar';return person;}f();");
}

void WebViewPanel::OnRunScriptArray(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){ return [\"foo\", \"bar\"]; }f();");
}

void WebViewPanel::OnRunScriptDOM(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("document.write(\"Hello World!\");");
}

void WebViewPanel::OnRunScriptUndefined(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){var person = new Object();}f();");
}

void WebViewPanel::OnRunScriptNull(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){return null;}f();");
}

void WebViewPanel::OnRunScriptDate(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){var d = new Date('10/08/2017 21:30:40'); \
    var tzoffset = d.getTimezoneOffset() * 60000; \
    return new Date(d.getTime() - tzoffset);}f();");
}

void WebViewPanel::OnRunScriptMessage(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("window.wx.postMessage('This is a web message');");
}

void WebViewPanel::OnRunScriptCustom(wxCommandEvent& WXUNUSED(evt))
{
    wxTextEntryDialog dialog
    (
        this,
        "Please enter JavaScript code to execute",
        wxGetTextFromUserPromptStr,
        m_javascript,
        wxOK | wxCANCEL | wxCENTRE | wxTE_MULTILINE
    );
    if (dialog.ShowModal() != wxID_OK)
        return;

    RunScript(dialog.GetValue());
}

void WebViewPanel::OnAddUserScript(wxCommandEvent& WXUNUSED(evt))
{
    wxString userScript = "window.wx_test_var = 'wxWidgets webview sample';";
    wxTextEntryDialog dialog
    (
        this,
        "Enter the JavaScript code to run as the initialization script that runs before any script in the HTML document.",
        wxGetTextFromUserPromptStr,
        userScript,
        wxOK | wxCANCEL | wxCENTRE | wxTE_MULTILINE
    );
    if (dialog.ShowModal() != wxID_OK)
        return;

    if (!m_browser->AddUserScript(dialog.GetValue()))
        wxLogError("Could not add user script");
}

void WebViewPanel::OnSetCustomUserAgent(wxCommandEvent& WXUNUSED(evt))
{
    wxString customUserAgent = "Mozilla/5.0 (iPhone; CPU iPhone OS 13_1_3 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/13.0.1 Mobile/15E148 Safari/604.1";
    wxTextEntryDialog dialog
    (
        this,
        "Enter the custom user agent string you would like to use.",
        wxGetTextFromUserPromptStr,
        customUserAgent,
        wxOK | wxCANCEL | wxCENTRE
    );
    if (dialog.ShowModal() != wxID_OK)
        return;

    if (!m_browser->SetUserAgent(customUserAgent))
        wxLogError("Could not set custom user agent");
}

void WebViewPanel::OnClearSelection(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->ClearSelection();
}

void WebViewPanel::OnDeleteSelection(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->DeleteSelection();
}

void WebViewPanel::OnSelectAll(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->SelectAll();
}

/**
    * Callback invoked when a loading error occurs
    */
void WebViewPanel::OnError(wxWebViewEvent& evt)
{
#define WX_ERROR_CASE(type) \
    case type: \
    category = #type; \
    break;

    wxString category;
    switch (evt.GetInt())
    {
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_CONNECTION);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_CERTIFICATE);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_AUTH);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_SECURITY);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_NOT_FOUND);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_REQUEST);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_USER_CANCELLED);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_OTHER);
    }

    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": [" << category << "] " << evt.GetString().ToUTF8().data();

    if (wxGetApp().get_mode() == comDevelop) 
    {
        wxLogMessage("%s", "Error; url='" + evt.GetURL() + "', error='" + category + " (" + evt.GetString() + ")'");

        // Show the info bar with an error
        m_info->ShowMessage(wxString::Format(_L("An error occurred loading %s"), evt.GetURL()) + "\n" + "'" + category + "'", wxICON_ERROR);
    }

    UpdateState();
}


SourceViewDialog::SourceViewDialog(wxWindow* parent, wxString source) :
                  wxDialog(parent, wxID_ANY, "Source Code",
                           wxDefaultPosition, wxSize(700,500),
                           wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
{
    wxTextCtrl* text = new wxTextCtrl(this, wxID_ANY, source,
                                      wxDefaultPosition, wxDefaultSize,
                                      wxTE_MULTILINE |
                                      wxTE_RICH |
                                      wxTE_READONLY);

    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(text, 1, wxEXPAND);
    SetSizer(sizer);
}


} // GUI
} // Slic3r
