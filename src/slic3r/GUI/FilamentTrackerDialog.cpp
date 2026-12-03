#include "FilamentTrackerDialog.hpp"

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "NotificationManager.hpp"
#include "Plater.hpp"
#include "format.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/Utils/FilamentTracker.hpp"
#include "Widgets/WebViewHostDialog.hpp"

#include <algorithm>
#include <exception>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include <boost/log/trivial.hpp>
#include <wx/app.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/window.h>

namespace Slic3r { namespace GUI {

using nlohmann::json;
namespace FT = FilamentTracker;

namespace {

FilamentTrackerDialog* s_instance = nullptr;

double num(const json& m, const char* key, double fallback)
{
    if (!m.contains(key))
        return fallback;
    if (m[key].is_number())
        return m[key].get<double>();
    if (m[key].is_string()) {
        try {
            return std::stod(m[key].get<std::string>());
        } catch (const std::exception&) {
        }
    }
    return fallback;
}

std::string str(const json& m, const char* key) { return m.contains(key) && m[key].is_string() ? m[key].get<std::string>() : std::string(); }

std::vector<std::string> filament_preset_names()
{
    std::set<std::string> names;
    if (const PresetBundle* bundle = wxGetApp().preset_bundle)
        for (const Preset& p : bundle->filaments)
            if (p.is_visible)
                names.insert(p.name);
    return {names.begin(), names.end()};
}

std::vector<std::string> current_filaments()
{
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    return bundle ? bundle->filament_presets : std::vector<std::string>();
}

wxString low_stock_text(const FT::LowStock& w)
{
    // TRN Filament Tracker warning. %1% is the filament slot number, %2% the spool's name, %3% and %4% weights in grams.
    return format_wxstr(_L("Filament Tracker: slot %1% (%2%) has %3% g left; this print needs %4% g."), w.slot, w.spool,
                        int(w.left + 0.5), int(w.needed + 0.5));
}

} // namespace

void FilamentTrackerDialog::install()
{
    FT::set_on_changed([](const std::vector<FT::LowStock>& warnings) {
        wxTheApp->CallAfter([warnings] {
            if (s_instance != nullptr)
                s_instance->push_state();
            if (Plater* plater = wxGetApp().plater())
                for (const FT::LowStock& w : warnings)
                    plater->get_notification_manager()->push_notification(low_stock_text(w).utf8_string());
        });
    });
}

void FilamentTrackerDialog::show(wxWindow* parent)
{
    if (s_instance == nullptr)
        s_instance = new FilamentTrackerDialog(parent);
    s_instance->Show();
    s_instance->Raise();
}

FilamentTrackerDialog::FilamentTrackerDialog(wxWindow* parent) : WebViewHostDialog(parent, wxID_ANY, _L("Filament Tracker"))
{
    create_webview("web/dialog/FilamentTracker/index.html", _L("Filament Tracker"), wxSize(420, 720), wxSize(340, 480));
    // Closing hides nothing for later: the window is rebuilt with fresh data next time.
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) {
        s_instance = nullptr;
        Destroy();
    });
}

FilamentTrackerDialog::~FilamentTrackerDialog()
{
    m_alive->store(false);
    if (s_instance == this)
        s_instance = nullptr;
}

json FilamentTrackerDialog::localized_strings() const
{
    return {
        {"title", _u8L("Filament Tracker")},
        {"slots", _u8L("Slots")},
        {"jobs", _u8L("Jobs")},
        {"spools", _u8L("Spools")},
        {"auto_deduct", _u8L("Subtract automatically on upload to a printer")},
        {"add_spool", _u8L("Add spool")},
        {"brand", _u8L("Brand")},
        {"material", _u8L("Material")},
        {"colour", _u8L("Colour")},
        {"linked_preset", _u8L("Filament preset (optional)")},
        {"net_weight", _u8L("Net weight (g)")},
        {"remaining", _u8L("Remaining (g)")},
        {"tare", _u8L("Empty spool (g)")},
        {"cost", _u8L("Cost per kg")},
        {"notes", _u8L("Notes")},
        {"save", _u8L("Save")},
        {"cancel", _u8L("Cancel")},
        {"show_archived", _u8L("Show archived")},
        {"none", _u8L("(none)")},
        {"printed", _u8L("Printed")},
        {"failed_btn", _u8L("Failed…")},
        {"discard", _u8L("Discard")},
        {"undo", _u8L("Undo")},
        {"status_printed", _u8L("printed")},
        {"status_failed", _u8L("failed")},
        {"status_discarded", _u8L("discarded")},
        {"no_jobs", _u8L("Export or send a print to capture a job.")},
        {"edit", _u8L("Edit")},
        {"weigh", _u8L("Weigh")},
        {"archive", _u8L("Archive")},
        {"restore", _u8L("Restore")},
        {"delete", _u8L("Delete")},
        {"confirm_delete", _u8L("Delete?")},
        {"archived", _u8L("(archived)")},
        {"no_spools", _u8L("No spools yet. Add one to start tracking.")},
        // TRN Filament Tracker: asked after "Failed…" on a print job.
        {"failed_prompt", _u8L("How much printed before it failed? (percent)")},
        // TRN Filament Tracker. %s is the weight of the empty spool in grams.
        {"weigh_prompt", _u8L("Weight on a scale, in grams (empty spool is %s g)")},
        {"ok", _u8L("OK")},
        // TRN Filament Tracker summary. The %s are the number of spools, the grams left, and their total value.
        {"stats", _u8L("Spools: %s · %s g left · value %s")},
        // TRN Filament Tracker summary without a value. The %s are the number of spools and the grams left.
        {"stats_no_value", _u8L("Spools: %s · %s g left")},
    };
}

void FilamentTrackerDialog::on_script_message(const json& payload)
{
    if (handle_common_script_command(payload))
        return;
    // Not on the web view's own callback stack (see PluginsConfigDialog::on_script_message).
    wxGetApp().CallAfter([this, alive = m_alive, payload] {
        if (!alive->load())
            return;
        std::string status;
        try {
            status = handle(payload);
        } catch (const std::exception& e) {
            status = e.what();
        }
        push_state(status);
    });
}

std::string FilamentTrackerDialog::handle(const json& m)
{
    const std::string cmd = str(m, "command");
    if (cmd == "hello")
        return {};
    json        db = FT::load();
    std::string status;
    if (cmd == "save_spool") {
        const json data = m.contains("spool") ? m["spool"] : json::object();
        status          = format(_u8L("Saved %1%."), str(FT::upsert_spool(db, data), "name"));
    } else if (cmd == "weigh") {
        FT::weigh_spool(db, str(m, "id"), num(m, "gross", 0));
        status = _u8L("Updated remaining weight.");
    } else if (cmd == "archive") {
        const std::string id = str(m, "id");
        for (json& s : db["spools"])
            if (str(s, "id") == id) {
                s["archived"] = m.value("archived", false);
                if (s["archived"].get<bool>())
                    for (auto it = db["slots"].begin(); it != db["slots"].end();)
                        it = it.value() == id ? db["slots"].erase(it) : std::next(it);
            }
    } else if (cmd == "delete") {
        const std::string id     = str(m, "id");
        json&             spools = db["spools"];
        spools.erase(std::remove_if(spools.begin(), spools.end(), [&id](const json& s) { return s.value("id", "") == id; }), spools.end());
        for (auto it = db["slots"].begin(); it != db["slots"].end();)
            it = it.value() == id ? db["slots"].erase(it) : std::next(it);
    } else if (cmd == "assign") {
        const std::string slot  = m.contains("slot") ? (m["slot"].is_string() ? m["slot"].get<std::string>() : m["slot"].dump()) : "";
        const std::string spool = str(m, "spool");
        if (spool.empty())
            db["slots"].erase(slot);
        else
            db["slots"][slot] = spool;
    } else if (cmd == "complete") {
        const double grams = FT::complete_job(db, str(m, "id"), num(m, "fraction", 1.0));
        status             = format(_u8L("Subtracted %1% g."), int(grams + 0.5));
    } else if (cmd == "undo") {
        FT::undo_job(db, str(m, "id"));
        status = _u8L("Restored the filament for that job.");
    } else if (cmd == "discard") {
        for (json& j : db["jobs"])
            if (str(j, "id") == str(m, "id") && str(j, "status") == "pending")
                j["status"] = "discarded";
    } else if (cmd == "options") {
        for (const char* key : {"auto_deduct_on_upload", "low_stock_g"})
            if (m.contains(key))
                db["options"][key] = m[key];
    } else {
        return {};
    }
    FT::save(db);
    return status;
}

void FilamentTrackerDialog::push_state(const std::string& status)
{
    json                           db      = FT::load();
    const std::vector<std::string> current = current_filaments();
    if (!current.empty()) {
        const json before = db["slots"];
        FT::auto_assign_slots(db, current);
        if (db["slots"] != before)
            FT::save(db);
    }
    call_web_handler({{"command", "state"},
                      {"spools", db["spools"]},
                      {"slots", db["slots"]},
                      {"jobs", db["jobs"]},
                      {"options", db["options"]},
                      {"stats", FT::stats(db)},
                      {"presets", filament_preset_names()},
                      {"current", current},
                      {"status", status}});
}

}} // namespace Slic3r::GUI
