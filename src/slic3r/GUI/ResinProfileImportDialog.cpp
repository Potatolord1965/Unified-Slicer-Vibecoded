#include "ResinProfileImportDialog.hpp"

#include <string>
#include <vector>

#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

#include <wx/arrstr.h>
#include <wx/defs.h>
#include <wx/filedlg.h>
#include <wx/string.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ResinProfileImport.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {

namespace {

// A preset name from a name in another app: no characters a file name can't hold.
std::string preset_name_from(std::string name)
{
    for (char &c : name)
        if (std::string("<>:\"/\\|?*").find(c) != std::string::npos || (unsigned char)(c) < 32)
            c = '_';
    boost::algorithm::trim(name);
    return name;
}

// The name, or "<name> (<app>)" when the name is taken, then "<name> (<app>) 2"...
std::string free_name(const PresetCollection &materials, const std::string &name, ResinProfiles::Source source)
{
    if (materials.find_preset(name) == nullptr)
        return name;
    const std::string base = name + " (" + ResinProfiles::source_name(source) + ")";
    std::string       out  = base;
    for (int i = 2; materials.find_preset(out) != nullptr; ++i)
        out = base + " " + std::to_string(i);
    return out;
}

wxString error_text(ResinProfiles::Error error, const wxString &file)
{
    switch (error) {
    case ResinProfiles::Error::CantOpen: return format_wxstr(_L("%1% could not be opened."), file);
    // TRN %1% is a file name.
    case ResinProfiles::Error::NotChitubox: return format_wxstr(_L("%1% is not a CHITUBOX settings export."), file);
    // TRN %1% is a file name.
    case ResinProfiles::Error::NotLychee: return format_wxstr(_L("%1% is not a Lychee profile export, or one this version can't read."), file);
    case ResinProfiles::Error::NoResins: return format_wxstr(_L("%1% has no resin profiles."), file);
    case ResinProfiles::Error::UnknownExtension: return format_wxstr(_L("%1% is not a .lyr, .lyp or .cfgx file."), file);
    case ResinProfiles::Error::None: break;
    }
    return {};
}

} // namespace

void import_resin_profiles(wxWindow *parent)
{
    GUI_App      &app    = wxGetApp();
    PresetBundle &bundle = *app.preset_bundle;
    if (bundle.printers.get_edited_preset().printer_technology() != ptSLA) {
        MessageDialog(parent, _L("Select a resin printer first. Imported resin profiles are saved for the selected resin printer."),
                      _L("Import Resin Profiles"), wxOK | wxICON_INFORMATION)
            .ShowModal();
        return;
    }
    // Each import selects the new resin for a moment, which would drop unsaved changes to the selected one.
    if (!app.check_and_save_current_preset_changes(_L("Import Resin Profiles"), _L("Some presets are modified.")))
        return;

    wxFileDialog dlg(parent, _L("Select resin profiles to import:"), from_u8(app.app_config->get_last_dir()), "",
                     _L("Lychee and CHITUBOX resin profiles (*.lyr;*.lyp;*.cfgx)") + "|*.lyr;*.LYR;*.lyp;*.LYP;*.cfgx;*.CFGX",
                     wxFD_OPEN | wxFD_MULTIPLE | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK)
        return;
    wxArrayString files;
    dlg.GetPaths(files);

    PresetCollection &materials = bundle.sla_materials;
    const std::string base_name = materials.get_selected_preset_name();
    const std::string printer   = bundle.printers.get_selected_preset_name();

    std::vector<wxString> errors, notes;
    int                   imported = 0;
    for (const wxString &file : files) {
        const boost::filesystem::path path(into_path(file));
        const ResinProfiles::Result   read = ResinProfiles::read_file(path);
        if (read.error != ResinProfiles::Error::None) {
            errors.emplace_back(error_text(read.error, from_path(path.filename())));
            continue;
        }
        for (const ResinProfiles::Resin &resin : read.resins) {
            const std::string name = free_name(materials, preset_name_from(resin.name), resin.source);
            if (name.empty())
                continue;
            // On top of the selected resin, so it keeps that resin's printer and print compatibility.
            Preset preset = materials.get_selected_preset();
            preset.config.apply(resin.config);
            const double bottle_ml = preset.config.opt_float("bottle_volume");
            if (bottle_ml > 0. && resin.config.has("material_density"))
                preset.config.set_key_value("bottle_weight",
                                            new ConfigOptionFloat(resin.config.opt_float("material_density") * bottle_ml / 1000.));
            // A system resin becomes the parent; a user resin's own parent is kept, and one without a parent
            // leaves none (a user preset is never a parent).
            const bool detach = !preset.is_system && preset.inherits().empty();
            materials.save_current_preset(name, detach, false, &preset);
            if (Preset *saved = materials.find_preset(name, false, true); saved != nullptr) {
                saved->sync_info = "create";
                if (app.is_user_login() && app.getAgent() != nullptr)
                    saved->user_id = app.getAgent()->get_user_id();
                saved->save_info();
            }
            ++imported;
            BOOST_LOG_TRIVIAL(info) << "Imported resin profile " << name << " from " << path.string();
            if (!resin.not_imported.empty())
                // TRN %1% is a resin profile name, %2% a list of setting names from Lychee or CHITUBOX.
                notes.emplace_back(format_wxstr(_L("%1%: not imported: %2%"), name, boost::algorithm::join(resin.not_imported, ", ")));
        }
        app.app_config->update_config_dir(path.parent_path().string());
    }
    // Back to the resin that was selected; the imported ones are in the list.
    materials.select_preset_by_name(base_name, true);
    bundle.update_compatible(PresetSelectCompatibleType::Never);
    if (Tab *tab = app.get_tab(Preset::TYPE_SLA_MATERIAL); tab != nullptr)
        tab->update_tab_ui();
    app.plater()->sidebar().update_presets(Preset::TYPE_SLA_MATERIAL);

    wxString message;
    if (imported > 0)
        // TRN %1% is a number, %2% a printer profile name.
        message = format_wxstr(_L_PLURAL("Imported %1% resin profile for %2%.", "Imported %1% resin profiles for %2%.", imported),
                               imported, printer) +
                  "\n" + _L("Check the exposure and lift settings before you print.");
    for (const wxString &line : notes)
        message += "\n" + line;
    for (const wxString &line : errors)
        message += "\n" + line;
    MessageDialog(parent, message, _L("Import Resin Profiles"), wxOK | (imported > 0 ? wxICON_INFORMATION : wxICON_WARNING)).ShowModal();
}

} // namespace GUI
} // namespace Slic3r
