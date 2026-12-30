#include "AnycubicProvider.hpp"
#include "CloudAccounts.hpp"
#include "CloudPrinterProvider.hpp"

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <nlohmann/json.hpp>
#include <wx/colour.h>
#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/AnycubicDialogs.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/AnycubicCloud.hpp"

namespace Slic3r { namespace GUI {

namespace AC = Anycubic;

namespace {

// The cloud is asked at most this often; the Device tab refreshes every few seconds.
constexpr std::chrono::seconds MIN_INTERVAL{20};

// One account's printers, with the progress of their running jobs. Blocking. `session` gets a
// renewed token back. Returns the cloud's code; `error` its message.
int list_printers(AC::Session& session, const std::string& provider, std::vector<CloudPrinter>& out, std::string& error)
{
    AC::Client               client(session);
    std::vector<AC::Printer> printers;
    const int                code = client.printers(printers, error);
    session                       = client.session();
    if (code != AC::CODE_OK)
        return code;
    std::vector<AC::Project> projects;
    std::string              ignored;
    // Progress is a nicety: the list stands without it.
    client.printing_projects(projects, ignored);
    for (const AC::Printer& p : printers) {
        const AC::Project* project = nullptr;
        for (const AC::Project& j : projects)
            if (j.printer_id == p.id)
                project = &j;
        CloudPrinter c;
        c.provider_id = provider;
        c.id          = p.id;
        c.name        = from_u8(p.name);
        c.model       = from_u8(p.model);
        c.online      = p.online;
        c.status      = anycubic_status_text(p, project);
        c.progress    = project != nullptr && p.online ? project->progress : -1;
        if (p.resin())
            c.image = "printer_placeholder_resin";
        out.push_back(std::move(c));
    }
    return AC::CODE_OK;
}

wxString list_error(int code, const std::string& error)
{
    return code == AC::CODE_UNAUTHORIZED ? _L("The Anycubic Cloud sign-in has expired. Sign in again.") :
                                           format_wxstr(_L("Could not reach Anycubic Cloud: %1%"), from_u8(error));
}

} // namespace

struct AnycubicProvider::State
{
    std::mutex                         mutex;
    std::atomic<bool>                  busy{false};
    std::chrono::steady_clock::time_point last_fetch{};
    std::string                        last_key;  // the account last listed
    std::vector<CloudPrinter>          last;
    wxString                           last_error;
    std::string                        rejected_token; // the active account's, when the cloud refused it
    std::map<std::string, std::string> account_of; // printer id -> account key, of every account's printers
};

AnycubicProvider::AnycubicProvider() : m_state(std::make_shared<State>())
{
    const std::string provider = id();
    // Another saved account's printers, with its own token; a renewed token goes back to `data`.
    m_others = std::make_shared<OtherAccountPrinters>(provider, [provider](nlohmann::json& data) {
        AC::Session               session = AC::Session::from_json(data);
        std::vector<CloudPrinter> out;
        std::string               error;
        const int                 code = list_printers(session, provider, out, error);
        data                           = session.to_json();
        if (code == AC::CODE_UNAUTHORIZED || code == AC::CODE_NO_LOGIN)
            throw AccountExpired(_u8L("Signed out. Sign in to this account again on the Accounts tab."));
        if (code != AC::CODE_OK)
            throw std::runtime_error(into_u8(list_error(code, error)));
        return out;
    });
    CloudAccountSet::Hooks hooks;
    hooks.active_key   = [] { return AC::SessionStore::get().valid() ? AC::SessionStore::get().user_id : std::string(); };
    hooks.active_label = [] { return AC::SessionStore::get().label(); };
    hooks.capture      = []() -> nlohmann::json { return AC::SessionStore::get().to_json(); };
    hooks.active_expired = [state = m_state] {
        const std::string           token = AC::SessionStore::get().token;
        std::lock_guard<std::mutex> lock(state->mutex);
        return !token.empty() && token == state->rejected_token;
    };
    hooks.apply        = [this](const nlohmann::json& data) {
        const AC::Session session = AC::Session::from_json(data);
        if (!session.valid() || session.user_id.empty())
            return false;
        AC::SessionStore::set(session);
        {
            std::lock_guard<std::mutex> lock(m_state->mutex);
            m_state->last.clear();
            m_state->last_fetch = {};
        }
        m_others->invalidate();
        return true;
    };
    // Local only: forgets the token; Anycubic has no sign-out call for it.
    hooks.detach  = [] { AC::SessionStore::clear(); };
    m_account_set = std::make_shared<CloudAccountSet>(provider, std::move(hooks));
}

// Anycubic's blue.
wxColour AnycubicProvider::brand_colour() const { return wxColour("#2F6BFF"); }

bool AnycubicProvider::is_logged_in() const { return AC::SessionStore::get().valid(); }

wxString AnycubicProvider::account_name() const
{
    const AC::Session s = AC::SessionStore::get();
    return s.valid() ? from_u8(s.label()) : wxString();
}

void AnycubicProvider::login(wxWindow* parent)
{
    if (anycubic_sign_in(parent)) {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->last_fetch = {};
    }
    CloudPrinterProviders::notify_changed(id());
}

void AnycubicProvider::logout()
{
    AC::SessionStore::clear();
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->last.clear();
        m_state->last_fetch = {};
    }
    CloudPrinterProviders::notify_changed(id());
}

bool AnycubicProvider::handles_printer_preset(const DynamicPrintConfig& config) const
{
    if (const auto* host = config.option<ConfigOptionEnum<PrintHostType>>("host_type"); host != nullptr && host->value == htAnycubicCloud)
        return true;
    const auto* model = config.option<ConfigOptionString>("printer_model");
    return Preset::printer_technology(config) == ptSLA && model != nullptr && boost::istarts_with(model->value, "Anycubic");
}

void AnycubicProvider::refresh_printers(PrintersCallback done)
{
    std::shared_ptr<State>                state  = m_state;
    std::shared_ptr<OtherAccountPrinters> others = m_others;
    std::shared_ptr<CloudAccountSet>      set    = m_account_set;
    // Every account's printers, with the map open_printer() uses to find a printer's account.
    auto finish = [state, others, set, done](std::vector<CloudPrinter> printers, wxString error) {
        printers = others->merge(std::move(printers), set, error);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            for (const CloudPrinter& p : printers)
                state->account_of[p.id] = p.account_key;
        }
        done(std::move(printers), error);
    };

    AC::Session session = AC::SessionStore::get();
    if (!session.valid()) {
        finish({}, {});
        return;
    }
    // A recent list, or the one a fetch in flight will replace, is answered at once.
    bool                      reuse = false;
    std::vector<CloudPrinter> last;
    wxString                  last_error;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        const bool same  = state->last_key == session.user_id;
        const bool fresh = same && std::chrono::steady_clock::now() - state->last_fetch < MIN_INTERVAL;
        reuse            = fresh || state->busy.exchange(true);
        if (reuse && same) {
            last       = state->last;
            last_error = state->last_error;
        }
    }
    if (reuse) {
        finish(std::move(last), last_error);
        return;
    }

    const std::string provider = id();
    std::thread([state, finish, session, provider]() mutable {
        std::vector<CloudPrinter> out;
        std::string               error;
        const std::string         key   = session.user_id;
        const std::string         token = session.token;
        const int                 code = list_printers(session, provider, out, error);
        // A renewed token is kept, unless another account became active meanwhile.
        if (code == AC::CODE_OK)
            AC::SessionStore::keep_renewed(session);
        const wxString message = code == AC::CODE_OK ? wxString() : list_error(code, error);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->last_key   = key;
            state->last       = out;
            state->last_error = message;
            if (code == AC::CODE_UNAUTHORIZED)
                state->rejected_token = token;
            else if (code == AC::CODE_OK)
                state->rejected_token.clear();
            state->last_fetch = std::chrono::steady_clock::now();
        }
        state->busy = false;
        finish(std::move(out), message);
    }).detach();
}

void AnycubicProvider::open_printer(wxWindow* parent, const std::string& printer_id)
{
    std::string key;
    wxString    name;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if (auto it = m_state->account_of.find(printer_id); it != m_state->account_of.end())
            key = it->second;
        for (const CloudPrinter& p : m_state->last)
            if (p.id == printer_id)
                name = p.name;
    }
    AnycubicPrinterRef ref;
    ref.id   = printer_id;
    ref.name = into_u8(name);
    const AC::Session active = AC::SessionStore::get();
    if (key.empty() || key == active.user_id)
        ref.session = active;
    else if (m_account_set)
        for (const SavedCloudAccount& a : m_account_set->saved())
            if (a.key == key)
                ref.session = AC::Session::from_json(a.data);
    if (!ref.session.valid())
        return;
    show_anycubic_printer(parent, ref);
}

}} // namespace Slic3r::GUI
