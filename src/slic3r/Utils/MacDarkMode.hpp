#ifndef slic3r_MacDarkMode_hpp_
#define slic3r_MacDarkMode_hpp_

#include <string>

#include <wx/event.h>

namespace Slic3r {
namespace GUI {

#if __APPLE__
extern bool mac_dark_mode();
extern double mac_max_scaling_factor();
extern void set_miniaturizable(void * window);
void WKWebView_evaluateJavaScript(void * web, wxString const & script, void (*callback)(wxString const &));
void WKWebView_setTransparentBackground(void * web);
void WKWebView_force_display(void * web);
// Gives a WKWebViewConfiguration its own cookies and page storage, kept under `uuid`. Before macOS 14
// an app has only the one persistent store, so they stay in memory instead and end with the page.
void WKWebViewConfiguration_setDataStore(void * configuration, const std::string & uuid);
void set_tag_when_enter_full_screen(bool isfullscreen);
void set_title_colour_after_set_title(void * window);
// Keeps a top-level window (by its GetHandle()) above `parent` while `keep` holds, as a Cocoa child
// window: it stays in sight when the parent is raised and moves with it. wx never attaches dialogs this
// way (it broke modal dialogs across Spaces), so a macOS dialog otherwise falls behind a raised parent.
void keep_window_above(void * window, void * parent, bool keep);
void initGestures(void * view,  wxEvtHandler * handler);
void openFolderForFile(wxString const & file);
void StaticGroup_layoutBadge(void * group, void * badge);
#endif


} // namespace GUI
} // namespace Slic3r

#endif // MacDarkMode_h
