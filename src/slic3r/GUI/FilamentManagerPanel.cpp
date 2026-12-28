#include "FilamentManagerPanel.hpp"

#include "GUI.hpp"
#include "CreatePresetsDialog.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "I18N.hpp"
#include "NotificationManager.hpp"
#include "Plater.hpp"
#include "format.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/FilamentTracker.hpp"
#include "Widgets/WebView.hpp"
#include "Widgets/WebViewHostDialog.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <wx/app.h>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/webview.h>
#include <wx/window.h>

namespace Slic3r { namespace GUI {

using nlohmann::json;
namespace FT = FilamentTracker;

namespace {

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

std::string first_string(const DynamicPrintConfig& config, const char* key)
{
    const auto* opt = config.option<ConfigOptionStrings>(key);
    return opt != nullptr && !opt->values.empty() ? opt->values.front() : std::string();
}

// The project's filament slots, one entry each: preset, colour, material type and vendor.
json project_filaments()
{
    json                slots   = json::array();
    const PresetBundle* bundle  = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return slots;
    const auto* colours = bundle->project_config.option<ConfigOptionStrings>("filament_colour");
    for (size_t i = 0; i < bundle->filament_presets.size(); ++i) {
        const std::string& name   = bundle->filament_presets[i];
        const Preset*      preset = bundle->filaments.find_preset(name);
        slots.push_back({{"slot", int(i) + 1},
                         {"preset", name},
                         {"hex", colours != nullptr && i < colours->values.size() ? colours->values[i] : std::string()},
                         {"material", preset ? first_string(preset->config, "filament_type") : std::string()},
                         {"brand", preset ? first_string(preset->config, "filament_vendor") : std::string()}});
    }
    return slots;
}

std::vector<std::string> printer_preset_names()
{
    std::set<std::string> names;
    if (const PresetBundle* bundle = wxGetApp().preset_bundle)
        for (const Preset& p : bundle->printers)
            if (p.is_visible && !p.is_default)
                names.insert(p.name);
    return {names.begin(), names.end()};
}

// The filament presets the selected printer can use.
std::vector<std::string> compatible_filament_presets()
{
    std::vector<std::string> names;
    if (const PresetBundle* bundle = wxGetApp().preset_bundle)
        for (const Preset& p : bundle->filaments)
            if (p.is_visible && p.is_compatible && !p.is_default)
                names.push_back(p.name);
    return names;
}

std::string current_printer()
{
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    return bundle ? bundle->printers.get_selected_preset_name() : std::string();
}

wxString low_stock_text(const FT::LowStock& w)
{
    // TRN Filament low-stock warning. %1% is the filament slot number, %2% the spool's name, %3% and %4% weights in grams.
    return format_wxstr(_L("Filaments: slot %1% (%2%) has %3% g left; this print needs %4% g."), w.slot, w.spool, int(w.left + 0.5),
                        int(w.needed + 0.5));
}

json page_strings()
{
    return {
        {"all", _u8L("All")},
        // TRN Filaments tab: filter that shows only the spools given to the project's filament slots.
        {"in_project", _u8L("In this project")},
        {"all_brands", _u8L("All brands")},
        {"all_materials", _u8L("All materials")},
        {"search", _u8L("Search filament")},
        // TRN Filaments tab: toggle that groups spools by brand and material.
        {"group", _u8L("Group")},
        {"history", _u8L("History")},
        {"add_filament", _u8L("Add filament")},
        {"manual_add", _u8L("Add by hand")},
        {"from_project", _u8L("From this project")},
        {"col_filament", _u8L("Filament")},
        {"col_material", _u8L("Material")},
        {"col_preset", _u8L("Presets")},
        {"col_remain", _u8L("Remaining")},
        // TRN Filament tab: spool card caption. The %s are the grams left and the spool's full weight.
        {"remain_of", _u8L("%s / %s g")},
        // TRN Filament tab: tooltip on a spool's ring. %s is a whole number, followed by a percent sign.
        // xgettext:no-c-format, no-boost-format
        {"percent_left", _u8L("%s% left")},
        // TRN Filament tab: shown on a spool card when little filament is left.
        {"low_stock", _u8L_CONTEXT("Low", "Filament stock")},
        {"edit", _u8L("Edit")},
        {"duplicate", _u8L("Duplicate")},
        {"delete", _u8L("Delete")},
        {"no_spools", _u8L("No spools yet. Add one with Add filament.")},
        {"no_match", _u8L("No spools match the filters.")},
        {"show_used_up", _u8L("Show used up")},
        {"used_up", _u8L("Used up")},
        // TRN Filaments tab: group header. The %s are the number of spools and the grams left in them.
        {"group_sum", _u8L("Spools: %s · %s g left")},
        // TRN Filaments tab summary. The %s are the number of spools, the grams left, and their total value.
        {"stats", _u8L("Spools: %s · %s g left · value %s")},
        // TRN Filaments tab summary without a value. The %s are the number of spools and the grams left.
        {"stats_no_value", _u8L("Spools: %s · %s g left")},
        // Project slots
        {"project_slots", _u8L("This project's filaments")},
        {"slot", _u8L("Slot %s")},
        {"no_spool", _u8L("No spool")},
        // Pending prints
        // TRN Filaments tab banner. %s is the number of prints waiting for an answer.
        {"pending_title", _u8L("Prints to count: %s")},
        {"pending_hint", _u8L("Did these print? Their filament comes off the spools once you say so.")},
        {"printed", _u8L("Printed")},
        {"failed_btn", _u8L("Failed part way")},
        {"not_printed", _u8L("Not printed")},
        {"failed_prompt", _u8L("How much printed before it failed? (percent)")},
        {"auto_deduct", _u8L("Count filament as soon as a print is sent to a printer")},
        // History
        {"history_title", _u8L("Print history")},
        {"no_jobs", _u8L("Export or send a print and it shows up here.")},
        {"status_pending", _u8L("waiting")},
        {"status_printed", _u8L("printed")},
        {"status_failed", _u8L("failed")},
        {"status_discarded", _u8L("not printed")},
        {"undo", _u8L("Undo")},
        {"close", _u8L("Close")},
        {"ok", _u8L("OK")},
        // Add / edit dialog
        {"add_title", _u8L("Add filament")},
        {"edit_title", _u8L("Edit filament")},
        {"brand", _u8L("Brand")},
        {"material", _u8L("Material")},
        {"colour", _u8L("Colour")},
        {"colour_name", _u8L("Colour name")},
        {"linked_presets", _u8L("Linked filament presets")},
        {"linked_presets_hint", _u8L("A print with any of these presets uses this spool. Link one per printer if you like.")},
        {"add_preset", _u8L("Add a preset")},
        {"remove", _u8L("Remove")},
        {"new_preset", _u8L("Make a preset for this filament")},
        {"np_name", _u8L("Preset name")},
        // TRN Filament tab: the existing filament preset a new preset copies its settings from.
        {"np_base", _u8L("Start from")},
        {"np_printer", _u8L("For printer")},
        {"np_hint", _u8L("Copies the settings of the preset you start from, with this filament's brand, colour and cost, and links the new preset here.")},
        {"np_create", _u8L("Create preset")},
        {"current_weight", _u8L("Current net weight (g)")},
        {"total_weight", _u8L("Total net weight (g)")},
        {"tare", _u8L("Empty spool weight (g)")},
        {"weigh_hint", _u8L("Or weigh it: spool on a scale (g)")},
        {"cost", _u8L("Cost per kg")},
        {"notes", _u8L("Note")},
        {"rolls", _u8L("Spools to add")},
        {"used_up_toggle", _u8L("Used up (hide from the list)")},
        {"save", _u8L("Save")},
        {"add", _u8L("Add")},
        {"cancel", _u8L("Cancel")},
        // From-project dialog
        {"from_project_title", _u8L("Add from this project")},
        {"from_project_hint", _u8L("Pick the project's filaments you have spools of. Each new spool is linked to its slot.")},
        {"select_all", _u8L("Select all")},
        {"clear_selection", _u8L("Clear selection")},
        // TRN Filaments tab: button that adds the selected spools. %s is how many.
        {"batch_add", _u8L("Add %s")},
        {"no_project", _u8L("The project has no filaments.")},
        // Delete
        // TRN Filaments tab: asked before a spool is deleted. %s is the spool's name.
        {"confirm_delete", _u8L("Delete %s? This can't be undone. To keep its history, mark it used up instead.")},
    };
}

} // namespace

void FilamentManagerPanel::install()
{
    FT::set_on_changed([](const std::vector<FT::LowStock>& warnings) {
        wxTheApp->CallAfter([warnings] {
            if (FilamentManagerPanel* panel = FilamentManagerPanel::if_built())
                panel->push_state();
            if (Plater* plater = wxGetApp().plater())
                for (const FT::LowStock& w : warnings)
                    plater->get_notification_manager()->push_notification(low_stock_text(w).utf8_string());
        });
    });
}

FilamentManagerPanel::FilamentManagerPanel(wxWindow* parent) : wxPanel(parent, wxID_ANY)
{
    SetBackgroundColour(wxGetApp().get_window_default_clr());
    SetSizer(new wxBoxSizer(wxVERTICAL));
    create_browser();
    // On Windows a web view built while the GUI is being recreated must be rebuilt when first shown.
    m_reset_on_show = WebView::NeedsRecreateOnShow();
}

FilamentManagerPanel::~FilamentManagerPanel()
{
    m_alive->store(false);
}

void FilamentManagerPanel::create_browser()
{
    wxString url = file_url_from_path(boost::filesystem::path(resources_dir()) / "web/dialog/FilamentManager/index.html");
    if (const wxString lang = wxGetApp().current_language_code_safe(); !lang.empty())
        url += "?lang=" + lang;
    // Created empty and loaded after the user scripts are added, so the first load already has them.
    m_browser = WebView::CreateWebView(this, wxEmptyString);
    m_browser->SetBackgroundColour(GetBackgroundColour());
    m_browser->AddUserScript(wxString::FromUTF8(WebViewHostDialog::theme_user_script()));
    m_browser->AddUserScript(wxString::FromUTF8(WebViewHostDialog::localized_strings_script(page_strings())));
    m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &FilamentManagerPanel::on_script_message, this);
    m_browser->Bind(EVT_WEBVIEW_RECREATED, &FilamentManagerPanel::on_webview_recreated, this);
    GetSizer()->Add(m_browser, 1, wxEXPAND);
    WebView::LoadUrl(m_browser, url);
}

bool FilamentManagerPanel::Show(bool show)
{
    if (show && std::exchange(m_reset_on_show, false)) {
        m_browser->Destroy(); // also removes it from the sizer
        create_browser();
        Layout();
    }
    const bool changed = wxPanel::Show(show);
    if (show)
        push_state();
    return changed;
}

void FilamentManagerPanel::on_webview_recreated(wxCommandEvent&)
{
    SetBackgroundColour(wxGetApp().get_window_default_clr());
    m_browser->SetBackgroundColour(GetBackgroundColour());
    Refresh();
    // Handled without Skip(), so WebView::RecreateAll() re-themes the page in place instead of reloading it.
    WebView::RunScript(m_browser, wxString::FromUTF8(WebViewHostDialog::theme_apply_script()));
}

void FilamentManagerPanel::on_script_message(wxWebViewEvent& event)
{
    const json payload = json::parse(event.GetString().utf8_string(), nullptr, false);
    if (!payload.is_object())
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

std::string FilamentManagerPanel::handle(const json& m)
{
    const std::string cmd = str(m, "command");
    if (cmd == "hello")
        return {};
    json        db = FT::load();
    std::string status;
    if (cmd == "save_spools") {
        // One or more spools from the add/edit or from-project dialogs, each optionally given to a slot.
        int                            saved   = 0;
        const std::vector<std::string> current = current_filaments();
        for (const json& item : m.contains("spools") && m["spools"].is_array() ? m["spools"] : json::array()) {
            const int rolls = std::clamp(int(num(item, "count", 1)), 1, 50);
            for (int i = 0; i < rolls; ++i) {
                json data = item;
                data.erase("count");
                data.erase("slot");
                if (i > 0)
                    data.erase("id");
                const json& spool = FT::upsert_spool(db, data);
                if (const int slot = int(num(item, "slot", 0)); slot > 0 && size_t(slot) <= current.size() && i == 0)
                    FT::assign_slot(db, slot, str(spool, "id"), current[size_t(slot) - 1]);
                ++saved;
            }
        }
        // TRN Filaments tab status line. %1% is the number of spools saved.
        status = into_u8(format_wxstr(_L_PLURAL("Saved %1% spool.", "Saved %1% spools.", saved), saved));
    } else if (cmd == "create_preset") {
        m_created_preset = create_preset(m);
        if (const std::string id = str(m, "id"); !id.empty())
            FT::link_preset(db, id, m_created_preset);
        status = format(_u8L("Created the preset %1%."), m_created_preset);
    } else if (cmd == "duplicate") {
        status = format(_u8L("Added %1%."), str(FT::duplicate_spool(db, str(m, "id")), "name"));
    } else if (cmd == "archive") {
        FT::set_archived(db, str(m, "id"), m.value("archived", false));
    } else if (cmd == "delete") {
        FT::delete_spool(db, str(m, "id"));
    } else if (cmd == "assign") {
        // A spool picked for a slot is linked to the slot's preset, so later prints with it find the
        // spool; "No spool" stays until the slot's preset changes.
        const int                      slot    = int(num(m, "slot", 0));
        const std::vector<std::string> current = current_filaments();
        if (slot >= 1 && size_t(slot) <= current.size())
            FT::assign_slot(db, slot, str(m, "spool"), current[size_t(slot) - 1]);
    } else if (cmd == "complete") {
        const double grams = FT::complete_job(db, str(m, "id"), num(m, "fraction", 1.0));
        status             = format(_u8L("Subtracted %1% g."), int(grams + 0.5));
    } else if (cmd == "undo") {
        FT::undo_job(db, str(m, "id"));
        status = _u8L("Restored the filament for that print.");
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

std::string FilamentManagerPanel::create_preset(const json& m)
{
    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        throw std::runtime_error(_u8L("Presets aren't loaded yet."));
    const Preset* base = bundle->filaments.find_preset(str(m, "base"));
    if (base == nullptr)
        throw std::runtime_error(_u8L("Pick a preset to start from."));
    const std::string printer = str(m, "printer");
    if (bundle->printers.find_preset(printer) == nullptr)
        throw std::runtime_error(_u8L("Pick a printer for the preset."));
    // Making the preset reselects the current filament preset, which would drop unsaved edits to it.
    if (bundle->filaments.current_is_dirty())
        throw std::runtime_error(_u8L("Save or discard your changes to the current filament preset first."));
    // '@' and ';' are reserved in preset names (as in the Create filament dialog), and the name is a file
    // name: a path separator or a character Windows forbids would save it where it isn't loaded again.
    std::string name;
    for (const char c : str(m, "name"))
        if (std::string_view("@;\n\r\t").find(c) == std::string_view::npos)
            name += std::string_view("/\\:*?\"<>|").find(c) == std::string_view::npos ? c : '-';
    boost::algorithm::trim(name);
    if (name.empty())
        throw std::runtime_error(_u8L("Give the preset a name."));
    const std::string full_name = name + " @" + printer;
    if (bundle->filaments.find_preset(full_name) != nullptr)
        throw std::runtime_error(format(_u8L("A preset named %1% already exists."), full_name));

    const std::string filament_id = new_user_filament_id(name);
    const std::string vendor      = boost::algorithm::trim_copy(str(m, "brand"));
    const std::string colour      = str(m, "hex");
    const double      cost        = num(m, "cost_per_kg", 0);
    std::vector<std::string> failures;
    const bool               created = bundle->filaments.clone_presets({base}, failures, [&](Preset& preset, Preset::Type&) {
        preset.name        = full_name;
        preset.filament_id = filament_id;
        preset.config.option<ConfigOptionStrings>("compatible_printers", true)->values = {printer};
        if (!vendor.empty())
            preset.config.option<ConfigOptionStrings>("filament_vendor", true)->values = {vendor};
        if (colour.size() == 7 && colour[0] == '#')
            preset.config.option<ConfigOptionStrings>("default_filament_colour", true)->values = {colour};
        if (cost > 0)
            preset.config.option<ConfigOptionFloats>("filament_cost", true)->values = {cost};
    });
    if (!created)
        throw std::runtime_error(format(_u8L("A preset named %1% already exists."), full_name));
    const Preset*             made = bundle->filaments.find_preset(full_name);
    boost::system::error_code ec;
    if (made == nullptr || !boost::filesystem::exists(made->file, ec))
        throw std::runtime_error(format(_u8L("The preset %1% couldn't be saved."), full_name));
    bundle->update_compatible(PresetSelectCompatibleType::Always);
    if (MainFrame* frame = wxGetApp().mainframe)
        frame->update_side_preset_ui();
    if (Plater* plater = wxGetApp().plater())
        plater->sidebar().update_all_preset_comboboxes();
    return full_name;
}

void FilamentManagerPanel::push_state(const std::string& status)
{
    if (m_browser == nullptr)
        return;
    json                           db      = FT::load();
    const std::vector<std::string> current = current_filaments();
    if (!current.empty()) {
        const json before = db["slots"];
        FT::auto_assign_slots(db, current);
        if (db["slots"] != before)
            FT::save(db);
    }
    const json payload = {{"command", "state"},
                          {"spools", db["spools"]},
                          {"slots", db["slots"]},
                          {"jobs", db["jobs"]},
                          {"options", db["options"]},
                          {"stats", FT::stats(db)},
                          {"presets", filament_preset_names()},
                          {"project", project_filaments()},
                          {"printers", printer_preset_names()},
                          {"printer", current_printer()},
                          {"compatible", compatible_filament_presets()},
                          {"created_preset", std::exchange(m_created_preset, std::string())},
                          {"status", status}};
    const wxString script = "HandleStudio(" +
                            wxString::FromUTF8(payload.dump(-1, ' ', false, json::error_handler_t::ignore)) + ")";
    WebView::RunScript(m_browser, script);
}

}} // namespace Slic3r::GUI
