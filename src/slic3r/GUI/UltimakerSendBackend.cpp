#include "UltimakerSendBackend.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include "GUI.hpp"
#include "I18N.hpp"
#include "UltimakerDialogs.hpp"
#include "VendorSendDialog.hpp"
#include "format.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/UltimakerCloud.hpp"
#include "slic3r/Utils/UltimakerFormats.hpp"
#include <wx/string.h>

namespace Slic3r { namespace GUI {

namespace fs = boost::filesystem;
namespace UM = Ultimaker;

namespace {

constexpr const char* LAN_PREFIX   = "lan:";
constexpr const char* CLOUD_PREFIX = "cloud:";

std::string printer_model_of(const DynamicPrintConfig& cfg)
{
    const auto* model = cfg.option<ConfigOptionString>("printer_model");
    return model != nullptr ? model->value : std::string();
}

// Printers that print over the network: Griffin (UM3, S-series, Factor 4) and MakerBot (Method, Sketch).
bool is_networked_model(const std::string& model)
{
    if (UM::makerbot_machine_for_model(model))
        return true;
    for (const char* name : {"UltiMaker S", "UltiMaker Factor", "UltiMaker 3"})
        if (boost::istarts_with(model, name))
            return true;
    return false;
}

// Uploads to Digital Factory and queues the print on one of the workspace's printers, the way Cura
// prints to a cloud printer. extended_info: um_cluster (cluster id).
class UltimakerCloudHost : public PrintHost
{
public:
    explicit UltimakerCloudHost(std::optional<UM::MakerbotMachine> makerbot) : m_makerbot(std::move(makerbot)) {}

    const char* get_name() const override { return "UltiMaker Digital Factory"; }
    bool        test(wxString& msg) const override
    {
        std::vector<UM::Cluster> clusters;
        std::string              error;
        const int                code = UM::CloudClient(UM::SessionStore::get()).clusters(clusters, error);
        msg                           = from_u8(error);
        return code == UM::CODE_OK;
    }
    wxString get_test_ok_msg() const override { return _L("Connected to UltiMaker Digital Factory."); }
    wxString get_test_failed_msg(wxString& msg) const override
    {
        return format_wxstr("%1%: %2%", _L("Could not connect to UltiMaker Digital Factory"), msg);
    }
    bool                       has_auto_discovery() const override { return false; }
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return "api.ultimaker.com"; }
    bool                       is_cloud() const override { return true; }

    bool upload(PrintHostUpload u, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override
    {
        bool              cancelled = false;
        const std::string dummy;
        auto              report = [&](int pct, const wxString& status) {
            if (!status.empty() && info_fn)
                info_fn(L"set_status", status);
            progress_fn(Http::Progress(0, 0, 100, size_t(std::clamp(pct, 0, 100)), dummy), cancelled);
        };
        auto fail = [&](const wxString& msg) {
            if (!cancelled)
                error_fn(msg);
            return false;
        };
        const UM::Session session = UM::SessionStore::get();
        if (!session.valid())
            return fail(_L("Sign in to UltiMaker Digital Factory first."));

        std::string error;
        report(0, _L("Preparing the file…"));
        fs::path    package;
        std::string name = u.upload_path.stem().string();
        if (m_makerbot) {
            package = u.source_path.parent_path() / (u.source_path.stem().string() + ".makerbot");
            name += ".makerbot";
            if (!UM::write_makerbot(u.source_path, package, *m_makerbot, error))
                return fail(from_u8(error));
        } else {
            package = u.source_path.parent_path() / (u.source_path.stem().string() + ".ufp");
            name += ".ufp";
            if (!UM::make_griffin_compatible(u.source_path, error) || !UM::write_ufp(u.source_path, package, error))
                return fail(from_u8(error));
        }
        struct Cleanup
        {
            fs::path path;
            ~Cleanup()
            {
                boost::system::error_code ec;
                fs::remove(path, ec);
            }
        } cleanup{package};

        report(5, _L("Uploading to Digital Factory…"));
        std::string job_id;
        const int   code = UM::CloudClient(session).print(
            u.extended("um_cluster"), package.string(), name, [&](int pct) { report(5 + pct * 90 / 100, wxString()); },
            [&] { return cancelled; }, job_id, error);
        if (code == UM::CODE_CANCELLED)
            return false;
        if (code == UM::CODE_UNAUTHORIZED)
            return fail(_L("The Digital Factory token has expired or was revoked. Sign in again."));
        if (code != UM::CODE_OK)
            return fail(error.empty() ? _L("Digital Factory did not accept the print.") : from_u8(error));
        report(100, _L("Sent to the printer's queue"));
        return true;
    }

private:
    std::optional<UM::MakerbotMachine> m_makerbot;
};

class UltimakerBackend : public VendorSendBackend
{
public:
    explicit UltimakerBackend(const DynamicPrintConfig& cfg)
        : m_config(cfg), m_model(printer_model_of(cfg)), m_makerbot(UM::makerbot_machine_for_model(m_model))
    {
        const auto* type = cfg.option<ConfigOptionEnum<PrintHostType>>("host_type");
        if (type != nullptr && type->value == htUltiMaker && cfg.has("print_host"))
            m_preset_host = cfg.opt_string("print_host");
    }

    std::string provider_id() const override { return "ultimaker"; }
    bool     needs_sign_in() const override { return true; }
    bool     signed_in() const override { return UM::SessionStore::get().valid(); }
    bool     sign_in(wxWindow* parent) override { return ask_ultimaker_token(parent); }
    void     sign_out() override { UM::SessionStore::clear(); }
    wxString account_label() const override
    {
        const UM::Session s = UM::SessionStore::get();
        return s.valid() ? from_u8(s.label) : _L("not signed in");
    }
    // MakerBot printers print through Digital Factory only.
    bool has_local_printers() const override { return !m_makerbot; }
    // The printer prints with the materials loaded in it; the header names what the file expects.
    bool has_filament_mapping() const override { return false; }
    // A job always goes into the printer's queue and starts when the build plate is confirmed clear.
    bool supports_upload_only() const override { return false; }

    std::vector<SendPrinter> printers() override
    {
        std::vector<SendPrinter> out;
        std::set<std::string>    hosts;
        std::string              cloud_error;

        if (!m_makerbot) {
            auto add_lan = [&](const std::string& host, const std::string& fallback_name) {
                if (host.empty() || !hosts.insert(host).second)
                    return;
                UM::LanClient            client(host);
                UM::SystemInfo           info;
                std::string              error;
                std::vector<UM::Printer> group;
                const bool               online = client.system(info, error) == UM::CODE_OK;
                if (online)
                    client.printers(group, error);
                // A group of several printers: each can be asked for by name.
                if (group.size() > 1) {
                    for (const UM::Printer& p : group) {
                        SendPrinter sp;
                        sp.id     = LAN_PREFIX + host + "|" + p.unique_name;
                        sp.name   = from_u8(p.name);
                        sp.detail = from_u8(UM::model_name(p.variant) + "  " + host);
                        sp.model  = UM::model_name(p.variant);
                        sp.group  = _L("Local network");
                        sp.status = from_u8(UM::status_label(p.status));
                        sp.busy   = !UM::printer_ready(p.status);
                        sp.online = p.status != "unreachable";
                        out.push_back(std::move(sp));
                    }
                    return;
                }
                SendPrinter sp;
                sp.id     = LAN_PREFIX + host;
                sp.name   = from_u8(!info.name.empty() ? info.name : fallback_name);
                sp.model  = UM::model_name(info.variant);
                sp.detail = from_u8((info.variant.empty() ? std::string() : sp.model + "  ") + host);
                sp.group  = _L("Local network");
                sp.online = online;
                sp.status = !online ? _L("Offline") : group.empty() ? _L("Online") : from_u8(UM::status_label(group.front().status));
                sp.busy   = online && !group.empty() && !UM::printer_ready(group.front().status);
                out.push_back(std::move(sp));
            };
            add_lan(m_preset_host, _u8L("UltiMaker printer"));
            for (const UM::Discovered& d : UM::discover_lan(2))
                add_lan(d.host, d.name);
        }

        const UM::Session session = UM::SessionStore::get();
        if (session.valid()) {
            std::vector<UM::Cluster> clusters;
            std::string              error;
            const int                code = UM::CloudClient(session).clusters(clusters, error);
            if (code != UM::CODE_OK)
                cloud_error = code == UM::CODE_UNAUTHORIZED ? _u8L("The Digital Factory token has expired or was revoked. Sign in again.") : error;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_clusters.clear();
            for (const UM::Cluster& c : clusters) {
                SendPrinter sp;
                sp.id     = CLOUD_PREFIX + c.id;
                sp.name   = from_u8(c.name);
                sp.model  = UM::model_name(c.printer_type);
                sp.detail = from_u8(sp.model);
                sp.group  = _L("Digital Factory");
                sp.online = c.online;
                sp.status = !c.online ? _L("Offline") : c.status.empty() ? _L("Online") : from_u8(UM::status_label(c.status));
                out.push_back(std::move(sp));
                m_clusters[c.id] = c;
            }
        }
        if (out.empty() && !cloud_error.empty())
            throw std::runtime_error(cloud_error);
        if (out.empty())
            throw std::runtime_error(m_makerbot ? _u8L("Sign in to UltiMaker Digital Factory to print to this printer.") :
                                                  _u8L("No UltiMaker printer found on the network. Check that it is on the same network, "
                                                       "set its IP address in the printer settings (Connection), or sign in to Digital Factory."));
        return out;
    }

    std::vector<SendOption> options(const SendPrinter&) const override { return {}; }

    PrintHostJob make_job(const SendRequest& req, const boost::filesystem::path&, wxString& error) override
    {
        PrintHostJob job;
        const std::string& id = req.printer_id;
        if (id.rfind(LAN_PREFIX, 0) == 0) {
            std::string       rest = id.substr(std::char_traits<char>::length(LAN_PREFIX));
            const size_t      bar  = rest.find('|');
            const std::string host = rest.substr(0, bar);
            DynamicPrintConfig cfg = m_config;
            cfg.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htUltiMaker));
            cfg.set_key_value("print_host", new ConfigOptionString(host));
            job = PrintHostJob(&cfg);
            if (job.empty()) {
                error = _L("The printer's network settings are incomplete.");
                return job;
            }
            if (bar != std::string::npos)
                job.upload_data.extended_info["um_require_printer"] = rest.substr(bar + 1);
        } else if (id.rfind(CLOUD_PREFIX, 0) == 0) {
            UM::Cluster cluster;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                auto it = m_clusters.find(id.substr(std::char_traits<char>::length(CLOUD_PREFIX)));
                if (it == m_clusters.end()) {
                    error = _L("Choose a printer.");
                    return job;
                }
                cluster = it->second;
            }
            // Digital Factory queues a file for any printer, so check the model here, as Cura does.
            const std::string model = UM::model_name(cluster.printer_type);
            if (!m_model.empty() && !cluster.printer_type.empty() && model != cluster.printer_type && !boost::iequals(model, m_model)) {
                // TRN %1% is the chosen printer's model, %2% the printer the plate was sliced for.
                error = format_wxstr(_L("This printer is an %1%, but the plate was sliced for %2%. Pick the matching printer profile first."),
                                     from_u8(model), from_u8(m_model));
                return job;
            }
            job.printhost                                 = std::make_unique<UltimakerCloudHost>(m_makerbot);
            job.upload_data.extended_info["um_cluster"] = cluster.id;
        } else {
            error = _L("Choose a printer.");
            return job;
        }
        job.upload_data.upload_path = fs::path(into_u8(req.file_name));
        job.upload_data.post_action = PrintHostPostUploadAction::StartPrint;
        return job;
    }

private:
    DynamicPrintConfig                 m_config;
    std::string                        m_model;
    std::optional<UM::MakerbotMachine> m_makerbot;
    std::string                        m_preset_host;
    std::mutex                         m_mutex;
    std::map<std::string, UM::Cluster> m_clusters;
};

} // namespace

std::shared_ptr<VendorSendBackend> make_ultimaker_send_backend(const DynamicPrintConfig& printer_config)
{
    // Only printers with a network connection. The UltiMaker 2 family keeps the usual export and send flow.
    const auto* type     = printer_config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    const bool  has_host = type != nullptr && type->value == htUltiMaker && printer_config.has("print_host") &&
                          !printer_config.opt_string("print_host").empty();
    if (!has_host && !is_networked_model(printer_model_of(printer_config)))
        return nullptr;
    return std::make_shared<UltimakerBackend>(printer_config);
}

}} // namespace Slic3r::GUI
