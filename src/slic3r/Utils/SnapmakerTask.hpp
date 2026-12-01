#pragma once

// Print setup for the Snapmaker U1: which head prints each project filament, and the per-print options
// (bed leveling, flow calibration, timelapse). The U1 keeps these in its print task config
// (Klipper object print_task_config). They are set with G-code macros before the print starts and read
// back to confirm, over Moonraker on the LAN or the same JSON-RPC calls over Snapmaker's cloud broker.
// Everything here is pure: the transport is passed in. See docs/HLSD/snapmaker-print-setup.md.

#include <cstddef>
#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r { namespace SnapmakerTask {

constexpr int HEAD_COUNT = 4;

// One physical toolhead as the printer reports it.
struct Head
{
    int         id = 0;
    bool        loaded = false;
    std::string type;     // combined, e.g. "PLA", "PETG-CF", "PLA SILK"
    std::string vendor;
    std::string color;    // "#RRGGBB"
};

struct Status
{
    bool              klippy_ready = false;
    std::string       print_state; // print_stats.state
    std::vector<Head> heads;
    nlohmann::json    task;        // print_task_config as reported

    // Ready for a new print: Klipper is up and no print is running or paused.
    bool idle() const;
};

struct Preferences
{
    bool leveling         = true;
    bool flow_calibration = false;
    bool timelapse        = true;
};

struct Settings
{
    std::map<int, int> mapping; // project filament (logical tool, 0-based) -> physical head 0..3
    Preferences        prefs;
};

// Objects to query, as a Moonraker query string and as JSON-RPC params.
std::string    status_query_string();
nlohmann::json status_query_params();
// Reads a printer.objects.query result ({"status": {...}}). False when print_task_config is missing
// or does not describe four heads.
bool parse_status(const nlohmann::json& result, Status& out);

// "PLA" + "CF" -> "PLA-CF", "PLA" + "SNAPSPEED" -> "PLA HIGH SPEED"; unknown sub types (brand names) are dropped.
std::string combine_type(const std::string& type, const std::string& sub_type);
// The reverse, for writing a slot: "PETG-CF" -> {"PETG", "CF"}, "PLA HIGH SPEED" -> {"PLA", "SNAPSPEED"}.
void split_type(const std::string& combined, std::string& type, std::string& sub_type);
// The base material, so "PLA Matte", "PLA SILK" and "PLA+" all count as PLA. Empty for an empty type.
std::string material_family(const std::string& type);
bool        same_material(const std::string& a, const std::string& b);

// Fills in the filaments the user left unmapped: logical tools T0..T3 print from the head of the same
// number, as the printer would do on its own. `used` lists the project filaments the plate prints.
std::map<int, int> complete_mapping(const std::map<int, int>& chosen, const std::vector<int>& used);

// The G-code batch that sets the task config: one SET_PRINT_EXTRUDER_MAP per mapped filament,
// SET_PRINT_USED_EXTRUDERS and SET_PRINT_PREFERENCES. Empty mapping sends the preferences only.
std::string settings_script(const Settings& settings);
// Whether the task config read back from the printer holds these settings.
bool verify(const nlohmann::json& task, const Settings& settings);

enum class Result { Ok, NoStatus, Busy, Rejected, NotConfirmed };
struct Transport
{
    // printer.objects.query with status_query_*(); fills the JSON-RPC result.
    std::function<bool(nlohmann::json& result, std::string& error)> query;
    // printer.gcode.script
    std::function<bool(const std::string& script, std::string& error)> run;
};
// Reads the printer, requires it idle, sends the settings and reads them back. `status` holds the
// printer as read before the settings were sent. `detail` carries the printer's own message, if any.
Result apply(const Transport& transport, const Settings& settings, Status& status, std::string& detail);

// The settings travel from the send dialog to the upload in the job's extended info.
void to_extended_info(const Settings& settings, std::map<std::string, std::string>& info);
// False when the job carries no print setup (a send without printing).
bool from_extended_info(const std::map<std::string, std::string>& info, Settings& settings);

// G-code edits made to the uploaded copy only.
// Recolors "; filament_colour =" / "; extruder_colour =" entries of mapped filaments to their head's
// colour, so the printer's screen and preview show what will actually print. Returns entries changed.
size_t recolor_gcode(std::string& gcode, const std::map<int, int>& mapping, const std::vector<Head>& heads);
// The stock U1 start G-code turns leveling and timelapse on with SET_PRINT_AUTO_BED_LEVELING and
// SET_TIME_LAPSE_CAMERA, which would override the task config. Sets their ENABLE to the preferences.
// Only lines before the first layer change are touched. Returns lines changed.
size_t apply_startup_preferences(std::string& gcode, const Preferences& prefs);
// "part.gcode" -> "part_20261201-125900.gcode". The U1 keeps a file's preview by name, so a new file
// with an old name would show the old preview.
std::string timestamped_name(const std::string& file_name, std::time_t when);

// Device tab filament commands (Bambu's "print" messages) as U1 G-code; empty when not handled.
// ams_filament_setting -> SET_PRINT_FILAMENT_CONFIG; ams_change_filament (load) -> AUTO_FEEDING.
std::string filament_command(const nlohmann::json& print, const std::string& vendor);

}} // namespace Slic3r::SnapmakerTask
