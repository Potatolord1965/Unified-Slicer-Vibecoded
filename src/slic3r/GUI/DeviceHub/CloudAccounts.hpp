#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "CloudPrinterProvider.hpp"

namespace Slic3r { namespace GUI {

// One account of a printer service that the app keeps signed in.
struct SavedCloudAccount
{
    std::string    key;      // the service's user id (or API key), unique within the service
    std::string    label;    // the service's name for the account (e-mail, user name), UTF-8
    std::string    nickname; // the user's own name for it ("Work"), UTF-8; empty when none
    bool           enabled{true}; // off: kept signed in, but its printers are not listed or used
    nlohmann::json data;     // what the service needs to use this account again (tokens, keys); null when unknown
    bool           expired{false}; // the service refused `data`: the user has to sign in again

    // The nickname, else the service's name, else the key.
    std::string display_name() const { return !nickname.empty() ? nickname : !label.empty() ? label : key; }
};

// Several accounts of one printer service. The service's own code works with one signed-in account
// at a time, the active one: sending, the Printer page, MakerWorld and Nexprint use it. The others
// are kept here, so the Device tab can list their printers with their own tokens and the user can
// switch to them without signing in again. Kept sealed (SecretBox) in
// <data_dir>/cloud_accounts/<provider id>.bin. See docs/HLSD/accounts-tab.md.
//
// Thread safe: background printer fetches write refreshed tokens back with update().
class CloudAccountSet : public std::enable_shared_from_this<CloudAccountSet>
{
public:
    struct Hooks
    {
        std::function<std::string()>               active_key;   // empty while signed out
        std::function<std::string()>               active_label;
        std::function<nlohmann::json()>            capture;      // the active account's sign-in; null when unknown
        std::function<bool(const nlohmann::json&)> apply;        // makes a saved account the active one
        std::function<void()>                      detach;       // local sign-out that leaves the session valid
        // Optional: the service refused the active account's sign-in but still holds it as signed in.
        std::function<bool()>                      active_expired;
        // Optional: the saved accounts changed (added, removed, renamed, turned on or off, new
        // tokens). May run on any thread, never with the set's lock held.
        std::function<void()>                      changed;
    };

    CloudAccountSet(std::string provider_id, Hooks hooks);

    // Saves the active account (a new sign-in, refreshed tokens). Writes only when something changed.
    void                           sync();
    // Every account, the active one included, after a sync().
    std::vector<SavedCloudAccount> accounts();
    // The saved accounts without asking the service for its active one first, so any thread can
    // call it (sends and printer lists run on worker threads). The active account's data may be
    // older than the service's own: use the service itself for that account.
    std::vector<SavedCloudAccount> saved();
    std::string                    active_key() const { return m_hooks.active_key(); }
    // False when the account is unknown or its saved sign-in no longer works.
    bool                           switch_to(const std::string& key);
    // Signs in to one more account: the active one is set aside (still saved) while `login` runs the
    // service's sign-in. When that ends without a new sign-in, the account set aside is active again.
    // A sign-in window may report its sign-in in a queued event after it closes, so that check, and
    // saving the new account, run once the events queued meanwhile have run; `done` runs after them.
    void                           add(const std::function<void()>& login, std::function<void()> done = nullptr);
    // True while add() runs a sign-in: sign-in pages then start signed out (WebView::LoadUrlSignedOut),
    // so a web session the page remembers doesn't sign the account set aside straight back in.
    static bool                    adding();
    // Saves an account signed in on another device (the phone app). One already saved here keeps its own
    // sign-in, unless that is unknown or expired, or the service is
    // signed out. The account becomes the active one when there is none.
    enum class ImportResult { Added, AlreadyHere, Failed };
    ImportResult                   import_account(const std::string& key, const std::string& label, const nlohmann::json& data);
    // Forgets an account. For the active one `sign_out` runs the service's own sign-out, then the next
    // saved account becomes active.
    void                           remove(const std::string& key, const std::function<void()>& sign_out);
    // The user's own name for an account; empty goes back to the service's name.
    void                           set_nickname(const std::string& key, const std::string& nickname);
    // Turns an account on or off. The last account that is on can't be turned off, and turning off
    // the active one makes the next account that is on active. False when nothing changed.
    bool                           set_enabled(const std::string& key, bool enabled);
    // New sign-in data for a saved account that is not active (tokens a background fetch refreshed).
    // Written only while the saved data is still `before`, what the fetch started from: a sign-in
    // saved in the meantime (the user signed in again, or switched to the account) is newer.
    void                           update(const std::string& key, const nlohmann::json& before, const nlohmann::json& data);
    // Whether the service refused a saved account that is not active, asked with `data`.
    void                           set_expired(const std::string& key, const nlohmann::json& data, bool expired);
    // The service refused the active account and signed it out: `data` is the sign-in it had last. The
    // account stays listed, as one to sign in to again.
    void                           set_refused(const std::string& key, const nlohmann::json& data);

private:
    // The saved accounts merged into m_accounts (an account already there keeps its entry).
    // False when the file exists but can't be read now, e.g. while the keychain is locked.
    bool read_locked();
    void load_locked();
    void save_locked();
    // The end of add(): back to account `before` when the sign-in was cancelled, then saves the new account.
    void finish_add(const std::string& before);
    // sync() without notify_changed(), for the methods that notify once at their end.
    void sync_active();
    // Runs Hooks::changed once for the saves made since the last call.
    void notify_changed();

    std::string                    m_provider;
    Hooks                          m_hooks;
    mutable std::mutex             m_mutex;
    bool                           m_loaded{false};
    // The file couldn't be read: it is not written over until it has been read, so the accounts in it
    // aren't lost to a keychain that was locked once.
    bool                           m_unread{false};
    std::vector<SavedCloudAccount> m_accounts;
    std::atomic<bool>              m_changed{false}; // saved since the last notify_changed()
};

// Thrown by a printer fetch when the service no longer takes the account's sign-in.
class AccountExpired : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// The printers of a service's saved accounts besides the active one (those turned on), each listed
// with its own sign-in on a worker thread, at most every 30 s.
class OtherAccountPrinters : public std::enable_shared_from_this<OtherAccountPrinters>
{
public:
    // Lists one account's printers. May change `data` (refreshed tokens), which is then saved.
    // Blocking; throws std::exception with a message for the user, AccountExpired when the user has
    // to sign in again.
    using Fetch = std::function<std::vector<CloudPrinter>(nlohmann::json& data)>;

    OtherAccountPrinters(std::string provider_id, Fetch fetch);

    // The active account's printers (tagged with it) followed by the other accounts' printers known
    // now. Starts a fetch when one is due; the provider is notified when it ends. `error` gets the
    // accounts whose printers could not be listed. A printer two accounts share is listed once.
    // `active_lists_all`: the active list holds the other accounts' printers too (Open Bambu
    // Networking); each of those is tagged with, and named as, the account whose own list has it.
    std::vector<CloudPrinter> merge(std::vector<CloudPrinter>                active,
                                    const std::shared_ptr<CloudAccountSet>& set,
                                    wxString&                               error,
                                    bool                                    active_lists_all = false);
    // Fetches again on the next merge(), e.g. after the active account changed.
    void                      invalidate() { m_last_fetch = 0; }

private:
    std::string               m_provider;
    Fetch                     m_fetch;
    std::mutex                m_mutex;
    std::vector<CloudPrinter> m_printers; // guarded by m_mutex
    wxString                  m_error;    // guarded by m_mutex
    std::atomic<long long>    m_last_fetch{0};
    std::atomic<bool>         m_fetching{false};
};

}} // namespace Slic3r::GUI
