#pragma once

#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>

#include "PrintConfig.hpp"

namespace Slic3r {

// Resin profiles exported by other resin slicers, as resin (sla_material) settings of this app.
//
//  - CHITUBOX: a printer's settings export (.cfgx, JSON). The printer is "printerinfo"; each resin is a
//    "slice" entry of a "material", with its exposure and motion under "print" and the light and scale
//    compensation under "advanced". Every value sits under "currentvalue". Speeds are mm/min.
//  - Lychee: a resin export (.lyr) or printer export (.lyp, a list of {printer, resins}). MessagePack,
//    each byte raised by the byte of a fixed 36-byte key that repeats along the file. Numbers with a unit
//    are {value, unit}.
//
// Only the settings this app's resin profile can hold are read. Anything else the source profile turns
// on (transition layers, light power, tilting vats...) is listed in Resin::not_imported, so the person
// can see what was left behind. Nothing here touches the preset bundle: the GUI saves each Resin as a
// user resin profile on top of the selected one.
namespace ResinProfiles {

enum class Source { Chitubox, Lychee };
// "CHITUBOX", "Lychee": shown to the person, and the " (<source>)" suffix of a name already taken.
std::string source_name(Source source);

struct Resin
{
    Source              source{Source::Chitubox};
    std::string         name;
    std::string         printer;           // the printer it was made for, "" when the file doesn't say
    double              layer_height{0.};  // mm, 0 when the file doesn't say
    DynamicPrintConfig  config;            // sla_material keys only
    std::vector<std::string> not_imported; // the source's keys whose setting has no place here
};

enum class Error { None, CantOpen, NotChitubox, NotLychee, NoResins, UnknownExtension };

struct Result
{
    std::vector<Resin> resins;
    Error              error{Error::None};
};

// A CHITUBOX .cfgx file's text.
Result read_chitubox_cfgx(const std::string &text);
// A Lychee .lyr or .lyp file's bytes.
Result read_lychee(const std::string &bytes);
// By the file's extension: .cfgx, .lyr, .lyp.
Result read_file(const boost::filesystem::path &path);

// The time the plate is moving between two layers with these settings (sla_material keys), in seconds,
// as the MSLA writers count it: lift, second lift, retract and slow retract.
double motion_time_s(const DynamicPrintConfig &config);

// For the tests: a Lychee file's bytes from the MessagePack they encode.
std::string lychee_obfuscate(const std::string &msgpack);

} // namespace ResinProfiles
} // namespace Slic3r
