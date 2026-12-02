#pragma once

// File formats UltiMaker printers take, written from the G-code the slicer exported.
//
//  * Griffin G-code (S-series, Factor 4, UM3): plain G-code whose first line is ";START_OF_HEADER" and
//    whose header carries print time, materials and print bounds. The firmware refuses or warns on a
//    file without it.
//  * UFP (UltiMaker Format Package): an OPC zip with the G-code at /3D/model.gcode and a preview at
//    /Metadata/thumbnail.png. Cura sends this to Griffin printers.
//  * .makerbot (Method, Method X/XL, Sketch family): a zip with meta.json, thumbnails and either the
//    G-code itself (print.gcode, Sketch) or a JSON toolpath (print.jsontoolpath, Method).
//
// Everything here is pure file work, so it can be unit tested without a printer.

#include <cstddef>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r { namespace Ultimaker {

// UltiMaker's GUID for the generic material of a filament type ("PLA", "PETG", ...), as the
// printers' material database names them; the generic PLA GUID for an unknown type.
std::string material_guid(const std::string& filament_type);

// Seconds from Orca's "; estimated printing time (normal mode) = 1d 2h 3m 4s" line; nullopt for any other line.
std::optional<int> parse_print_time(const std::string& line);

// What the G-code's comments say about the print, read in one pass.
struct GcodeSummary
{
    int                      print_time_s{0};
    std::vector<double>      volume_mm3;     // per extruder, from "; filament used [cm3]"
    std::vector<double>      length_mm;      // per extruder, from "; filament used [mm]"
    std::vector<double>      weight_g;       // per extruder, from "; filament used [g]"
    std::vector<std::string> filament_types; // from the config block
    std::vector<int>         temperatures;   // nozzle_temperature from the config block
    int                      bed_temperature{0};
    int                      layer_count{0};
    bool                     has_griffin_header{false};
};
GcodeSummary summarize_gcode(std::istream& in);

// One PNG preview embedded in the G-code ("; thumbnail begin WxH len" ... "; thumbnail end").
struct Thumbnail
{
    int         width{0};
    int         height{0};
    std::string png;
};
std::vector<Thumbnail> read_thumbnails(std::istream& in);
// The largest thumbnail, or null.
const Thumbnail* largest(const std::vector<Thumbnail>& thumbnails);

// Writes `out` as G-code the Griffin firmware accepts: drops everything before ";START_OF_HEADER"
// (the slicer's own header block, whose extra colons upset the firmware), and fills in
// PRINT.TIME, each extruder's MATERIAL.VOLUME_USED and MATERIAL.GUID from the summary.
// Returns false (and sets error) when the file has no Griffin header at all.
bool write_griffin_gcode(std::istream& in, std::ostream& out, const GcodeSummary& summary, std::string& error);

// Rewrites a G-code file in place with write_griffin_gcode().
bool make_griffin_compatible(const boost::filesystem::path& gcode, std::string& error);

// Writes a UFP package of the (already Griffin-compatible) G-code, with its largest thumbnail.
bool write_ufp(const boost::filesystem::path& gcode, const boost::filesystem::path& ufp, std::string& error);

// --- MakerBot ----------------------------------------------------------------------------------

enum class MakerbotKind
{
    Sketch, // the G-code goes in as print.gcode
    Method  // the G-code is converted to print.jsontoolpath
};

struct MakerbotMachine
{
    MakerbotKind             kind{MakerbotKind::Sketch};
    std::string              bot_type;   // "fire_e", "lava_f", "magma_10", "sketch", "sketch_large", "sketch_sprint"
    std::vector<std::string> tool_types; // per extruder, e.g. "mk14", "mk14_s", "sketch_extruder"
    std::vector<std::string> materials;  // per extruder, MakerBot material ids ("pla", "abs", "wss1", ...)
};

// The MakerBot machine for an Orca printer model name ("UltiMaker Method X", "UltiMaker Sketch Sprint");
// nullopt for any other printer.
std::optional<MakerbotMachine> makerbot_machine_for_model(const std::string& printer_model);
// MakerBot's material id for an Orca filament type ("PLA" -> "pla", "PETG" -> "pet", "PVA" -> "pva").
std::string makerbot_material(const std::string& filament_type);

// Totals of a converted toolpath, for meta.json.
struct ToolpathStats
{
    double              duration_s{0};
    int                 commands{0};
    int                 z_transitions{0};
    std::vector<double> extrusion_mm; // per extruder
    double              x_min{0}, x_max{0}, y_min{0}, y_max{0}, z_min{0}, z_max{0};
    bool                has_bounds{false};
};

// Converts G-code (absolute XYZ, absolute or relative E, tool changes T0/T1) to MakerBot's JSON
// toolpath: one {"command":{"function","metadata","parameters","tags"}} object per move, temperature,
// fan or tool change. Extruder 0 drives axis "a", extruder 1 axis "b".
nlohmann::json gcode_to_jsontoolpath(std::istream& in, size_t extruders, ToolpathStats& stats);

// meta.json for a .makerbot package.
nlohmann::json makerbot_meta(const MakerbotMachine& machine, const GcodeSummary& summary, const ToolpathStats* stats);

// Writes a .makerbot package of the G-code for the given machine.
bool write_makerbot(const boost::filesystem::path& gcode, const boost::filesystem::path& out, const MakerbotMachine& machine, std::string& error);

}} // namespace Slic3r::Ultimaker
