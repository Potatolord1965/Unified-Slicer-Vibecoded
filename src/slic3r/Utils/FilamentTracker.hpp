#pragma once

// Filament Tracker: an inventory of the user's spools, and the filament each print takes from them.
//
//  * Spools: brand, material, colour, the filament presets linked to it ("presets"; several, e.g.
//    one per printer), how much is left, empty-spool weight and cost. Weighing a spool sets what is
//    left from its gross weight.
//  * Slots: each filament slot (1..N) of the project can be given a spool. An empty slot whose
//    filament preset is one of a spool's linked presets gets that spool (the emptiest first).
//  * Jobs: every G-code export or upload is captured with the grams used per slot (Orca's
//    "; filament used [g]" comment). Printed subtracts them from the slots' spools, Failed
//    subtracts the part printed, Discard drops the job; a subtracted job can be undone.
//    Optionally a job sent to a printer is subtracted at once.
//
// Everything lives in <data_dir>/filament_tracker/spools.json. All functions are thread-safe.

#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r { namespace FilamentTracker {

// The whole database: {"version", "spools", "slots", "jobs", "options"}.
nlohmann::json load();
void           save(const nlohmann::json& db);

// The per-filament usage Orca writes into a G-code file: grams, mm, presets, types, colours
// (each one entry per filament slot).
nlohmann::json parse_gcode_usage(const std::string& gcode_path);

// Pure operations on a loaded database (unit tested). Each throws std::runtime_error with a
// message for the user when the spool or job is not found.
nlohmann::json&          upsert_spool(nlohmann::json& db, const nlohmann::json& data);
void                     weigh_spool(nlohmann::json& db, const std::string& spool_id, double gross_g);
// A new, full spool with the same brand, material, colour, preset, weights and cost.
nlohmann::json&          duplicate_spool(nlohmann::json& db, const std::string& spool_id);
// A used-up (archived) spool is hidden and leaves its slots; its history stays.
void                     set_archived(nlohmann::json& db, const std::string& spool_id, bool archived);
// Removes the spool and its slot assignments.
void                     delete_spool(nlohmann::json& db, const std::string& spool_id);
// Adds `preset` to the spool's linked presets, if it isn't there yet.
void                     link_preset(nlohmann::json& db, const std::string& spool_id, const std::string& preset);
void                     auto_assign_slots(nlohmann::json& db, const std::vector<std::string>& presets);
// Returns the new job, or null when the file uses no filament or the same file is already pending.
nlohmann::json*          add_job(nlohmann::json& db, const nlohmann::json& usage, const std::string& name, const std::string& host, const std::string& md5);
// (slot, spool name, grams left, grams needed) for each slot whose spool runs short.
struct LowStock
{
    int         slot;
    std::string spool;
    double      left;
    double      needed;
};
std::vector<LowStock>    low_stock(const nlohmann::json& db, const nlohmann::json& job);
// fraction 1 = printed; less = failed after that share. Returns the grams subtracted.
double                   complete_job(nlohmann::json& db, const std::string& job_id, double fraction);
void                     undo_job(nlohmann::json& db, const std::string& job_id);
nlohmann::json           stats(const nlohmann::json& db);

// Records an exported (host "File") or uploaded G-code as a job. Returns the low-stock warnings for
// it. Never throws: a file it can't read is skipped.
std::vector<LowStock> capture(const std::string& gcode_path, const std::string& output_name, const std::string& host);

// Called (on any thread) whenever capture() changes the database, so an open window can refresh,
// and with the low-stock warnings of the new job.
void set_on_changed(std::function<void(const std::vector<LowStock>&)> fn);

}} // namespace Slic3r::FilamentTracker
