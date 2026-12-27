#pragma once

#include <memory>
#include <string>

#include <wx/gdicmn.h>
#include <wx/string.h>

#include "GUI_Utils.hpp"
#include "HttpServer.hpp"
#include "slic3r/Utils/CrealityCloud.hpp"

class Button;
class Label;
class wxWindow;

namespace Slic3r { namespace GUI {

// Creality Cloud sign-in. Opens Creality's own sign-in page in the user's browser and waits on a
// loopback port for the one-time code it hands back, so the app never sees the password. Accounts on
// the China server, where that page isn't known to work, sign in with their password instead.
//
// The browser sign-in is adapted from "Cloud Uploader for Creality" by JaCaL
// (https://github.com/itsJaCaL/orca-plugins, GPL-3.0). See docs/HLSD/creality-cloud.md.
class CrealityLoginDialog : public DPIDialog
{
public:
    explicit CrealityLoginDialog(wxWindow* parent);

    // Shows the dialog; true when it signed an account in.
    static bool sign_in(wxWindow* parent);

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    // False when no port is free.
    bool start_listening();
    // Exchanges the code for a session off the GUI thread and closes the dialog when that worked.
    void finish(const std::string& code);
    void set_status(const wxString& text);

    ::Button*                    m_open{nullptr};
    ::Button*                    m_copy{nullptr};
    ::Label*                     m_status{nullptr};
    CrealityCloud::BrowserSignIn m_page;
    std::string                  m_state; // carried through the page, so only this sign-in's answer counts
    bool                         m_exchanging{false};
    std::shared_ptr<bool>        m_alive{std::make_shared<bool>(true)}; // expires with the window
    HttpServer                   m_server; // last, so it stops before the rest goes
};

}} // namespace Slic3r::GUI
