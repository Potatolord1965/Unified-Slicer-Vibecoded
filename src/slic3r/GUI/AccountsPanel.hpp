#pragma once

#include <functional>
#include <string>
#include <vector>

#include <wx/colour.h>
#include <wx/scrolwin.h>
#include <wx/string.h>
#include <wx/timer.h>

class wxBoxSizer;
class wxSizer;
class wxStaticText;
class wxWindow;
class Button;

namespace Slic3r { namespace GUI {

// The Accounts tab: every service the app signs in to, each with a Sign in or Add account button,
// and below it, on branch lines, every account signed in to it with its own Log out button. It holds no sign-in code of its own: printer services go through
// their CloudPrinterProvider (the Device tab's rail), the Unlayered account through ModelSiteView,
// and OrcaCloud through GUI_App. MakerWorld and Nexprint use the Bambu Lab and Elegoo accounts.
// See docs/HLSD/accounts-tab.md.
class AccountsPanel : public wxScrolledWindow
{
public:
    explicit AccountsPanel(wxWindow* parent);
    ~AccountsPanel() override;

    bool Show(bool show = true) override;
    void msw_rescale();
    void on_sys_color_changed();

private:
    struct Row
    {
        wxString name;
        wxString purpose;
        wxColour brand;
        // Null for a site without an account the app can see: the button then runs sign_in()
        // under action_label.
        std::function<bool()>          signed_in;
        std::function<wxString()>      account;
        std::function<void(wxWindow*)> sign_in;
        std::function<void()>          sign_out;
        wxString                       action_label;
        // Optional: false while the service can't be used; install() then offers to fix that.
        std::function<bool()>          available;
        std::function<wxString()>      unavailable_reason;
        std::function<void(wxWindow*)> install;
        // A service signed in to several accounts: while signed in the button adds one more.
        std::function<void(wxWindow*)> add_account;
        // Optional: the status shown while signed in, instead of "Signed in as ...".
        std::function<wxString()>      signed_in_status;
        // More buttons after the main one (an account's Rename, Turn off). A label function that
        // returns an empty label hides its button.
        struct Extra
        {
            std::function<wxString()>      label;
            std::function<void(wxWindow*)> action;
            Button*                        button{nullptr};
        };
        std::vector<Extra>             extras;
        // An account row, on a branch under its service; the last one's branch ends at the row.
        enum class Branch { None, Middle, Last };
        Branch                         branch{Branch::None};
        // A service row whose accounts have rows of their own: while signed in it shows no account.
        bool                           has_accounts{false};
        // Optional: the row is shown only while this is true.
        std::function<bool()>          visible;
        // Optional: the row's name, read on every refresh (an account row of a one-account service).
        std::function<wxString()>      title;

        wxSizer*      line{nullptr};
        wxStaticText* name_text{nullptr};
        wxStaticText* status{nullptr};
        Button*       button{nullptr};
        wxString      shown; // state last shown, so unchanged rows aren't relaid out
    };

    void rebuild();
    void add_section(const wxString& title);
    void add_row(Row row);
    // The account row of a service signed in to one account at a time, shown while it is signed in.
    void add_single_account(const Row& service);
    void update_rows();
    // Asks the services for their printers, which is how a sign-in they no longer take shows up.
    void check_sign_ins();
    void update_row(Row& row);
    // The saved accounts of every service signed in to several, as one string.
    std::string accounts_signature() const;

    wxBoxSizer*      m_list{nullptr};
    Button*          m_phone_button{nullptr};
    std::vector<Row> m_rows;
    std::string      m_accounts_shown; // the saved accounts the rows show, to rebuild when they change
    wxTimer          m_timer;
    int              m_listener{0};
    int              m_ticks{0}; // of m_timer since the last check_sign_ins()
    int              m_busy{0}; // a button's action is running
};

}} // namespace Slic3r::GUI
