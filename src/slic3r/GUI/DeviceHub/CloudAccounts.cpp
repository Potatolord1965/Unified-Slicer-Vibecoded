#include "CloudAccounts.hpp"

#include <algorithm>
#include <exception>
#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <thread>
#include <utility>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <wx/app.h>
#include <wx/string.h>

#include "libslic3r/Time.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/SecretBox.hpp"

namespace Slic3r { namespace GUI {

namespace {

boost::filesystem::path accounts_file(const std::string& provider)
{
    return boost::filesystem::path(data_dir()) / "cloud_accounts" / (provider + ".bin");
}

std::string purpose(const std::string& provider) { return "cloud-accounts-" + provider; }

} // namespace

CloudAccountSet::CloudAccountSet(std::string provider_id, Hooks hooks) : m_provider(std::move(provider_id)), m_hooks(std::move(hooks)) {}

bool CloudAccountSet::read_locked()
{
    std::string text;
    try {
        boost::nowide::ifstream f(accounts_file(m_provider).string(), std::ios::binary);
        if (!f)
            return true;
        const std::string sealed((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        text = SecretBox::open(sealed, purpose(m_provider));
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Cloud accounts: could not read the saved " << m_provider << " accounts: " << e.what();
        return false;
    }
    // A file that opens but holds no account list is damaged, and is replaced on the next save.
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_array()) {
        BOOST_LOG_TRIVIAL(warning) << "Cloud accounts: the saved " << m_provider << " accounts are damaged";
        return true;
    }
    for (const nlohmann::json& a : j) {
        if (!a.is_object() || !a.contains("key") || !a["key"].is_string() || a["key"].get<std::string>().empty())
            continue;
        const std::string key = a["key"].get<std::string>();
        if (std::any_of(m_accounts.begin(), m_accounts.end(), [&key](const SavedCloudAccount& s) { return s.key == key; }))
            continue;
        SavedCloudAccount acc;
        acc.key   = key;
        acc.label    = a.contains("label") && a["label"].is_string() ? a["label"].get<std::string>() : std::string();
        acc.nickname = a.contains("nickname") && a["nickname"].is_string() ? a["nickname"].get<std::string>() : std::string();
        acc.enabled  = !a.contains("enabled") || !a["enabled"].is_boolean() || a["enabled"].get<bool>();
        acc.data     = a.contains("data") ? a["data"] : nlohmann::json();
        acc.expired  = a.contains("expired") && a["expired"].is_boolean() && a["expired"].get<bool>();
        m_accounts.push_back(std::move(acc));
    }
    return true;
}

void CloudAccountSet::load_locked()
{
    if (m_loaded)
        return;
    m_loaded = true;
    m_unread = !read_locked();
}

void CloudAccountSet::save_locked()
{
    // The file couldn't be read before: read it now, so its accounts are kept. Still unreadable, it
    // stays as it is, and this change only lasts for this session.
    if (m_unread)
        m_unread = !read_locked();
    if (m_unread) {
        BOOST_LOG_TRIVIAL(warning) << "Cloud accounts: not saving the " << m_provider << " accounts over a file that can't be read";
        return;
    }
    nlohmann::json j = nlohmann::json::array();
    for (const SavedCloudAccount& a : m_accounts)
        j.push_back({{"key", a.key}, {"label", a.label}, {"nickname", a.nickname}, {"enabled", a.enabled}, {"data", a.data}, {"expired", a.expired}});
    try {
        SecretBox::write_private_file(accounts_file(m_provider).string(), SecretBox::seal(j.dump(), purpose(m_provider)));
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Cloud accounts: could not save the " << m_provider << " accounts: " << e.what();
    }
    m_changed = true;
}

void CloudAccountSet::notify_changed()
{
    if (m_changed.exchange(false) && m_hooks.changed)
        m_hooks.changed();
}

void CloudAccountSet::sync()
{
    sync_active();
    notify_changed();
}

void CloudAccountSet::sync_active()
{
    const std::string key = m_hooks.active_key();
    if (key.empty())
        return;
    const std::string    label = m_hooks.active_label();
    const nlohmann::json data  = m_hooks.capture();
    const bool           expired = m_hooks.active_expired && m_hooks.active_expired();

    std::lock_guard<std::mutex> lock(m_mutex);
    load_locked();
    auto it = std::find_if(m_accounts.begin(), m_accounts.end(), [&key](const SavedCloudAccount& a) { return a.key == key; });
    if (it == m_accounts.end()) {
        SavedCloudAccount acc;
        acc.key   = key;
        acc.label = label;
        acc.data  = data;
        acc.expired = expired;
        m_accounts.push_back(std::move(acc));
        save_locked();
        return;
    }
    bool changed = false;
    if (!label.empty() && it->label != label) {
        it->label = label;
        changed   = true;
    }
    // Unknown sign-in data (a sign-in from before accounts were kept) never replaces known data.
    if (!data.is_null() && it->data != data) {
        it->data = data;
        changed  = true;
    }
    if (it->expired != expired) {
        it->expired = expired;
        changed     = true;
    }
    if (changed)
        save_locked();
}

std::vector<SavedCloudAccount> CloudAccountSet::accounts()
{
    sync();
    return saved();
}

std::vector<SavedCloudAccount> CloudAccountSet::saved()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    load_locked();
    return m_accounts;
}

bool CloudAccountSet::switch_to(const std::string& key)
{
    sync();
    if (key == m_hooks.active_key())
        return true;
    SavedCloudAccount target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        auto it = std::find_if(m_accounts.begin(), m_accounts.end(), [&key](const SavedCloudAccount& a) { return a.key == key; });
        if (it == m_accounts.end() || it->data.is_null())
            return false;
        target = *it;
    }
    if (!m_hooks.active_key().empty())
        m_hooks.detach();
    const bool ok = m_hooks.apply(target.data) && m_hooks.active_key() == key;
    sync();
    return ok;
}

namespace {
bool s_adding = false;
} // namespace

bool CloudAccountSet::adding() { return s_adding; }

void CloudAccountSet::add(const std::function<void()>& login, std::function<void()> done)
{
    sync();
    const std::string before = m_hooks.active_key();
    if (!before.empty())
        m_hooks.detach();
    {
        struct Adding
        {
            Adding() { s_adding = true; }
            ~Adding() { s_adding = false; }
        } adding;
        login();
    }
    // The sign-in windows are modal, but some (the Bambu sign-in page) close first and
    // report the sign-in in an event queued behind them: decide once that has run. Without a running
    // event loop (tests) or a shared owner, nothing is queued, so decide now.
    std::weak_ptr<CloudAccountSet> weak = weak_from_this();
    if (weak.expired() || wxTheApp == nullptr || !wxApp::IsMainLoopRunning()) {
        finish_add(before);
        if (done)
            done();
        return;
    }
    wxTheApp->CallAfter([weak, before, done = std::move(done)] {
        if (std::shared_ptr<CloudAccountSet> self = weak.lock())
            self->finish_add(before);
        if (done)
            done();
    });
}

void CloudAccountSet::finish_add(const std::string& before)
{
    // Cancelled: back to the account that was in use, with the tokens saved now: a refresh that was
    // running when it was set aside may have replaced them.
    if (!before.empty() && m_hooks.active_key().empty()) {
        nlohmann::json data;
        for (const SavedCloudAccount& a : saved())
            if (a.key == before)
                data = a.data;
        if (!data.is_null())
            m_hooks.apply(data);
    }
    sync();
}

CloudAccountSet::ImportResult CloudAccountSet::import_account(const std::string& key, const std::string& label, const nlohmann::json& data)
{
    if (key.empty() || data.is_null())
        return ImportResult::Failed;
    sync_active();
    const std::string active = m_hooks.active_key();
    // Else the account is saved next to the active one, which stays in use.
    const bool        activate = active.empty() || active == key;
    auto              find     = [this, &key] {
        return std::find_if(m_accounts.begin(), m_accounts.end(), [&key](const SavedCloudAccount& a) { return a.key == key; });
    };
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        if (auto it = find(); it != m_accounts.end() && !it->data.is_null() && !it->expired && !active.empty())
            return ImportResult::AlreadyHere;
    }
    // Before saving, so an account the service refuses isn't left in the list.
    if (activate && !(m_hooks.apply(data) && m_hooks.active_key() == key)) {
        notify_changed();
        return ImportResult::Failed;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = find();
        if (it == m_accounts.end()) {
            it        = m_accounts.emplace(m_accounts.end());
            it->key   = key;
            it->label = label;
        }
        it->data    = data;
        it->expired = false;
        // The service's own code uses the active account, so that one is on.
        if (activate)
            it->enabled = true;
        save_locked();
    }
    notify_changed();
    return ImportResult::Added;
}

void CloudAccountSet::remove(const std::string& key, const std::function<void()>& sign_out)
{
    sync();
    const bool active = !key.empty() && key == m_hooks.active_key();
    if (active)
        sign_out();
    nlohmann::json next;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        m_accounts.erase(std::remove_if(m_accounts.begin(), m_accounts.end(), [&key](const SavedCloudAccount& a) { return a.key == key; }),
                         m_accounts.end());
        if (active) {
            // The next account that is on, else the first one left, which is turned on.
            auto it = std::find_if(m_accounts.begin(), m_accounts.end(), [](const SavedCloudAccount& a) { return !a.data.is_null() && a.enabled; });
            if (it == m_accounts.end()) {
                it = std::find_if(m_accounts.begin(), m_accounts.end(), [](const SavedCloudAccount& a) { return !a.data.is_null(); });
                if (it != m_accounts.end())
                    it->enabled = true;
            }
            if (it != m_accounts.end())
                next = it->data;
        }
        save_locked();
    }
    if (!next.is_null() && m_hooks.active_key().empty()) {
        m_hooks.apply(next);
        sync_active();
    }
    notify_changed();
}

void CloudAccountSet::set_nickname(const std::string& key, const std::string& nickname)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        for (SavedCloudAccount& a : m_accounts)
            if (a.key == key && a.nickname != nickname) {
                a.nickname = nickname;
                save_locked();
            }
    }
    notify_changed();
}

bool CloudAccountSet::set_enabled(const std::string& key, bool enabled)
{
    sync_active();
    const std::string active = m_hooks.active_key();
    std::string       next;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        auto it = std::find_if(m_accounts.begin(), m_accounts.end(), [&key](const SavedCloudAccount& a) { return a.key == key; });
        if (it == m_accounts.end() || it->enabled == enabled)
            return false;
        if (!enabled) {
            auto other = std::find_if(m_accounts.begin(), m_accounts.end(),
                                      [&key](const SavedCloudAccount& a) { return a.key != key && a.enabled && !a.data.is_null(); });
            if (other == m_accounts.end())
                return false;
            if (key == active)
                next = other->key;
        }
        it->enabled = enabled;
        save_locked();
    }
    // The service's own code (sending, the Printer page) keeps using an account that is on.
    if (!next.empty() && !switch_to(next)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (SavedCloudAccount& a : m_accounts)
            if (a.key == key)
                a.enabled = true;
        save_locked();
    }
    notify_changed();
    return next.empty() || m_hooks.active_key() == next;
}

void CloudAccountSet::update(const std::string& key, const nlohmann::json& before, const nlohmann::json& data)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        for (SavedCloudAccount& a : m_accounts)
            if (a.key == key && a.data == before && a.data != data) {
                a.data    = data;
                a.expired = false;
                save_locked();
                break;
            }
    }
    notify_changed();
}

void CloudAccountSet::set_expired(const std::string& key, const nlohmann::json& data, bool expired)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        for (SavedCloudAccount& a : m_accounts)
            // Not a sign-in saved while the service was asked.
            if (a.key == key && a.data == data && a.expired != expired) {
                a.expired = expired;
                save_locked();
                break;
            }
    }
    notify_changed();
}

void CloudAccountSet::set_refused(const std::string& key, const nlohmann::json& data)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        load_locked();
        for (SavedCloudAccount& a : m_accounts)
            if (a.key == key) {
                a.data    = data;
                a.expired = true;
                save_locked();
                break;
            }
    }
    notify_changed();
}

// ---------------------------------------------------------------------------------------------
// OtherAccountPrinters
// ---------------------------------------------------------------------------------------------

OtherAccountPrinters::OtherAccountPrinters(std::string provider_id, Fetch fetch) : m_provider(std::move(provider_id)), m_fetch(std::move(fetch)) {}

std::vector<CloudPrinter> OtherAccountPrinters::merge(std::vector<CloudPrinter>                active,
                                                      const std::shared_ptr<CloudAccountSet>& set,
                                                      wxString&                               error,
                                                      bool                                    active_lists_all)
{
    if (!set)
        return active;
    const std::vector<SavedCloudAccount> accounts   = set->accounts();
    const std::string                    active_key = set->active_key();
    std::vector<SavedCloudAccount>       others;
    wxString                             active_label;
    for (const SavedCloudAccount& a : accounts) {
        if (a.key == active_key)
            active_label = wxString::FromUTF8(a.display_name());
        else if (!a.data.is_null() && a.enabled)
            others.push_back(a);
    }
    if (!active_key.empty())
        for (CloudPrinter& p : active) {
            p.account_key   = active_key;
            p.account_label = active_label;
        }

    const long long now = static_cast<long long>(Slic3r::Utils::get_current_time_utc());
    if (!others.empty() && now - m_last_fetch.load() >= 30 && !m_fetching.exchange(true)) {
        m_last_fetch = now;
        std::weak_ptr<OtherAccountPrinters> weak = shared_from_this();
        std::thread([weak, set, others]() {
            std::shared_ptr<OtherAccountPrinters> self = weak.lock();
            if (!self)
                return;
            std::vector<CloudPrinter> found;
            wxString                  errors;
            for (const SavedCloudAccount& a : others) {
                const wxString label = wxString::FromUTF8(a.display_name());
                nlohmann::json data  = a.data;
                bool           asked = false, expired = false;
                try {
                    for (CloudPrinter p : self->m_fetch(data)) {
                        p.provider_id   = self->m_provider;
                        p.account_key   = a.key;
                        p.account_label = label;
                        found.push_back(std::move(p));
                    }
                    asked = true;
                } catch (const AccountExpired& e) {
                    asked = expired = true;
                    errors += (errors.empty() ? "" : "\n") + label + ": " + wxString::FromUTF8(e.what());
                } catch (const std::exception& e) {
                    errors += (errors.empty() ? "" : "\n") + label + ": " + wxString::FromUTF8(e.what());
                }
                if (data != a.data)
                    set->update(a.key, a.data, data);
                if (asked)
                    set->set_expired(a.key, data, expired);
            }
            {
                std::lock_guard<std::mutex> lock(self->m_mutex);
                self->m_printers = std::move(found);
                self->m_error    = errors;
            }
            self->m_fetching = false;
            CloudPrinterProviders::notify_changed(self->m_provider);
        }).detach();
    }

    // Only accounts still saved and not active: after a switch the account fetched as "other" is
    // the active one and lists its printers itself.
    std::set<std::string> keys, ids;
    for (const SavedCloudAccount& a : others)
        keys.insert(a.key);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (active_lists_all)
        for (CloudPrinter& p : active)
            for (const CloudPrinter& o : m_printers)
                if (o.id == p.id && keys.count(o.account_key)) {
                    p.name          = o.name;
                    p.account_key   = o.account_key;
                    p.account_label = o.account_label;
                    break;
                }
    for (const CloudPrinter& p : active)
        ids.insert(p.id);
    for (const CloudPrinter& p : m_printers)
        if (keys.count(p.account_key) && ids.insert(p.id).second)
            active.push_back(p);
    if (!m_error.empty() && !others.empty())
        error = error.empty() ? m_error : error + "\n" + m_error;
    return active;
}

}} // namespace Slic3r::GUI
