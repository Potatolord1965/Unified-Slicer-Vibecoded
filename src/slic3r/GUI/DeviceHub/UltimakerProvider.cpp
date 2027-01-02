#include "CloudPrinterProvider.hpp"
#include "UltimakerProvider.hpp"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <wx/colour.h>
#include <wx/string.h>

#include "libslic3r/Config.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/UltimakerDialogs.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/UltimakerCloud.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r { namespace GUI {

namespace UM = Ultimaker;

namespace {
constexpr const char* LAN_PREFIX   = "lan:";
constexpr const char* CLOUD_PREFIX = "cloud:";
} // namespace

struct UltimakerProvider::State
{
    std::mutex                                 mutex;
    std::atomic<bool>                          busy{false};
    std::vector<CloudPrinter>                  last;
    std::map<std::string, UltimakerPrinterRef> refs; // CloudPrinter::id -> what the status page needs
    std::string                                refused_token; // the one Digital Factory refused when last asked
};

bool is_ultimaker_printer(const DynamicPrintConfig& config)
{
    if (const auto* host = config.option<ConfigOptionEnum<PrintHostType>>("host_type"); host != nullptr && host->value == htUltiMaker &&
        config.has("print_host") && !config.opt_string("print_host").empty())
        return true;
    const auto* model = config.option<ConfigOptionString>("printer_model");
    return model != nullptr && boost::istarts_with(model->value, "UltiMaker");
}

UltimakerProvider::UltimakerProvider() : m_state(std::make_shared<State>()) {}

// UltiMaker's blue, as in Cura and Digital Factory.
wxColour UltimakerProvider::brand_colour() const { return wxColour("#196EF0"); }

bool UltimakerProvider::is_logged_in() const { return UM::SessionStore::get().valid(); }

bool UltimakerProvider::sign_in_refused() const
{
    const std::string           token = UM::SessionStore::get().token;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return !token.empty() && token == m_state->refused_token;
}

wxString UltimakerProvider::account_name() const
{
    const UM::Session s = UM::SessionStore::get();
    return s.valid() ? from_u8(s.label) : wxString();
}

void UltimakerProvider::login(wxWindow* parent)
{
    if (ask_ultimaker_token(parent))
        CloudPrinterProviders::notify_changed(id());
}

void UltimakerProvider::logout()
{
    UM::SessionStore::clear();
    CloudPrinterProviders::notify_changed(id());
}

bool UltimakerProvider::handles_printer_preset(const DynamicPrintConfig& printer_config) const { return is_ultimaker_printer(printer_config); }

void UltimakerProvider::refresh_printers(PrintersCallback done)
{
    std::shared_ptr<State> state = m_state;
    if (state->busy.exchange(true)) {
        std::lock_guard<std::mutex> lock(state->mutex);
        done(state->last, {});
        return;
    }

    // Printer presets with an UltiMaker print host, read on the GUI thread.
    std::vector<std::pair<std::string, std::string>> preset_hosts; // (preset name, host)
    if (const PresetBundle* bundle = wxGetApp().preset_bundle)
        for (const Preset& preset : bundle->printers) {
            const auto* type = preset.config.option<ConfigOptionEnum<PrintHostType>>("host_type");
            if (preset.is_visible && type != nullptr && type->value == htUltiMaker && preset.config.has("print_host") &&
                !preset.config.opt_string("print_host").empty())
                preset_hosts.emplace_back(preset.name, preset.config.opt_string("print_host"));
        }

    const std::string provider_id = id();
    std::thread([state, done, preset_hosts = std::move(preset_hosts), provider_id]() {
        std::vector<CloudPrinter>                  out;
        std::map<std::string, UltimakerPrinterRef> refs;
        std::set<std::string>                      hosts;
        wxString                                   error;

        auto add_lan = [&](const std::string& host, const std::string& fallback_name) {
            if (!hosts.insert(host).second)
                return;
            UM::LanClient            client(host);
            UM::SystemInfo           info;
            std::string              err;
            std::vector<UM::Printer> printers;
            CloudPrinter             p;
            p.provider_id = provider_id;
            p.id          = LAN_PREFIX + host;
            p.online      = client.system(info, err) == UM::CODE_OK;
            p.name        = from_u8(!info.name.empty() ? info.name : fallback_name);
            p.model       = from_u8(info.variant.empty() ? host : UM::model_name(info.variant) + "  " + host);
            p.status      = p.online ? _L("Online") : _L("Offline");
            if (p.online && client.printers(printers, err) == UM::CODE_OK && !printers.empty()) {
                p.status = from_u8(UM::status_label(printers.front().status));
                std::vector<UM::Job> jobs;
                if (client.jobs(jobs, err) == UM::CODE_OK)
                    for (const UM::Job& j : jobs)
                        if (j.active()) {
                            p.progress = j.progress();
                            break;
                        }
            }
            UltimakerPrinterRef ref;
            ref.name = into_u8(p.name);
            ref.host = host;
            refs[p.id] = ref;
            out.push_back(std::move(p));
        };

        for (const auto& [name, host] : preset_hosts)
            add_lan(host, name);
        for (const UM::Discovered& d : UM::discover_lan(2))
            add_lan(d.host, d.name);

        const UM::Session session = UM::SessionStore::get();
        if (session.valid()) {
            std::vector<UM::Cluster> clusters;
            std::string              err;
            const int                code = UM::CloudClient(session).clusters(clusters, err);
            if (code == UM::CODE_OK || code == UM::CODE_UNAUTHORIZED) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->refused_token = code == UM::CODE_OK ? std::string() : session.token;
            }
            if (code == UM::CODE_OK) {
                for (const UM::Cluster& c : clusters) {
                    CloudPrinter p;
                    p.provider_id = provider_id;
                    p.id          = CLOUD_PREFIX + c.id;
                    p.name        = from_u8(c.name);
                    p.model       = from_u8(UM::model_name(c.printer_type));
                    p.online      = c.online;
                    p.status      = !c.online ? _L("Offline") : c.status.empty() ? _L("Online") : from_u8(UM::status_label(c.status));
                    UltimakerPrinterRef ref;
                    ref.name         = c.name;
                    ref.cluster_id   = c.id;
                    ref.printer_uuid = c.host_printer;
                    ref.host         = c.host_ip;
                    refs[p.id]       = ref;
                    out.push_back(std::move(p));
                }
            } else {
                error = code == UM::CODE_UNAUTHORIZED ? _L("The Digital Factory token has expired or was revoked. Sign in again.") :
                                                        format_wxstr(_L("Could not reach Digital Factory: %1%"), from_u8(err));
            }
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->last = out;
            state->refs = std::move(refs);
        }
        state->busy = false;
        done(std::move(out), error);
    }).detach();
}

void UltimakerProvider::open_printer(wxWindow* parent, const std::string& printer_id)
{
    UltimakerPrinterRef ref;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        auto                        it = m_state->refs.find(printer_id);
        if (it == m_state->refs.end())
            return;
        ref = it->second;
    }
    show_ultimaker_printer(parent, ref);
}

}} // namespace Slic3r::GUI
