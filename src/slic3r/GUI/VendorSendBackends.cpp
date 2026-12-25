// Built-in backends for the per-vendor send dialogs (see VendorSendDialog.hpp).

#include <algorithm>
#include <charconv>
#include <ctime>
#include <stdexcept>
#include <system_error>
#include <cstring>
#include <exception>
#include <functional>
#include <mutex>
#include <tuple>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include "BusyWork.hpp"
#include "DeviceHub/CloudAccounts.hpp"
#include "DeviceHub/CloudPrinterProvider.hpp"
#include "ElegooLoginDialog.hpp"
#include "I18N.hpp"
#include "UltimakerSendBackend.hpp"
#include "VendorSendDialog.hpp"
#include "format.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Config.hpp"
#include "slic3r/Utils/CrealityCloud.hpp"
#include "slic3r/Utils/CrealityPrint.hpp"
#include "slic3r/Utils/ElegooCC2LanPrinterAgent.hpp"
#include "slic3r/Utils/ElegooCloud.hpp"
#include "slic3r/Utils/MarkforgedEiger.hpp"
#include "slic3r/Utils/MarkforgedEigerPrinterAgent.hpp"
#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/SnapmakerCloud.hpp"
#include "slic3r/Utils/SnapmakerTask.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <wx/app.h>
#include <wx/choice.h>
#include <wx/dialog.h>
#include <wx/utils.h>
#include <wx/hyperlink.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

#include "GUI_App.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "libslic3r/Format/STL.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"

namespace Slic3r { namespace GUI {

namespace {

bool parse_int(const std::string& text, int& out)
{
    const char* end = text.data() + text.size();
    const auto  res = std::from_chars(text.data(), end, out);
    return res.ec == std::errc() && res.ptr == end;
}

PrintHostType host_type_of(const DynamicPrintConfig& cfg)
{
    const auto* opt = cfg.option<ConfigOptionEnum<PrintHostType>>("host_type");
    return opt != nullptr ? opt->value : htOctoPrint;
}

std::string print_host_of(const DynamicPrintConfig& cfg) { return cfg.has("print_host") ? cfg.opt_string("print_host") : std::string(); }

PrintHostPostUploadAction action_for(bool start) { return start ? PrintHostPostUploadAction::StartPrint : PrintHostPostUploadAction::None; }

// ---------------------------------------------------------------------------------------------
// Several accounts of one service. A service whose accounts work at once
// (CloudPrinterProvider::accounts_at_once) lists the printers of every saved account, and prints
// with the account each printer belongs to: through the service's own store for the active account,
// else with that account's saved sign-in. Picking a printer never switches the active account.
// ---------------------------------------------------------------------------------------------

// The service's saved accounts, or null when it keeps one account. Safe on worker threads.
std::shared_ptr<CloudAccountSet> account_set_of(const std::string& provider_id)
{
    CloudPrinterProviderPtr provider = CloudPrinterProviders::get(provider_id);
    return provider && provider->accounts_at_once() ? provider->account_set() : nullptr;
}

// The saved accounts other than `active_key` that are turned on, each with the sign-in it was saved with.
std::vector<SavedCloudAccount> other_accounts(const std::string& provider_id, const std::string& active_key)
{
    std::vector<SavedCloudAccount> out;
    if (std::shared_ptr<CloudAccountSet> set = account_set_of(provider_id))
        for (SavedCloudAccount& a : set->saved())
            if (a.key != active_key && !a.data.is_null() && a.enabled)
                out.push_back(std::move(a));
    return out;
}

std::optional<SavedCloudAccount> saved_account(const std::string& provider_id, const std::string& key)
{
    if (std::shared_ptr<CloudAccountSet> set = account_set_of(provider_id))
        for (SavedCloudAccount& a : set->saved())
            if (a.key == key && !a.data.is_null())
                return std::move(a);
    return std::nullopt;
}

wxString label_of(const SavedCloudAccount& a) { return wxString::FromUTF8(a.display_name()); }

// The active Elegoo account's key; empty while signed out.
std::string active_elegoo_account()
{
    ElegooCloud& cloud = ElegooCloud::instance();
    return cloud.signed_in() ? ElegooCloud::account_key(cloud.account()) : std::string();
}

// Runs `fn` with a client of a saved Elegoo account that is not the active one. Tokens the client
// refreshed meanwhile are saved back, so the next use doesn't start from a rotated refresh token.
template<class Fn> void with_elegoo_account(const SavedCloudAccount& account, Fn&& fn)
{
    std::unique_ptr<ElegooCloud> cloud = ElegooCloud::for_account(ElegooCloud::account_from_json(account.data));
    auto save = [&] {
        const nlohmann::json now = ElegooCloud::account_to_json(cloud->account());
        if (now != account.data)
            if (std::shared_ptr<CloudAccountSet> set = account_set_of(ELEGOO_CLOUD_PROVIDER))
                set->update(account.key, account.data, now);
    };
    try {
        fn(*cloud);
    } catch (...) {
        save();
        throw;
    }
    save();
}

// Sends with the account the printer belongs to: through ElegooCloud::instance() while that is the
// active account (it keeps the account's one messaging login), else with the account's saved
// sign-in, so a print to another account's printer leaves the active account as it is.
class ElegooAccountHost : public ElegooCloudHost
{
public:
    explicit ElegooAccountHost(std::string account) : m_account(std::move(account)) {}

    bool upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override
    {
        if (m_account.empty() || m_account == active_elegoo_account())
            return ElegooCloudHost::upload(std::move(upload_data), std::move(progress_fn), std::move(error_fn), std::move(info_fn));
        const std::optional<SavedCloudAccount> account = saved_account(ELEGOO_CLOUD_PROVIDER, m_account);
        if (!account) {
            if (error_fn)
                error_fn(_L("The Elegoo account this printer belongs to was signed out. Sign in to it again on the Accounts tab."));
            return false;
        }
        bool ok = false;
        with_elegoo_account(*account, [&](ElegooCloud& cloud) { ok = upload_with(cloud, upload_data, progress_fn, error_fn, info_fn); });
        return ok;
    }

private:
    std::string m_account; // ElegooCloud::account_key of the printer's account
};

// ---------------------------------------------------------------------------------------------
// Elegoo: account printers through the Elegoo cloud, plus the LAN printer set in the preset. When
// the LAN printer is also on an account, it is listed once, with a choice of cloud or LAN.
// ---------------------------------------------------------------------------------------------

constexpr const char* LAN_ID    = "lan";
constexpr const char* ROUTE_KEY = "send_route";

class ElegooBackend : public VendorSendBackend
{
public:
    explicit ElegooBackend(const DynamicPrintConfig& cfg) : m_config(cfg)
    {
        m_has_lan = host_type_of(cfg) == htElegooLink && !print_host_of(cfg).empty();
    }

    std::string provider_id() const override { return "elegoo"; }
    bool     needs_sign_in() const override { return true; }
    bool     signed_in() const override { return ElegooCloud::instance().signed_in(); }
    bool     has_local_printers() const override { return m_has_lan; }
    bool     sign_in(wxWindow* parent) override { return ElegooLoginDialog::sign_in(parent); }
    void     sign_out() override { ElegooCloud::instance().sign_out(); }
    wxString account_label() const override
    {
        return ElegooCloud::instance().signed_in() ? wxString::FromUTF8(ElegooCloud::instance().account_label()) : _L("not signed in");
    }

    std::vector<SendPrinter> printers() override
    {
        std::vector<SendPrinter>             out;
        std::string                          cloud_error;
        const std::string                    active = active_elegoo_account();
        const std::vector<SavedCloudAccount> others = other_accounts(provider_id(), active);
        std::map<std::string, std::string>   account_of;
        // One account's printers; a printer two accounts share is listed once, with the first.
        auto add = [&](ElegooCloud& cloud, const std::string& key, const wxString& label) {
            for (const ElegooCloudPrinter& p : cloud.printers()) {
                SendPrinter sp;
                sp.id = "cloud:" + p.serial;
                if (!account_of.emplace(sp.id, key).second)
                    continue;
                sp.name   = wxString::FromUTF8(p.name);
                sp.detail = "SN: " + wxString::FromUTF8(p.serial);
                sp.model  = p.model;
                sp.group  = _L("Cloud");
                sp.account = others.empty() ? wxString() : label;
                const int state = cloud.printer_state(p.serial);
                sp.busy   = state == 2;
                sp.status = state == 1 ? _L("Idle") : state == 2 ? _L("Printing") : _L("Status unknown");
                out.push_back(std::move(sp));
            }
        };
        if (!active.empty()) {
            try {
                add(ElegooCloud::instance(), active, wxString::FromUTF8(ElegooCloud::instance().account_label()));
            } catch (const std::exception& e) {
                cloud_error = e.what();
            }
        }
        for (const SavedCloudAccount& a : others) {
            try {
                with_elegoo_account(a, [&](ElegooCloud& cloud) { add(cloud, a.key, label_of(a)); });
            } catch (const std::exception& e) {
                cloud_error += (cloud_error.empty() ? "" : "\n") + (a.label.empty() ? a.key : a.label) + ": " + e.what();
            }
        }
        // The LAN printer's serial number, to find it among the account printers.
        std::string lan_serial;
        if (m_has_lan && !account_of.empty())
            lan_serial = ElegooCC2LanPrinterAgent::lan_serial(print_host_of(m_config), m_config.has("printhost_apikey") ?
                                                                                           m_config.opt_string("printhost_apikey") :
                                                                                           std::string());
        const bool lan_on_account = !lan_serial.empty() && account_of.count("cloud:" + lan_serial) > 0;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_account_of = std::move(account_of);
            m_lan_cloud_id = lan_on_account ? "cloud:" + lan_serial : std::string();
        }
        if (lan_on_account) {
            for (SendPrinter& sp : out)
                if (sp.id == "cloud:" + lan_serial)
                    // TRN %1% is the printer's serial number, %2% its address on the local network.
                    sp.detail = format_wxstr(_L("SN: %1%, LAN: %2%"), wxString::FromUTF8(lan_serial), wxString::FromUTF8(print_host_of(m_config)));
        } else if (m_has_lan) {
            SendPrinter sp;
            sp.id     = LAN_ID;
            sp.name   = m_config.has("printer_model") ? wxString::FromUTF8(m_config.opt_string("printer_model")) : _L("LAN printer");
            sp.detail = wxString::FromUTF8(print_host_of(m_config));
            sp.group  = _L("LAN");
            sp.status = _L("Local network");
            out.push_back(std::move(sp));
        }
        if (out.empty() && !cloud_error.empty())
            throw ElegooCloudError(cloud_error);
        return out;
    }

    SendSlots slots(const SendPrinter& printer) override
    {
        SendSlots s;
        s.system_name = "Canvas";
        if (printer.id.rfind("cloud:", 0) != 0) {
            s.message = _L("Filament mapping is chosen on the printer for LAN prints.");
            return s;
        }
        ElegooCanvasInfo info;
        with_account_of(printer.id, [&](ElegooCloud& cloud) { info = cloud.canvas_info(printer.id.substr(6)); });
        if (!info.connected || info.trays.empty()) {
            s.message = _L("No Canvas is connected. The printer uses the loaded filament.");
            return s;
        }
        s.available            = true;
        s.supports_auto_refill = true;
        s.auto_refill          = info.auto_refill;
        for (const ElegooCanvasTray& t : info.trays) {
            SendSlot slot;
            slot.id     = std::to_string(t.canvas_id) + ":" + std::to_string(t.tray_id);
            slot.label  = wxString::Format("%d%c", t.canvas_id + 1, char('A' + t.tray_id));
            slot.type   = t.filament_type;
            slot.name   = wxString::FromUTF8(t.brand.empty() ? t.filament_name : t.brand + " " + t.filament_name);
            slot.color  = wxColour(wxString::FromUTF8(t.color.empty() ? "#FFFFFF" : t.color));
            slot.loaded = t.loaded();
            s.slots.push_back(std::move(slot));
        }
        return s;
    }

    std::vector<SendOption> options(const SendPrinter& printer) const override
    {
        std::vector<SendOption> o;
        SendOption plate;
        plate.key            = "plate_side";
        plate.label          = _L("Build plate");
        plate.kind           = SendOption::Kind::Choice;
        plate.choices        = {{"A", _L("Side A (PTE)")}, {"B", _L("Side B (PEI)")}};
        plate.default_choice = "A";
        plate.tooltip        = _L("The side of the build plate that faces up.");
        o.push_back(plate);
        SendOption level;
        level.key        = "bed_leveling";
        level.label      = _L("Auto bed leveling");
        level.default_on = true;
        o.push_back(level);
        SendOption lapse;
        lapse.key   = "timelapse";
        lapse.label = _L("Timelapse");
        o.push_back(lapse);
        if (is_lan_too(printer.id)) {
            SendOption route;
            route.key            = ROUTE_KEY;
            route.label          = _L("Send over");
            route.kind           = SendOption::Kind::Choice;
            route.choices        = {{"cloud", _L("Elegoo cloud")}, {"lan", _L("Local network")}};
            route.default_choice = "cloud";
            route.tooltip        = _L("This printer is on your Elegoo account and on this network. Over the local network, "
                                      "the printer uses its loaded filament and the filament mapping is not sent.");
            o.push_back(route);
        }
        return o;
    }

    PrintHostJob make_job(const SendRequest& req, const boost::filesystem::path& default_output, wxString& error) override
    {
        auto opt = [&](const char* key, const char* def) {
            auto it = req.options.find(key);
            return it == req.options.end() ? std::string(def) : it->second;
        };
        PrintHostJob job;
        if (req.printer_id == LAN_ID || (is_lan_too(req.printer_id) && opt(ROUTE_KEY, "cloud") == "lan")) {
            job = PrintHostJob(&m_config);
            if (job.empty()) {
                error = _L("The printer's network settings are incomplete.");
                return job;
            }
            job.upload_data.extended_info = {{"bedType", std::to_string(int(opt("plate_side", "A") == "B" ? btPC : btPTE))},
                                             {"timeLapse", opt("timelapse", "0")},
                                             {"heatedBedLeveling", opt("bed_leveling", "1")}};
        } else if (req.printer_id.rfind("cloud:", 0) == 0) {
            ElegooPrintOptions o;
            o.start_print     = req.start_print;
            o.bed_leveling    = opt("bed_leveling", "1") == "1";
            o.timelapse       = opt("timelapse", "0") == "1";
            o.plate_side      = opt("plate_side", "A") == "B" ? 'B' : 'A';
            o.set_auto_refill = req.options.count("auto_refill") > 0;
            o.auto_refill     = opt("auto_refill", "0") == "1";
            for (const auto& [filament, slot] : req.slot_map) {
                // "<tray>:<slot>", from the dialog's own list; anything else is skipped, not thrown.
                int        tray = 0, index = 0;
                const auto colon = slot.find(':');
                if (colon == std::string::npos || !parse_int(slot.substr(0, colon), tray) || !parse_int(slot.substr(colon + 1), index))
                    continue;
                o.slot_map.push_back({filament, tray, index});
            }
            job.printhost = std::make_unique<ElegooAccountHost>(account_of(req.printer_id));
            ElegooCloudHost::to_extended_info(req.printer_id.substr(6), o, job.upload_data.extended_info);
        } else {
            error = _L("Choose a printer.");
            return job;
        }
        job.upload_data.upload_path = boost::filesystem::path(req.file_name.ToUTF8().data());
        job.upload_data.post_action = action_for(req.start_print);
        (void) default_output;
        return job;
    }

private:
    // The account a listed cloud printer belongs to; empty when unknown (the active account then).
    std::string account_of(const std::string& printer_id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto                        it = m_account_of.find(printer_id);
        return it == m_account_of.end() ? std::string() : it->second;
    }
    // Runs `fn` with the client of the printer's account.
    template<class Fn> void with_account_of(const std::string& printer_id, Fn&& fn)
    {
        const std::string key = account_of(printer_id);
        if (key.empty() || key == active_elegoo_account()) {
            fn(ElegooCloud::instance());
            return;
        }
        const std::optional<SavedCloudAccount> account = saved_account(provider_id(), key);
        if (!account)
            throw ElegooCloudError(_u8L("The Elegoo account this printer belongs to was signed out. Sign in to it again on the Accounts tab."));
        with_elegoo_account(*account, fn);
    }

    // Whether the listed cloud printer is also the preset's LAN printer.
    bool is_lan_too(const std::string& printer_id) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return !m_lan_cloud_id.empty() && printer_id == m_lan_cloud_id;
    }

    DynamicPrintConfig                 m_config;
    bool                               m_has_lan{false};
    mutable std::mutex                 m_mutex;
    std::map<std::string, std::string> m_account_of;   // printer id -> ElegooCloud::account_key, guarded by m_mutex
    std::string                        m_lan_cloud_id; // the cloud id of the preset's LAN printer, guarded by m_mutex
};

// ---------------------------------------------------------------------------------------------
// Creality: the LAN printer set in the preset, and the printers of the Creality Cloud account.
// ---------------------------------------------------------------------------------------------

// Uploads to Creality Cloud and starts the task, the way Creality Print sends a cloud print.
// extended_info: cc_dn, cc_tb, cc_multi, cc_use_cfs, cc_self_test, cc_slots (JSON [{extruder, slot_id, type, color}]).
class CrealityCloudHost : public PrintHost
{
public:
    // `session`: the sign-in of the account the printer belongs to; empty for the one in
    // CrealityCloud::SessionStore when the upload starts.
    explicit CrealityCloudHost(CrealityCloud::Session session = {}) : m_session(std::move(session)) {}

    const char* get_name() const override { return "Creality Cloud"; }
    bool        test(wxString& msg) const override
    {
        std::vector<CrealityCloud::Device> devices;
        std::string                        error;
        const int code = CrealityCloud::Client(CrealityCloud::SessionStore::get()).list_devices(devices, error);
        msg            = wxString::FromUTF8(error);
        return code == CrealityCloud::CODE_OK;
    }
    wxString get_test_ok_msg() const override { return _L("Connected to Creality Cloud."); }
    wxString get_test_failed_msg(wxString& msg) const override { return wxString::Format("%s: %s", _L("Could not connect to Creality Cloud"), msg); }
    bool     has_auto_discovery() const override { return false; }
    bool     can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return "api.crealitycloud.com"; }
    bool                       is_cloud() const override { return true; }

    bool upload(PrintHostUpload u, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override
    {
        namespace CC = CrealityCloud;
        const std::string dummy;
        bool              cancelled = false;
        auto              report    = [&](int pct, const std::string& status) {
            if (!status.empty() && info_fn)
                info_fn(L"set_status", wxString::FromUTF8(status));
            if (progress_fn)
                progress_fn(Http::Progress(0, 0, 100, size_t(std::max(0, pct)), dummy), cancelled);
        };
        auto fail = [&](const std::string& msg) {
            if (error_fn && !cancelled)
                error_fn(wxString::FromUTF8(msg));
            return false;
        };
        const CC::Session session = m_session.valid() ? m_session : CC::SessionStore::get();
        if (!session.valid())
            return fail(_u8L("Sign in to Creality Cloud first."));
        CC::Client        client(session);
        CC::UploadedGcode uploaded;
        std::string       error;
        const std::string name = u.upload_path.filename().string();
        report(0, _u8L("Uploading to Creality Cloud…"));
        int code = client.upload_gcode(u.source_path.string(), name, [&](int pct) { report(pct * 9 / 10, std::string()); },
                                       [&] { return cancelled; }, uploaded, error);
        if (code == CC::CODE_CANCELLED)
            return false;
        if (code != CC::CODE_OK)
            return fail(code == CC::CODE_TOKEN_INVALID ? _u8L("Creality Cloud session expired. Sign in again.") : error);
        if (u.post_action != PrintHostPostUploadAction::StartPrint) {
            report(100, _u8L("Uploaded to your Creality Cloud files"));
            return true;
        }
        report(95, _u8L("Starting print…"));
        const std::string tb = u.extended("cc_tb");
        if (!tb.empty()) {
            std::string ignored; // Creality Print sets the self-test flag right before the task; failure does not block the print.
            client.set_self_test(tb, u.extended("cc_self_test", "1") == "1", ignored);
        }
        std::vector<CC::FilamentSlot> slots;
        const nlohmann::json          js = nlohmann::json::parse(u.extended("cc_slots", "[]"), nullptr, false);
        if (js.is_array())
            for (const auto& e : js)
                slots.push_back({e.value("extruder", 1), e.value("slot_id", ""), e.value("type", ""), e.value("color", "#FFFFFF")});
        const bool multi = u.extended("cc_multi") == "1";
        code = client.add_print_task(u.extended("cc_dn"), uploaded, fs_stem(name), slots, multi, multi && u.extended("cc_use_cfs") == "1" && !slots.empty(),
                                     error);
        if (code != CC::CODE_OK)
            return fail(error.empty() ? _u8L("Creality Cloud did not start the print.") : error);
        report(100, _u8L("Print started"));
        return true;
    }

private:
    CrealityCloud::Session m_session;

    static std::string fs_stem(const std::string& name)
    {
        std::string n = name;
        for (const char* ext : {".gcode", ".3mf"})
            if (n.size() > strlen(ext) && n.compare(n.size() - strlen(ext), strlen(ext), ext) == 0)
                n.erase(n.size() - strlen(ext));
        return n;
    }
};

bool ask_creality_login(wxWindow* parent)
{
    namespace CC = CrealityCloud;
    wxDialog dlg(parent, wxID_ANY, _L("Sign in to Creality Cloud"));
    auto*    s    = new wxBoxSizer(wxVERTICAL);
    auto*    grid = new wxFlexGridSizer(2, dlg.FromDIP(6), dlg.FromDIP(10));
    grid->AddGrowableCol(1, 1);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("Region")), 0, wxALIGN_CENTER_VERTICAL);
    auto* region = new wxChoice(&dlg, wxID_ANY);
    region->Append(_L("Global"));
    region->Append(_L("Mainland China"));
    region->SetSelection(CC::SessionStore::get().region == CC::Region::China ? 1 : 0);
    grid->Add(region, 1, wxEXPAND);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("Email")), 0, wxALIGN_CENTER_VERTICAL);
    auto* account = new wxTextCtrl(&dlg, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(dlg.FromDIP(300), -1));
    grid->Add(account, 1, wxEXPAND);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("Password")), 0, wxALIGN_CENTER_VERTICAL);
    auto* password = new wxTextCtrl(&dlg, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    grid->Add(password, 1, wxEXPAND);
    s->Add(grid, 0, wxEXPAND | wxALL, dlg.FromDIP(14));
    auto* error = new wxStaticText(&dlg, wxID_ANY, wxEmptyString);
    error->SetForegroundColour(wxColour("#FF4D4F"));
    s->Add(error, 0, wxLEFT | wxRIGHT, dlg.FromDIP(14));
    s->Add(dlg.CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, dlg.FromDIP(14));
    dlg.SetSizerAndFit(s);
    dlg.CentreOnParent();
    bool ok = false;
    dlg.Bind(wxEVT_BUTTON, [&](wxCommandEvent& e) {
        if (e.GetId() != wxID_OK) {
            e.Skip();
            return;
        }
        CC::Session  session;
        std::string  err;
        const std::string user = account->GetValue().Trim().Trim(false).ToUTF8().data();
        const std::string pass = password->GetValue().ToUTF8().data();
        const CC::Region  where = region->GetSelection() == 1 ? CC::Region::China : CC::Region::Global;
        int               code  = -1;
        // An account with an @ is an e-mail (type 2); otherwise a phone number with country code (type 1).
        run_busy(&dlg, _L("Sign in to Creality Cloud"), _L("Signing in…"), [&] {
            code = CC::Client::login(where, user.find('@') != std::string::npos ? 2 : 1, user, pass, session, err);
        });
        if (code != CC::CODE_OK || !session.valid()) {
            error->SetLabel(err.empty() ? _L("Sign-in failed. Check the account and password.") : wxString::FromUTF8(err));
            dlg.Layout();
            dlg.Fit();
            return;
        }
        CC::SessionStore::set(session);
        ok = true;
        dlg.EndModal(wxID_OK);
    });
    dlg.ShowModal();
    return ok;
}

std::vector<SendSlot> parse_cfs_boxes(const nlohmann::json& resp, std::vector<std::tuple<std::string, std::string, int, int>>* raw)
{
    std::vector<SendSlot> out;
    const nlohmann::json* boxes = nullptr;
    if (resp.is_object() && resp.contains("boxsInfo") && resp["boxsInfo"].is_object() && resp["boxsInfo"].contains("materialBoxs"))
        boxes = &resp["boxsInfo"]["materialBoxs"];
    else if (resp.is_object() && resp.contains("materialBoxs"))
        boxes = &resp["materialBoxs"];
    if (boxes == nullptr || !boxes->is_array())
        return out;
    for (const auto& box : *boxes) {
        const int box_id = box.value("id", 0);
        if (box.value("type", 0) == 0 && box.value("state", 0) != 1) // inactive CFS; the spool holder (type 1) is always there
            continue;
        for (const auto& mat : box.value("materials", nlohmann::json::array())) {
            const int   slot_id = mat.value("id", 0);
            std::string color   = mat.value("color", "#FFFFFF");
            if (color.size() == 8 && color[0] == '#') // Creality sends "#0RRGGBB"
                color = "#" + color.substr(2);
            SendSlot slot;
            slot.label  = box.value("type", 0) == 1 ? wxString(_L("Ext")) : wxString::Format("%d%c", box_id, char('A' + slot_id));
            slot.type   = mat.value("type", "");
            slot.color  = wxColour(wxString::FromUTF8(color));
            slot.loaded = !slot.type.empty();
            slot.id     = box.value("type", 0) == 1 ? std::string("ext") : "T" + std::to_string(box_id) + std::string(1, char('A' + slot_id));
            out.push_back(slot);
            if (raw)
                raw->emplace_back(slot.type, color, box_id, slot_id);
        }
    }
    return out;
}

class CrealityBackend : public VendorSendBackend
{
public:
    explicit CrealityBackend(const DynamicPrintConfig& cfg) : m_config(cfg)
    {
        m_has_lan = host_type_of(cfg) == htCrealityPrint && !print_host_of(cfg).empty();
    }

    std::string provider_id() const override { return "creality"; }
    bool     needs_sign_in() const override { return true; }
    bool     signed_in() const override { return CrealityCloud::SessionStore::get().valid(); }
    bool     has_local_printers() const override { return m_has_lan; }
    bool     sign_in(wxWindow* parent) override { return ask_creality_login(parent); }
    void     sign_out() override { CrealityCloud::SessionStore::clear(); }
    wxString account_label() const override
    {
        const CrealityCloud::Session s = CrealityCloud::SessionStore::get();
        return s.valid() ? wxString::FromUTF8(s.nickname.empty() ? s.user_id : s.nickname) : _L("not signed in");
    }

    std::vector<SendPrinter> printers() override
    {
        std::vector<SendPrinter> out;
        std::string              cloud_error;
        if (m_has_lan) {
            CrealityPrint             host(&m_config);
            const CrealityPrinterInfo info = host.read_printer_info();
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_info = info;
            }
            SendPrinter sp;
            sp.id     = LAN_ID;
            sp.name   = info.model_name.empty() ? _L("Creality printer") : wxString::FromUTF8(info.model_name);
            sp.detail = wxString::FromUTF8(host.get_host());
            sp.group  = _L("LAN");
            sp.online = info.reachable;
            sp.status = info.reachable ? _L("Idle") : _L("Offline");
            out.push_back(std::move(sp));
        }
        const CrealityCloud::Session session = CrealityCloud::SessionStore::get();
        // The active account first (its session stays empty here: the upload reads the store), then
        // every other saved account with its own session. A printer two accounts share shows once.
        std::vector<std::pair<CrealityCloud::Session, wxString>> accounts;
        if (session.valid())
            accounts.emplace_back(CrealityCloud::Session(), wxString::FromUTF8(session.nickname.empty() ? session.user_id : session.nickname));
        for (const SavedCloudAccount& a : other_accounts(provider_id(), session.valid() ? session.user_id : std::string()))
            if (const CrealityCloud::Session s = CrealityCloud::session_from_json(a.data); s.valid())
                accounts.emplace_back(s, label_of(a));
        std::map<std::string, CrealityCloud::Device>  devices_found;
        std::map<std::string, CrealityCloud::Session> sessions_found;
        for (const auto& [account, label] : accounts) {
            std::vector<CrealityCloud::Device> devices;
            std::string                        error;
            const int code = CrealityCloud::Client(account.valid() ? account : session).list_devices(devices, error);
            if (code != CrealityCloud::CODE_OK) {
                const std::string why = code == CrealityCloud::CODE_TOKEN_INVALID ? _u8L("Creality Cloud session expired. Sign in again.") : error;
                cloud_error += (cloud_error.empty() ? "" : "\n") + (accounts.size() > 1 ? label.utf8_string() + ": " : std::string()) + why;
            }
            for (const CrealityCloud::Device& d : devices) {
                if (!devices_found.emplace(d.dn, d).second)
                    continue;
                sessions_found[d.dn] = account;
                SendPrinter sp;
                sp.id      = "cloud:" + d.dn;
                sp.name    = wxString::FromUTF8(d.name.empty() ? d.model : d.name);
                sp.detail  = wxString::FromUTF8(d.model);
                sp.model   = d.model;
                sp.group   = _L("Creality Cloud");
                sp.account = accounts.size() > 1 ? label : wxString();
                sp.online  = d.online;
                sp.busy    = d.online && d.state == int(CrealityCloud::PrintState::Printing);
                sp.status  = !d.online ? _L("Offline") : sp.busy ? _L("Printing") : _L("Idle");
                out.push_back(std::move(sp));
            }
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_devices  = std::move(devices_found);
            m_sessions = std::move(sessions_found);
        }
        if (out.empty() && !cloud_error.empty())
            throw std::runtime_error(cloud_error);
        if (out.empty() && !session.valid())
            throw std::runtime_error(_u8L("Sign in to Creality Cloud, or set the printer's IP address in the printer settings (Connection)."));
        return out;
    }

    SendSlots slots(const SendPrinter& printer) override
    {
        SendSlots s;
        s.system_name  = "CFS";
        s.enable_label = _L("Enable CFS");
        if (printer.id == LAN_ID) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_lan_slots.clear();
            if (!m_info.multi_color || m_info.boxes_json.empty()) {
                s.message = m_info.no_cfs ? _L("No CFS is connected. Printing will be done using rack colors.") :
                                            _L("This printer has no CFS. Printing will be done using rack colors.");
                return s;
            }
            std::vector<std::tuple<std::string, std::string, int, int>> raw;
            s.slots = parse_cfs_boxes(nlohmann::json::parse(m_info.boxes_json, nullptr, false), &raw);
            for (size_t i = 0; i < s.slots.size(); ++i) {
                s.slots[i].id = std::to_string(i);
                m_lan_slots.push_back({std::get<0>(raw[i]), std::get<1>(raw[i]), std::get<2>(raw[i]), std::get<3>(raw[i])});
            }
            s.available = !s.slots.empty();
            return s;
        }
        CrealityCloud::Device d;
        if (!find(printer.id, d) || !d.multi_color) {
            s.message = _L("This printer has no CFS. Printing will be done using rack colors.");
            return s;
        }
        // The telemetry may carry the CFS contents; otherwise offer the slots without their filament.
        nlohmann::json values;
        std::string    error;
        if (!d.tb_id.empty() && CrealityCloud::Client(session_of(printer.id)).telemetry(d.tb_id, values, error) == CrealityCloud::CODE_OK) {
            for (const char* key : {"boxsInfo", "materialBoxs"}) {
                if (!values.contains(key))
                    continue;
                nlohmann::json v = values[key];
                if (v.is_string())
                    v = nlohmann::json::parse(v.get<std::string>(), nullptr, false);
                nlohmann::json wrapped = nlohmann::json::object();
                wrapped[key]           = v;
                s.slots                = parse_cfs_boxes(wrapped, nullptr);
                if (!s.slots.empty())
                    break;
            }
        }
        if (s.slots.empty())
            for (int i = 0; i < 4; ++i) {
                SendSlot slot;
                slot.id     = "T1" + std::string(1, char('A' + i));
                slot.label  = wxString::Format("1%c", char('A' + i));
                slot.type   = "?";
                slot.color  = wxColour("#BFBFBF");
                slot.name   = _L("Filament not reported by the cloud");
                s.slots.push_back(slot);
            }
        s.available = true;
        return s;
    }

    std::vector<SendOption> options(const SendPrinter&) const override
    {
        SendOption calib;
        calib.key        = "self_test";
        calib.label      = _L("Print Calibration");
        calib.default_on = true;
        calib.tooltip    = _L("Runs the printer's leveling and calibration before the print starts.");
        return {calib};
    }

    PrintHostJob make_job(const SendRequest& req, const boost::filesystem::path&, wxString& error) override
    {
        auto opt = [&](const char* key, const char* def) {
            auto it = req.options.find(key);
            return it == req.options.end() ? std::string(def) : it->second;
        };
        PrintHostJob job;
        if (req.printer_id == LAN_ID) {
            job = PrintHostJob(&m_config);
            if (job.empty()) {
                error = _L("The printer's network settings are incomplete.");
                return job;
            }
            job.upload_data.extended_info["enableSelfTest"] = opt("self_test", "1");
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const auto& [filament, slot_id] : req.slot_map) {
                const size_t idx = std::stoul(slot_id);
                if (idx >= m_lan_slots.size())
                    continue;
                const Slot& s = m_lan_slots[idx];
                // The firmware matches by G-code tool (T1A for the first filament, ...), not by CFS slot.
                job.upload_data.extended_info["colorMatch_" + std::to_string(filament)] =
                    "T1" + std::string(1, char('A' + filament)) + "\t" + s.type + "\t" + s.color + "\t" + std::to_string(s.box) + "\t" +
                    std::to_string(s.material);
            }
        } else {
            CrealityCloud::Device d;
            if (!find(req.printer_id, d)) {
                error = _L("Choose a printer.");
                return job;
            }
            const DynamicPrintConfig full    = wxGetApp().preset_bundle->full_config();
            const auto*              types   = full.option<ConfigOptionStrings>("filament_type");
            const auto*              colours = full.option<ConfigOptionStrings>("filament_colour");
            nlohmann::json           slots   = nlohmann::json::array();
            for (const auto& [filament, slot_id] : req.slot_map) {
                if (slot_id == "ext")
                    continue;
                slots.push_back({{"extruder", filament + 1},
                                 {"slot_id", slot_id},
                                 {"type", types && size_t(filament) < types->values.size() ? types->values[filament] : ""},
                                 {"color", colours && size_t(filament) < colours->values.size() ? colours->values[filament] : "#FFFFFF"}});
            }
            // The session as it is now, so switching accounts before the upload ends doesn't change it.
            job.printhost                 = std::make_unique<CrealityCloudHost>(session_of(req.printer_id));
            job.upload_data.extended_info = {{"cc_dn", d.dn},
                                             {"cc_tb", d.tb_id},
                                             {"cc_multi", d.multi_color ? "1" : "0"},
                                             {"cc_use_cfs", opt("use_slots", "1")},
                                             {"cc_self_test", opt("self_test", "1")},
                                             {"cc_slots", slots.dump()}};
        }
        job.upload_data.upload_path = boost::filesystem::path(req.file_name.ToUTF8().data());
        job.upload_data.post_action = action_for(req.start_print);
        return job;
    }

private:
    struct Slot
    {
        std::string type, color;
        int         box, material;
    };
    bool find(const std::string& id, CrealityCloud::Device& out)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto                        it = m_devices.find(id.rfind("cloud:", 0) == 0 ? id.substr(6) : id);
        if (it == m_devices.end())
            return false;
        out = it->second;
        return true;
    }
    // The session of the account a cloud printer belongs to.
    CrealityCloud::Session session_of(const std::string& id)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            auto                        it = m_sessions.find(id.rfind("cloud:", 0) == 0 ? id.substr(6) : id);
            if (it != m_sessions.end() && it->second.valid())
                return it->second;
        }
        return CrealityCloud::SessionStore::get();
    }

    DynamicPrintConfig                            m_config;
    bool                                          m_has_lan{false};
    std::mutex                                    m_mutex;
    CrealityPrinterInfo                           m_info;
    std::vector<Slot>                             m_lan_slots;
    std::map<std::string, CrealityCloud::Device>  m_devices;
    // Per device: its account's session, empty for the active account. Guarded by m_mutex.
    std::map<std::string, CrealityCloud::Session> m_sessions;
};

// ---------------------------------------------------------------------------------------------
// Snapmaker: the LAN printer set in the preset, and the U1 printers of the Snapmaker ID account.
// Before a print starts, both set the U1's print task config (which head prints each filament, bed
// leveling, flow calibration, timelapse) and read it back; see docs/HLSD/snapmaker-print-setup.md.
// ---------------------------------------------------------------------------------------------

namespace SMT = SnapmakerTask;

wxString task_error_message(SMT::Result result, const std::string& detail)
{
    switch (result) {
    case SMT::Result::Ok: return {};
    case SMT::Result::Busy: return _L("The printer is busy. Wait until it is idle, or send the file without printing.");
    case SMT::Result::Rejected:
        // TRN %1% is the printer's own error message.
        return format_wxstr(_L("The printer refused the toolhead settings: %1%"), detail.empty() ? std::string("?") : detail);
    case SMT::Result::NotConfirmed: return _L("The printer did not confirm the toolhead settings. Nothing was printed.");
    case SMT::Result::NoStatus:
    default:
        return detail.empty() ? _L("Could not read the printer's toolheads.") :
                                // TRN %1% is the network or printer error.
                                format_wxstr(_L("Could not read the printer's toolheads: %1%"), detail);
    }
}

// The edits a U1 print gets on its uploaded copy: start G-code preferences and the assigned heads'
// colours. Returns the file to upload, `source` itself when nothing changed or the file is not G-code.
boost::filesystem::path prepare_u1_gcode(const boost::filesystem::path& source, const SMT::Settings& settings,
                                         const std::vector<SMT::Head>& heads)
{
    if (!boost::iequals(source.extension().string(), ".gcode"))
        return source;
    boost::filesystem::path out = source;
    out += ".u1";
    try {
        std::string gcode;
        load_string_file(source, gcode);
        if (SMT::apply_startup_preferences(gcode, settings.prefs) + SMT::recolor_gcode(gcode, settings.mapping, heads) == 0)
            return source;
        save_string_file(out, gcode);
    } catch (const std::exception& e) {
        // The edits only refine the print; the file as sliced still prints.
        BOOST_LOG_TRIVIAL(warning) << "Snapmaker U1: G-code not adjusted: " << e.what();
        boost::system::error_code ec;
        boost::filesystem::remove(out, ec);
        return source;
    }
    return out;
}

// Moonraker on the LAN, from the preset's print host.
struct U1Lan
{
    std::string base;
    std::string api_key;

    explicit U1Lan(const DynamicPrintConfig& cfg)
    {
        base = boost::algorithm::trim_copy(print_host_of(cfg));
        if (!base.empty() && base.find("://") == std::string::npos)
            base = "http://" + base;
        while (!base.empty() && base.back() == '/')
            base.pop_back();
        api_key = cfg.has("printhost_apikey") ? cfg.opt_string("printhost_apikey") : std::string();
    }

    // Moonraker's {"error": {"message": ...}}, or `fallback`.
    static std::string error_of(const std::string& body, const std::string& fallback)
    {
        const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
        if (j.is_object() && j.contains("error") && j["error"].is_object() && j["error"].contains("message") && j["error"]["message"].is_string())
            return j["error"]["message"].get<std::string>();
        return fallback;
    }

    bool request(Http http, nlohmann::json& result, std::string& error) const
    {
        if (!api_key.empty())
            http.header("X-Api-Key", api_key);
        bool ok = false;
        http.timeout_connect(5)
            .timeout_max(20)
            .on_complete([&](std::string body, unsigned status) {
                const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
                if (status == 200 && j.is_object() && j.contains("result")) {
                    result = j["result"];
                    ok     = true;
                } else
                    error = error_of(body, "HTTP " + std::to_string(status));
            })
            .on_error([&](std::string body, std::string err, unsigned status) {
                error = error_of(body, status > 0 ? err + " (HTTP " + std::to_string(status) + ")" : err);
            })
            .perform_sync();
        return ok;
    }

    SMT::Transport transport() const
    {
        SMT::Transport t;
        t.query = [this](nlohmann::json& result, std::string& error) {
            return request(Http::get(base + "/printer/objects/query?" + SMT::status_query_string()), result, error);
        };
        t.run = [this](const std::string& script, std::string& error) {
            Http http = Http::post(base + "/printer/gcode/script");
            http.header("Content-Type", "application/json").set_post_body(nlohmann::json{{"script", script}}.dump());
            nlohmann::json result;
            return request(std::move(http), result, error);
        };
        return t;
    }
};

// The preset's LAN print host, with the U1 print setup applied before its upload.
class SnapmakerLanHost : public PrintHost
{
public:
    SnapmakerLanHost(std::unique_ptr<PrintHost> inner, U1Lan lan) : m_inner(std::move(inner)), m_lan(std::move(lan)) {}

    const char* get_name() const override { return m_inner->get_name(); }
    bool        test(wxString& msg) const override { return m_inner->test(msg); }
    wxString    get_test_ok_msg() const override { return m_inner->get_test_ok_msg(); }
    wxString    get_test_failed_msg(wxString& msg) const override { return m_inner->get_test_failed_msg(msg); }
    bool        has_auto_discovery() const override { return m_inner->has_auto_discovery(); }
    bool        can_test() const override { return m_inner->can_test(); }
    PrintHostPostUploadActions get_post_upload_actions() const override { return m_inner->get_post_upload_actions(); }
    std::string get_host() const override { return m_inner->get_host(); }

    bool upload(PrintHostUpload u, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override
    {
        SMT::Settings settings;
        if (u.post_action != PrintHostPostUploadAction::StartPrint || !SMT::from_extended_info(u.extended_info, settings))
            return m_inner->upload(std::move(u), std::move(progress_fn), std::move(error_fn), std::move(info_fn));
        if (info_fn)
            info_fn(L"set_status", _L("Setting up the toolheads…"));
        SMT::Status       status;
        std::string       detail;
        const SMT::Result result = SMT::apply(m_lan.transport(), settings, status, detail);
        if (result != SMT::Result::Ok) {
            if (error_fn)
                error_fn(task_error_message(result, detail));
            return false;
        }
        const boost::filesystem::path original = u.source_path;
        u.source_path                          = prepare_u1_gcode(original, settings, status.heads);
        const boost::filesystem::path prepared = u.source_path;
        const bool ok = m_inner->upload(std::move(u), std::move(progress_fn), std::move(error_fn), std::move(info_fn));
        if (prepared != original) {
            boost::system::error_code ec;
            boost::filesystem::remove(prepared, ec);
        }
        return ok;
    }

private:
    std::unique_ptr<PrintHost> m_inner;
    U1Lan                      m_lan;
};

// Uploads to Snapmaker's storage and sends the printer the print command over Snapmaker's broker,
// the way Snapmaker Orca sends a cloud print.
// extended_info: sm_id (account device id), sm_sn, sm_name, sm_firmware, and the print setup (SnapmakerTask).
class SnapmakerCloudHost : public PrintHost
{
public:
    const char* get_name() const override { return "Snapmaker Cloud"; }
    bool        test(wxString& msg) const override
    {
        std::vector<SnapmakerCloud::Device> devices;
        std::string                         error;
        const int code = SnapmakerCloud::Client(SnapmakerCloud::SessionStore::get()).list_devices(devices, error);
        msg            = wxString::FromUTF8(error);
        return code == SnapmakerCloud::CODE_OK;
    }
    wxString get_test_ok_msg() const override { return _L("Connected to Snapmaker Cloud."); }
    wxString get_test_failed_msg(wxString& msg) const override { return wxString::Format("%s: %s", _L("Could not connect to Snapmaker Cloud"), msg); }
    bool     has_auto_discovery() const override { return false; }
    bool     can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return "api.snapmaker.com"; }
    bool                       is_cloud() const override { return true; }

    bool upload(PrintHostUpload u, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override
    {
        namespace SC = SnapmakerCloud;
        const std::string dummy;
        bool              cancelled = false;
        auto              report    = [&](int pct, const wxString& status) {
            if (!status.empty() && info_fn)
                info_fn(L"set_status", status);
            if (progress_fn)
                progress_fn(Http::Progress(0, 0, 100, size_t(std::max(0, pct)), dummy), cancelled);
        };
        auto fail = [&](const wxString& msg) {
            if (error_fn && !cancelled)
                error_fn(msg);
            return false;
        };
        const SC::Session session = SC::SessionStore::get();
        if (!session.valid())
            return fail(_L("Sign in to Snapmaker first."));
        SC::Device device;
        device.id       = u.extended("sm_id");
        device.sn       = u.extended("sm_sn");
        device.name     = u.extended("sm_name");
        device.firmware = u.extended("sm_firmware");
        SC::Client    client(session);
        std::string   error;
        const bool    start = u.post_action == PrintHostPostUploadAction::StartPrint;
        SMT::Settings settings;
        boost::filesystem::path source = u.source_path;
        if (start && SMT::from_extended_info(u.extended_info, settings)) {
            report(0, _L("Setting up the toolheads…"));
            SMT::Status status;
            SMT::Result result = SMT::Result::NoStatus;
            const int   code   = client.apply_task(device, settings, status, result, error);
            if (code == SC::CODE_UNAUTHORIZED)
                return fail(_L("Snapmaker session expired. Sign in again."));
            if (code != SC::CODE_OK || result != SMT::Result::Ok)
                return fail(task_error_message(code != SC::CODE_OK ? SMT::Result::NoStatus : result, error));
            source = prepare_u1_gcode(u.source_path, settings, status.heads);
        }
        struct Cleanup
        {
            boost::filesystem::path path;
            ~Cleanup()
            {
                boost::system::error_code ec;
                if (!path.empty())
                    boost::filesystem::remove(path, ec);
            }
        } cleanup{source != u.source_path ? source : boost::filesystem::path()};
        SC::Uploaded uploaded;
        report(2, _L("Uploading to Snapmaker Cloud…"));
        int code = client.upload(source.string(), u.upload_path.filename().string(), device.id,
                                 [&](int pct) { report(2 + pct * 88 / 100, wxString()); }, [&] { return cancelled; }, uploaded, error);
        if (code == SC::CODE_CANCELLED)
            return false;
        if (code != SC::CODE_OK)
            return fail(code == SC::CODE_UNAUTHORIZED ? _L("Snapmaker session expired. Sign in again.") : wxString::FromUTF8(error));
        report(92, start ? _L("Starting print…") : _L("Sending to the printer…"));
        code = client.start_print(device, uploaded, start, 0, error);
        if (code != SC::CODE_OK)
            return fail(error.empty() ? _L("The printer did not accept the print.") : wxString::FromUTF8(error));
        report(100, start ? _L("Print started") : _L("Sent to the printer"));
        return true;
    }
};

class SnapmakerBackend : public VendorSendBackend
{
public:
    explicit SnapmakerBackend(const DynamicPrintConfig& cfg) : m_config(cfg) { m_has_lan = !print_host_of(cfg).empty(); }

    bool needs_sign_in() const override { return true; }
    bool signed_in() const override { return SnapmakerCloud::SessionStore::get().valid(); }
    bool has_local_printers() const override { return m_has_lan; }
    bool sign_in(wxWindow*) override
    {
        if (wxGetApp().getAgent() == nullptr)
            return false;
        // Snapmaker ID signs in through its own web page, in the shared login window.
        wxGetApp().ShowUserLogin(true, SNAPMAKER_CLOUD_PROVIDER);
        // The window hands the token over after it closes; let that run before checking.
        wxTheApp->ProcessPendingEvents();
        return signed_in();
    }
    void     sign_out() override { SnapmakerCloud::SessionStore::clear(); }
    wxString account_label() const override
    {
        const SnapmakerCloud::Session s = SnapmakerCloud::SessionStore::get();
        if (!s.valid())
            return _L("not signed in");
        return wxString::FromUTF8(!s.nickname.empty() ? s.nickname : !s.account.empty() ? s.account : s.user_id);
    }

    std::vector<SendPrinter> printers() override
    {
        std::vector<SendPrinter> out;
        if (m_has_lan) {
            SendPrinter sp;
            sp.id     = LAN_ID;
            sp.name   = _L("Snapmaker printer");
            sp.detail = wxString::FromUTF8(print_host_of(m_config));
            sp.group  = _L("LAN");
            sp.status = _L("Ready");
            out.push_back(std::move(sp));
        }
        std::string                   cloud_error;
        const SnapmakerCloud::Session session = SnapmakerCloud::SessionStore::get();
        if (session.valid()) {
            std::vector<SnapmakerCloud::Device> devices;
            std::string                         error;
            const int code = SnapmakerCloud::Client(session).list_devices(devices, error);
            if (code != SnapmakerCloud::CODE_OK)
                cloud_error = code == SnapmakerCloud::CODE_UNAUTHORIZED ? _u8L("Snapmaker session expired. Sign in again.") : error;
            std::lock_guard<std::mutex> lock(m_mutex);
            m_devices.clear();
            for (const SnapmakerCloud::Device& d : devices) {
                SendPrinter sp;
                sp.id     = "cloud:" + d.sn;
                sp.name   = wxString::FromUTF8(d.name.empty() ? d.model : d.name);
                sp.detail = wxString::FromUTF8(d.model.empty() ? d.sn : d.model);
                sp.model  = d.model;
                sp.group  = _L("Snapmaker Cloud");
                sp.online = d.online;
                sp.status = d.online ? _L("Online") : _L("Offline");
                out.push_back(std::move(sp));
                m_devices[d.sn] = d;
            }
        }
        if (out.empty() && !cloud_error.empty())
            throw std::runtime_error(cloud_error);
        if (out.empty() && !session.valid())
            throw std::runtime_error(_u8L("Sign in to Snapmaker, or set the printer's IP address in the printer settings (Connection)."));
        return out;
    }

    // The four toolheads and what is loaded in each.
    SendSlots slots(const SendPrinter& printer) override
    {
        SendSlots   s;
        s.system_name = _L("Toolheads");
        SMT::Status status;
        std::string error;
        bool        read = false;
        if (printer.id == LAN_ID) {
            nlohmann::json result;
            read = U1Lan(m_config).transport().query(result, error) && SMT::parse_status(result, status);
        } else {
            SnapmakerCloud::Device d;
            if (!find(printer.id, d) || !d.online) {
                s.message = _L("The printer is offline. It will use the toolheads it is set to.");
                return s;
            }
            read = SnapmakerCloud::Client(SnapmakerCloud::SessionStore::get()).read_task(d, status, error) == SnapmakerCloud::CODE_OK;
        }
        if (!read) {
            s.message = task_error_message(SMT::Result::NoStatus, error);
            return s;
        }
        s.available = true;
        for (const SMT::Head& h : status.heads) {
            SendSlot slot;
            slot.id     = std::to_string(h.id);
            slot.label  = wxString::Format("%d", h.id + 1);
            slot.type   = h.type;
            // TRN %1% is the toolhead number, %2% what is loaded in it, e.g. "Head 2: Snapmaker PLA".
            slot.name   = format_wxstr(_L("Head %1%: %2%"), h.id + 1, boost::algorithm::trim_copy(h.vendor + " " + h.type));
            slot.color  = wxColour(wxString::FromUTF8(h.color));
            slot.loaded = h.loaded;
            s.slots.push_back(std::move(slot));
        }
        return s;
    }

    std::vector<SendOption> options(const SendPrinter&) const override
    {
        std::vector<SendOption> o;
        SendOption level;
        level.key        = "bed_leveling";
        level.label      = _L("Auto bed leveling");
        level.default_on = true;
        o.push_back(level);
        SendOption flow;
        flow.key     = "flow_calibration";
        flow.label   = _L("Flow dynamics calibration");
        flow.tooltip = _L("Calibrate the flow of each used toolhead before printing.");
        o.push_back(flow);
        SendOption lapse;
        lapse.key        = "timelapse";
        lapse.label      = _L("Timelapse");
        lapse.default_on = true;
        o.push_back(lapse);
        return o;
    }
    bool has_filament_mapping() const override { return true; }

    PrintHostJob make_job(const SendRequest& req, const boost::filesystem::path&, wxString& error) override
    {
        PrintHostJob job;
        if (req.printer_id == LAN_ID) {
            PrintHostJob inner(&m_config);
            if (inner.empty()) {
                error = _L("The printer's network settings are incomplete.");
                return job;
            }
            job.printhost = std::make_unique<SnapmakerLanHost>(std::move(inner.printhost), U1Lan(m_config));
        } else {
            SnapmakerCloud::Device d;
            if (!find(req.printer_id, d)) {
                error = _L("Choose a printer.");
                return job;
            }
            if (!d.online) {
                error = _L("The printer is offline.");
                return job;
            }
            job.printhost                 = std::make_unique<SnapmakerCloudHost>();
            job.upload_data.extended_info = {{"sm_id", d.id}, {"sm_sn", d.sn}, {"sm_name", d.name}, {"sm_firmware", d.firmware}};
        }
        if (req.start_print) {
            auto opt = [&](const char* key, bool def) {
                auto it = req.options.find(key);
                return it == req.options.end() ? def : it->second == "1";
            };
            SMT::Settings settings;
            std::map<int, int> chosen;
            for (const auto& [filament, slot] : req.slot_map) {
                int head = -1;
                if (parse_int(slot, head) && head >= 0 && head < SMT::HEAD_COUNT)
                    chosen[filament] = head;
            }
            // Only when the heads were read: otherwise the printer keeps its own mapping.
            if (!chosen.empty())
                settings.mapping = SMT::complete_mapping(chosen, req.filament_ids);
            settings.prefs.leveling         = opt("bed_leveling", true);
            settings.prefs.flow_calibration = opt("flow_calibration", false);
            settings.prefs.timelapse        = opt("timelapse", true);
            SMT::to_extended_info(settings, job.upload_data.extended_info);
        }
        // The U1 keeps a file's preview by name; a new name shows the new file's preview.
        job.upload_data.upload_path = boost::filesystem::path(SMT::timestamped_name(req.file_name.ToUTF8().data(), std::time(nullptr)));
        job.upload_data.post_action = action_for(req.start_print);
        return job;
    }

    // Only the U1 prints through Snapmaker's cloud; the other Snapmaker printers keep the usual send dialog.
    static bool applies_to(const DynamicPrintConfig& cfg)
    {
        const auto* model = cfg.option<ConfigOptionString>("printer_model");
        return model != nullptr && model->value.find("U1") != std::string::npos;
    }

private:
    bool find(const std::string& printer_id, SnapmakerCloud::Device& out)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_devices.find(printer_id.rfind("cloud:", 0) == 0 ? printer_id.substr(6) : printer_id);
        if (it == m_devices.end())
            return false;
        out = it->second;
        return true;
    }

    DynamicPrintConfig                            m_config;
    bool                                          m_has_lan{false};
    std::mutex                                    m_mutex;
    std::map<std::string, SnapmakerCloud::Device> m_devices;
};

// ---------------------------------------------------------------------------------------------
// Markforged: organization printers through the Eiger cloud API.
// ---------------------------------------------------------------------------------------------

bool ask_eiger_keys(wxWindow* parent, EigerKeys& keys)
{
    wxDialog dlg(parent, wxID_ANY, _L("Sign in to Eiger"));
    auto*    s = new wxBoxSizer(wxVERTICAL);
    s->Add(new wxStaticText(&dlg, wxID_ANY, _L("Enter the API keys from Eiger (Settings > API keys).")), 0, wxALL, dlg.FromDIP(12));
    auto* grid = new wxFlexGridSizer(2, dlg.FromDIP(6), dlg.FromDIP(10));
    grid->AddGrowableCol(1, 1);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("Access key")), 0, wxALIGN_CENTER_VERTICAL);
    auto* access = new wxTextCtrl(&dlg, wxID_ANY, wxString::FromUTF8(keys.access), wxDefaultPosition, wxSize(dlg.FromDIP(320), -1));
    grid->Add(access, 1, wxEXPAND);
    grid->Add(new wxStaticText(&dlg, wxID_ANY, _L("Secret key")), 0, wxALIGN_CENTER_VERTICAL);
    auto* secret = new wxTextCtrl(&dlg, wxID_ANY, wxString::FromUTF8(keys.secret), wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    grid->Add(secret, 1, wxEXPAND);
    s->Add(grid, 0, wxEXPAND | wxLEFT | wxRIGHT, dlg.FromDIP(12));
    s->Add(new wxHyperlinkCtrl(&dlg, wxID_ANY, _L("Open Eiger"), "https://www.eiger.io/"), 0, wxALL, dlg.FromDIP(12));
    s->Add(dlg.CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, dlg.FromDIP(12));
    dlg.SetSizerAndFit(s);
    dlg.CentreOnParent();
    if (dlg.ShowModal() != wxID_OK)
        return false;
    keys.access = access->GetValue().Trim().Trim(false).ToUTF8().data();
    keys.secret = secret->GetValue().Trim().Trim(false).ToUTF8().data();
    return !keys.empty();
}

class MarkforgedBackend : public VendorSendBackend
{
public:
    explicit MarkforgedBackend(const DynamicPrintConfig& cfg) : m_keys(Eiger::keys_for(&cfg)) {}

    std::string provider_id() const override { return "markforged"; }
    bool     needs_sign_in() const override { return true; }
    bool     signed_in() const override { return !m_keys.empty(); }
    bool     sign_in(wxWindow* parent) override
    {
        EigerKeys keys = m_keys;
        if (!ask_eiger_keys(parent, keys))
            return false;
        Eiger::save_keys(keys);
        m_keys = keys;
        return true;
    }
    void     sign_out() override
    {
        m_keys = EigerKeys();
        Eiger::save_keys(m_keys);
    }
    wxString account_label() const override { return m_keys.empty() ? wxString() : _L("Eiger API key"); }
    bool     has_filament_mapping() const override { return false; }
    bool     supports_upload_only() const override { return false; }

    std::vector<SendPrinter> printers() override
    {
        // The dialog's own keys (the preset's, else the active account's), then every other saved
        // key pair: each is an Eiger organisation with its own printers and settings presets.
        std::vector<std::pair<EigerKeys, wxString>> accounts{{m_keys, wxString()}};
        for (const SavedCloudAccount& a : other_accounts(provider_id(), m_keys.access)) {
            const EigerKeys keys{a.data.value("access_key", std::string()), a.data.value("secret_key", std::string())};
            if (!keys.empty())
                accounts.emplace_back(keys, label_of(a));
        }
        if (accounts.size() > 1)
            // TRN %1% is the last characters of an Eiger API access key.
            accounts.front().second = format_wxstr(_L("API key …%1%"), m_keys.access.size() > 4 ? m_keys.access.substr(m_keys.access.size() - 4) : m_keys.access);
        std::vector<SendPrinter>                         out;
        std::map<std::string, EigerKeys>                 keys_of;
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> presets_of;
        std::string                                      errors;
        for (const auto& [keys, label] : accounts) {
            try {
                list_account(keys, accounts.size() > 1 ? label : wxString(), out, keys_of, presets_of);
            } catch (const std::exception& e) {
                // The dialog's own keys failing is the error to show; another account's is noted.
                if (keys.access == m_keys.access && keys.secret == m_keys.secret)
                    throw;
                errors += (errors.empty() ? "" : "\n") + label.utf8_string() + ": " + e.what();
            }
        }
        if (!errors.empty())
            BOOST_LOG_TRIVIAL(warning) << "Eiger: " << errors;
        std::lock_guard<std::mutex> lock(m_mutex);
        m_keys_of    = std::move(keys_of);
        m_presets_of = std::move(presets_of);
        return out;
    }

    std::vector<SendOption> options(const SendPrinter& printer) const override
    {
        SendOption preset;
        preset.key            = "settings_preset";
        preset.label          = _L("Settings preset");
        preset.kind           = SendOption::Kind::Choice;
        preset.choices.push_back({"", _L("Organization default")});
        {
            // The presets of the organisation the printer belongs to.
            std::lock_guard<std::mutex> lock(m_mutex);
            auto                        keys    = m_keys_of.find(printer.id);
            auto                        presets = m_presets_of.find(keys == m_keys_of.end() ? m_keys.access : keys->second.access);
            if (presets != m_presets_of.end())
                for (const auto& [id, title] : presets->second)
                    preset.choices.push_back({id, wxString::FromUTF8(title)});
        }
        preset.default_choice = Eiger::saved_settings_preset();
        preset.tooltip        = _L("Material, layer height and fiber settings come from this Eiger preset.");
        SendOption action;
        action.key            = "action";
        action.label          = _L("When sent");
        action.kind           = SendOption::Kind::Choice;
        action.choices        = {{"now", _L("Print now")}, {"queue", _L("Add to queue")}, {"backlog", _L("Send to backlog")}};
        action.default_choice = "now";
        return {preset, action};
    }

    PrintHostJob make_job(const SendRequest& req, const boost::filesystem::path&, wxString& error) override
    {
        PrintHostJob job;
        const std::string title = boost::filesystem::path(req.file_name.ToUTF8().data()).stem().stem().string();
        const boost::filesystem::path stl =
            boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("eiger-%%%%%%%%.stl");
        if (!write_plate_stl(stl, -1, error))
            return job;
        auto opt = [&](const char* key, const char* def) {
            auto it = req.options.find(key);
            return it == req.options.end() ? std::string(def) : it->second;
        };
        EigerKeys keys = m_keys;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (auto it = m_keys_of.find(req.printer_id); it != m_keys_of.end())
                keys = it->second;
        }
        job.printhost               = std::make_unique<MarkforgedEigerHost>(keys);
        job.upload_data.source_path = stl;
        job.upload_data.upload_path = title + ".stl";
        job.upload_data.post_action = PrintHostPostUploadAction::StartPrint;
        job.upload_data.extended_info = {{"eiger_device", req.printer_id},
                                         {"eiger_action", opt("action", "now")},
                                         {"eiger_preset", opt("settings_preset", "")},
                                         {"eiger_title", title},
                                         {"vendor_source_ready", "1"}};
        return job;
    }

private:
    // Lists one account's printers and keeps its settings presets.
    void list_account(const EigerKeys& keys, const wxString& label, std::vector<SendPrinter>& out, std::map<std::string, EigerKeys>& keys_of,
                      std::map<std::string, std::vector<std::pair<std::string, std::string>>>& presets_of)
    {
        Eiger api(keys);
        for (const nlohmann::json& d : api.devices()) {
            auto str = [&](const char* k) {
                return d.contains(k) && d[k].is_string() ? d[k].get<std::string>() : d.contains(k) && !d[k].is_null() ? d[k].dump() : std::string();
            };
            SendPrinter p;
            p.id               = str("id");
            p.name             = wxString::FromUTF8(str("name"));
            p.model            = str("device_type");
            const std::string state = str("state");
            p.status           = wxString::FromUTF8(state);
            p.busy             = state != "Ready";
            p.online           = !(state.empty() || state == "Offline" || state == "Disabled" || state == "Unknown");
            wxString detail    = wxString::FromUTF8(p.model);
            if (const std::string mat = str("loaded_primary_material"); !mat.empty())
                detail += "  ·  " + wxString::FromUTF8(mat);
            if (d.contains("queue_length") && d["queue_length"].is_number_integer() && d["queue_length"].get<int>() > 0) {
                const int n    = d["queue_length"].get<int>();
                const int mins = d.value("queue_estimated_time_seconds", 0) / 60;
                detail += "  ·  " + wxString::Format(_L_PLURAL("%d job queued", "%d jobs queued", n), n);
                if (mins > 0)
                    detail += wxString::Format(" (%dh %02dm)", mins / 60, mins % 60);
            }
            p.detail  = detail;
            p.account = label;
            if (!keys_of.emplace(p.id, keys).second)
                continue; // shared by two organisations: listed once
            out.push_back(std::move(p));
        }
        try {
            presets_of[keys.access] = api.settings_presets();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "Eiger: settings presets unavailable: " << e.what();
        }
    }

    EigerKeys          m_keys;
    mutable std::mutex m_mutex; // printers() runs off the UI thread
    // Guarded by m_mutex: each listed printer's keys, and each organisation's (access key's) presets.
    std::map<std::string, EigerKeys>                                         m_keys_of;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> m_presets_of;
};
} // namespace

void register_builtin_vendor_send_backends()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    register_vendor_send_backend(SendVendor::Elegoo, [](const DynamicPrintConfig& cfg) { return std::make_shared<ElegooBackend>(cfg); });
    register_vendor_send_backend(SendVendor::Creality, [](const DynamicPrintConfig& cfg) { return std::make_shared<CrealityBackend>(cfg); });
    register_vendor_send_backend(SendVendor::Markforged, [](const DynamicPrintConfig& cfg) { return std::make_shared<MarkforgedBackend>(cfg); });
    register_vendor_send_backend(SendVendor::Snapmaker, [](const DynamicPrintConfig& cfg) -> std::shared_ptr<VendorSendBackend> {
        return SnapmakerBackend::applies_to(cfg) ? std::make_shared<SnapmakerBackend>(cfg) : nullptr;
    });
    register_vendor_send_backend(SendVendor::UltiMaker, [](const DynamicPrintConfig& cfg) { return make_ultimaker_send_backend(cfg); });
}

}} // namespace Slic3r::GUI
