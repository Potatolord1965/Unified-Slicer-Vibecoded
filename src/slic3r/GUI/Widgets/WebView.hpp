#ifndef slic3r_GUI_WebView_hpp_
#define slic3r_GUI_WebView_hpp_

#include <string>

#include <wx/string.h>
#include <wx/setup.h>
#include <wx/webview.h>
#include <wx/event.h>

class wxWebView;
class wxWindow;

wxDECLARE_EVENT(EVT_WEBVIEW_RECREATED, wxCommandEvent);

class WebView
{
public:
    static wxWebView *CreateWebView(wxWindow *parent, wxString const &url);
#if wxUSE_WEBVIEW_EDGE
    static bool CheckWebViewRuntime();
    static bool DownloadAndInstallWebViewRuntime();
#endif
    static void LoadUrl(wxWebView * webView, wxString const &url);
    // Clears the stored site data (cookies, storage) of the app's web views, then loads `url`, so a
    // sign-in page starts signed out instead of signing a remembered account straight back in. The
    // data is shared by all of the app's web views, so other sites' web sign-ins go too. Loads
    // `url` anyway if the data can't be cleared.
    static void LoadUrlSignedOut(wxWebView * webView, wxString const &url);

    // Returns the URL truncated at the first '?' or '#', so a query/fragment carrying secrets
    // (e.g. a session-handoff token) is never written to a log.
    static wxString RedactUrl(const wxString& url);

    static bool RunScript(wxWebView * webView, wxString const & msg);

    // Opens a link from a web page in the system browser or mail app. Only http, https and mailto
    // links are passed on; any other scheme would start whatever app the OS registered for it.
    static bool OpenExternalLink(const wxString &url);

    // WebKit (macOS, Linux) delivers "wx" messages from every frame, a sub-frame of another origin
    // (an ad in an iframe) included, while the event names only the top-level URL. This adds a user
    // script, before the view loads, that makes the top frame's messages start with a fresh random
    // token a sub-frame never sees, and returns that token. WebView2 delivers top-frame messages
    // only, so on Windows nothing is added and "" is returned.
    static std::string AddTopFrameMessageToken(wxWebView *webView);
    // True for a message the top frame sent, with the token taken off. An empty token (Windows)
    // accepts every message unchanged.
    static bool TakeTopFrameMessage(wxString &message, const std::string &token);

    // Marks "wx" as registered so CreateWebView's deferred add skips the duplicate.
    static void MarkScriptMessageHandlerAdded(wxWebView * webView);

    // On Windows, a WebView2 backend created during a GUI rebuild (language switch) can come up
    // ignoring every navigation. A panel that gets true here recreates its view on first Show().
    static bool NeedsRecreateOnShow();

    // True when the linked WebKitGTK predates 2.42, where accelerated compositing
    // could fail silently on XWayland sessions, so it is forced off as a fallback.
    // False on every other platform. Safe to call before GTK initialises.
    static bool NeedsCompositingWorkaround();

    // True when the linked WebKitGTK is new enough (>= 2.44) to honour
    // WEBKIT_DMABUF_RENDERER_FORCE_SHM, the shared-memory transport switch.
    // False on every other platform. Safe to call before GTK initialises.
    static bool SupportsForceSharedMemory();

    static void RecreateAll();
};

#endif // !slic3r_GUI_WebView_hpp_
