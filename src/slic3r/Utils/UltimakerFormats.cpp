#include "UltimakerFormats.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <ios>
#include <istream>
#include <iterator>
#include <map>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/algorithm/string/constants.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <miniz.h>
#include <openssl/evp.h>

#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/GUI/I18N.hpp"

namespace Slic3r { namespace Ultimaker {

using nlohmann::json;
namespace fs = boost::filesystem;

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::string upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return s;
}

// G-code numbers always use '.', while std::stod follows the C locale, which the GUI sets to the user's.
std::optional<double> parse_number(std::string_view text)
{
    if (!text.empty() && text.front() == '+')
        text.remove_prefix(1);
    size_t       used  = 0;
    const double value = string_to_double_decimal_point(text, &used);
    return used == 0 ? std::nullopt : std::optional<double>(value);
}

// "a, b, c" or "a;b;c" -> {"a","b","c"}
std::vector<std::string> split_list(const std::string& value)
{
    std::vector<std::string> parts;
    boost::split(parts, value, boost::is_any_of(",;"));
    for (std::string& p : parts) {
        boost::trim(p);
        if (p.size() >= 2 && p.front() == '"' && p.back() == '"')
            p = p.substr(1, p.size() - 2);
    }
    return parts;
}

std::vector<double> numbers(const std::string& value)
{
    std::vector<double> out;
    for (const std::string& p : split_list(value))
        out.push_back(parse_number(p).value_or(0.));
    return out;
}

// "; key = value" -> value, when the line is that key.
std::optional<std::string> comment_value(const std::string& line, const char* key)
{
    const std::string prefix = std::string("; ") + key + " = ";
    if (!boost::starts_with(line, prefix))
        return std::nullopt;
    return boost::trim_copy(line.substr(prefix.size()));
}

std::string base64_decode(const std::string& text)
{
    std::string clean;
    clean.reserve(text.size());
    for (char c : text)
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '/' || c == '=')
            clean += c;
    if (clean.empty() || clean.size() % 4 != 0)
        return {};
    std::string out(clean.size() / 4 * 3, '\0');
    const int   n = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()), reinterpret_cast<const unsigned char*>(clean.data()), int(clean.size()));
    if (n < 0)
        return {};
    size_t size = size_t(n);
    // EVP_DecodeBlock counts the padding as data.
    for (size_t i = clean.size(); i > 0 && clean[i - 1] == '='; --i)
        --size;
    out.resize(size);
    return out;
}

std::string read_file(const fs::path& path)
{
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    if (!in)
        return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// Writes named entries into a new zip file.
bool write_zip(const fs::path& out, const std::vector<std::pair<std::string, const std::string*>>& entries, std::string& error)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_writer(&zip, out.string())) {
        error = "Could not create " + out.string();
        return false;
    }
    bool ok = true;
    for (const auto& [name, data] : entries) {
        if (!mz_zip_writer_add_mem(&zip, name.c_str(), data->data(), data->size(), MZ_DEFAULT_COMPRESSION)) {
            error = "Could not write " + name + " into " + out.filename().string();
            ok    = false;
            break;
        }
    }
    if (ok && !mz_zip_writer_finalize_archive(&zip)) {
        error = "Could not finish " + out.filename().string();
        ok    = false;
    }
    close_zip_writer(&zip);
    if (!ok) {
        boost::system::error_code ec;
        fs::remove(out, ec);
    }
    return ok;
}

} // namespace

std::string material_guid(const std::string& filament_type)
{
    // GUIDs of UltiMaker's generic materials (Ultimaker/fdm_materials, generic_*.xml.fdm_material).
    static const std::map<std::string, std::string> guids = {
        {"PLA", "506c9f0d-e3aa-4bd4-b2d2-23e2425b1aa9"},       {"ABS", "60636bb4-518f-42e7-8237-fe77b194ebe0"},
        {"PETG", "1cbfaeb3-1906-4b26-b2e7-6f777a8c197a"},      {"PVA", "86a89ceb-4159-47f6-ab97-e9953803d70f"},
        {"PA", "28fb4162-db74-49e1-9008-d05f1e8bef5c"},        {"NYLON", "28fb4162-db74-49e1-9008-d05f1e8bef5c"},
        {"TPU", "1d52b2be-a3a2-41de-a8b1-3bcdb5618695"},       {"CPE", "12f41353-1a33-415e-8b4f-a775a6c70cc6"},
        {"PC", "98c05714-bf4e-4455-ba27-57d74fe331e4"},        {"PLA+", "9d5d2d7c-4e77-441c-85a0-e9eefd4aa68c"},
        {"TOUGH PLA", "9d5d2d7c-4e77-441c-85a0-e9eefd4aa68c"}, {"BREAKAWAY", "7e6207c4-22ff-441a-b261-ff89f166d6a0"},
        {"PP", "aa22e9c7-421f-4745-afc2-81851694394a"},        {"CPE+", "e2409626-b5a0-4025-b73e-b58070219259"},
    };
    auto it = guids.find(upper(boost::trim_copy(filament_type)));
    return it == guids.end() ? guids.at("PLA") : it->second;
}

std::optional<int> parse_print_time(const std::string& line)
{
    static const std::string prefix = "; estimated printing time (normal mode) = ";
    if (!boost::starts_with(line, prefix))
        return std::nullopt;
    std::istringstream ss(line.substr(prefix.size()));
    std::string        part;
    int                total = 0;
    bool               any   = false;
    while (ss >> part) {
        if (part.size() < 2)
            continue;
        const char unit = part.back();
        int        value = 0;
        try {
            value = std::stoi(part.substr(0, part.size() - 1));
        } catch (...) {
            continue;
        }
        switch (unit) {
        case 'd': total += value * 86400; break;
        case 'h': total += value * 3600; break;
        case 'm': total += value * 60; break;
        case 's': total += value; break;
        default: continue;
        }
        any = true;
    }
    return any ? std::optional<int>(total) : std::nullopt;
}

GcodeSummary summarize_gcode(std::istream& in)
{
    GcodeSummary s;
    std::string  line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] != ';')
            continue;
        if (boost::starts_with(line, ";START_OF_HEADER"))
            s.has_griffin_header = true;
        else if (auto t = parse_print_time(line))
            s.print_time_s = *t;
        else if (auto v = comment_value(line, "filament used [cm3]")) {
            s.volume_mm3 = numbers(*v);
            for (double& d : s.volume_mm3)
                d *= 1000.;
        } else if (auto v = comment_value(line, "filament used [mm]"))
            s.length_mm = numbers(*v);
        else if (auto v = comment_value(line, "filament used [g]"))
            s.weight_g = numbers(*v);
        else if (auto v = comment_value(line, "filament_type"))
            s.filament_types = split_list(*v);
        else if (auto v = comment_value(line, "nozzle_temperature")) {
            s.temperatures.clear();
            for (double d : numbers(*v))
                s.temperatures.push_back(int(std::lround(d)));
        } else if (auto v = comment_value(line, "hot_plate_temp")) {
            // Orca names the bed temperature per plate type; the first value is enough here.
            const std::vector<double> t = numbers(*v);
            if (!t.empty() && s.bed_temperature == 0)
                s.bed_temperature = int(std::lround(t.front()));
        } else if (auto v = comment_value(line, "total layers count")) {
            try {
                s.layer_count = std::stoi(*v);
            } catch (...) {}
        }
    }
    return s;
}

std::vector<Thumbnail> read_thumbnails(std::istream& in)
{
    std::vector<Thumbnail> out;
    std::string            line;
    Thumbnail              current;
    std::string            data;
    bool                   inside = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!inside) {
            // "; thumbnail begin 300x300 12345"
            int w = 0, h = 0;
            if (boost::starts_with(line, "; thumbnail begin ") && std::sscanf(line.c_str(), "; thumbnail begin %dx%d", &w, &h) == 2) {
                inside  = true;
                current = Thumbnail{w, h, {}};
                data.clear();
            }
            continue;
        }
        if (boost::starts_with(line, "; thumbnail end")) {
            inside      = false;
            current.png = base64_decode(data);
            if (!current.png.empty())
                out.push_back(std::move(current));
            continue;
        }
        if (line.size() > 2 && line[0] == ';')
            data += boost::trim_copy(line.substr(1));
    }
    return out;
}

const Thumbnail* largest(const std::vector<Thumbnail>& thumbnails)
{
    const Thumbnail* best = nullptr;
    for (const Thumbnail& t : thumbnails)
        if (best == nullptr || t.width * t.height > best->width * best->height)
            best = &t;
    return best;
}

bool write_griffin_gcode(std::istream& in, std::ostream& out, const GcodeSummary& summary, std::string& error)
{
    std::string line;
    bool        started = false;
    bool        in_header = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!started) {
            if (!boost::starts_with(line, ";START_OF_HEADER"))
                continue;
            started   = true;
            in_header = true;
        }
        if (in_header) {
            if (boost::starts_with(line, ";END_OF_HEADER"))
                in_header = false;
            else if (boost::starts_with(line, ";PRINT.TIME:"))
                line = ";PRINT.TIME:" + std::to_string(summary.print_time_s);
            else if (boost::starts_with(line, ";EXTRUDER_TRAIN.")) {
                // ";EXTRUDER_TRAIN.<n>.MATERIAL.<key>:<value>"
                int  n = -1;
                char key[64] = {};
                if (std::sscanf(line.c_str(), ";EXTRUDER_TRAIN.%d.MATERIAL.%63[^:]", &n, key) == 2 && n >= 0) {
                    const std::string k(key);
                    if (k == "VOLUME_USED" && size_t(n) < summary.volume_mm3.size())
                        line = ";EXTRUDER_TRAIN." + std::to_string(n) + ".MATERIAL.VOLUME_USED:" +
                               std::to_string(int(std::lround(summary.volume_mm3[n])));
                    else if (k == "GUID" && size_t(n) < summary.filament_types.size())
                        line = ";EXTRUDER_TRAIN." + std::to_string(n) + ".MATERIAL.GUID:" + material_guid(summary.filament_types[n]);
                }
            }
        }
        out << line << '\n';
    }
    if (!started) {
        error = _u8L("The G-code has no UltiMaker (Griffin) header. Use an UltiMaker printer profile.");
        return false;
    }
    return bool(out);
}

bool make_griffin_compatible(const fs::path& gcode, std::string& error)
{
    GcodeSummary summary;
    {
        boost::nowide::ifstream in(gcode.string());
        if (!in) {
            error = "Could not open " + gcode.string();
            return false;
        }
        summary = summarize_gcode(in);
    }
    if (!summary.has_griffin_header) {
        error = _u8L("The G-code has no UltiMaker (Griffin) header. Use an UltiMaker printer profile.");
        return false;
    }
    const fs::path tmp = gcode.string() + ".griffin";
    {
        boost::nowide::ifstream in(gcode.string());
        boost::nowide::ofstream out(tmp.string(), std::ios::binary | std::ios::trunc);
        if (!in || !out) {
            error = "Could not write " + tmp.string();
            return false;
        }
        if (!write_griffin_gcode(in, out, summary, error))
            return false;
    }
    boost::system::error_code ec;
    fs::rename(tmp, gcode, ec);
    if (ec) {
        error = ec.message();
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

bool write_ufp(const fs::path& gcode, const fs::path& ufp, std::string& error)
{
    const std::string model = read_file(gcode);
    if (model.empty()) {
        error = "Could not read " + gcode.string();
        return false;
    }
    std::vector<Thumbnail> thumbs;
    {
        std::istringstream ss(model);
        thumbs = read_thumbnails(ss);
    }
    const Thumbnail* thumb = largest(thumbs);

    const std::string content_types = R"(<?xml version="1.0" encoding="UTF-8"?>)"
                                      R"(<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">)"
                                      R"(<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>)"
                                      R"(<Default Extension="gcode" ContentType="text/x-gcode"/>)"
                                      R"(<Default Extension="png" ContentType="image/png"/>)"
                                      R"(</Types>)";
    const std::string root_rels = R"(<?xml version="1.0" encoding="UTF-8"?>)"
                                  R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)"
                                  R"(<Relationship Target="/3D/model.gcode" Id="rel0" Type="http://schemas.ultimaker.org/package/2018/relationships/gcode"/>)"
                                  R"(</Relationships>)";
    const std::string model_rels = R"(<?xml version="1.0" encoding="UTF-8"?>)"
                                   R"(<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">)"
                                   R"(<Relationship Target="/Metadata/thumbnail.png" Id="rel0" Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail"/>)"
                                   R"(</Relationships>)";
    std::vector<std::pair<std::string, const std::string*>> entries = {
        {"[Content_Types].xml", &content_types}, {"_rels/.rels", &root_rels}, {"3D/model.gcode", &model}};
    if (thumb != nullptr) {
        entries.emplace_back("3D/_rels/model.gcode.rels", &model_rels);
        entries.emplace_back("Metadata/thumbnail.png", &thumb->png);
    }
    return write_zip(ufp, entries, error);
}

// --- MakerBot ----------------------------------------------------------------------------------

std::optional<MakerbotMachine> makerbot_machine_for_model(const std::string& printer_model)
{
    const std::string m = lower(printer_model);
    MakerbotMachine   machine;
    // Most specific names first: "method xl" before "method x" before "method".
    if (m.find("method xl") != std::string::npos) {
        machine = {MakerbotKind::Method, "magma_10", {"mk14_hot", "mk14_hot_s"}, {}};
    } else if (m.find("method x") != std::string::npos) {
        machine = {MakerbotKind::Method, "lava_f", {"mk14_hot", "mk14_hot_s"}, {}};
    } else if (m.find("method") != std::string::npos) {
        machine = {MakerbotKind::Method, "fire_e", {"mk14", "mk14_s"}, {}};
    } else if (m.find("sketch sprint") != std::string::npos) {
        machine = {MakerbotKind::Sketch, "sketch_sprint", {"sketch_sprint_extruder"}, {}};
    } else if (m.find("sketch large") != std::string::npos) {
        machine = {MakerbotKind::Sketch, "sketch_large", {"sketch_l_extruder"}, {}};
    } else if (m.find("sketch") != std::string::npos) {
        machine = {MakerbotKind::Sketch, "sketch", {"sketch_extruder"}, {}};
    } else {
        return std::nullopt;
    }
    return machine;
}

std::string makerbot_material(const std::string& filament_type)
{
    static const std::map<std::string, std::string> ids = {
        {"PLA", "pla"},  {"PLA+", "im-pla"}, {"TOUGH PLA", "im-pla"}, {"ABS", "abs"},   {"ASA", "asa"},
        {"PETG", "pet"}, {"PET", "pet"},     {"PVA", "pva"},          {"PA", "nylon"}, {"NYLON", "nylon"},
        {"PA-CF", "nylon-cf"}, {"ABS-CF", "abs-cf10"}, {"HIPS", "sr30"}, {"SR-30", "sr30"},
    };
    auto it = ids.find(upper(boost::trim_copy(filament_type)));
    return it == ids.end() ? "pla" : it->second;
}

namespace {

json command(const char* function, json parameters, json metadata = json::object(), json tags = json::array())
{
    return json{{"command", {{"function", function}, {"metadata", std::move(metadata)}, {"parameters", std::move(parameters)}, {"tags", std::move(tags)}}}};
}

// Value of axis letter `axis` in a G-code word list, if present.
std::optional<double> word(const std::vector<std::string>& words, char axis)
{
    for (size_t i = 1; i < words.size(); ++i)
        if (!words[i].empty() && std::toupper(static_cast<unsigned char>(words[i][0])) == axis)
            return parse_number(std::string_view(words[i]).substr(1));
    return std::nullopt;
}

} // namespace

json gcode_to_jsontoolpath(std::istream& in, size_t extruders, ToolpathStats& stats)
{
    extruders = std::clamp<size_t>(extruders, 1, 2);
    stats     = ToolpathStats();
    stats.extrusion_mm.assign(extruders, 0.);

    json out = json::array();
    // Machine position. E per extruder, kept absolute as the toolpath wants it.
    double x = 0, y = 0, z = 0, feed = 30.; // mm/s
    std::array<double, 2> e{0., 0.};
    std::array<double, 2> e_offset{0., 0.}; // G92 E shifts
    bool                  relative_e   = false;
    bool                  relative_xyz = false;
    size_t                tool         = 0;
    bool                  fan_on       = false;
    std::string           line;

    auto axis_name = [](size_t t) { return t == 0 ? "a" : "b"; };
    auto add_bounds = [&](double px, double py, double pz) {
        if (!stats.has_bounds) {
            stats.x_min = stats.x_max = px;
            stats.y_min = stats.y_max = py;
            stats.z_min = stats.z_max = pz;
            stats.has_bounds          = true;
            return;
        }
        stats.x_min = std::min(stats.x_min, px);
        stats.x_max = std::max(stats.x_max, px);
        stats.y_min = std::min(stats.y_min, py);
        stats.y_max = std::max(stats.y_max, py);
        stats.z_min = std::min(stats.z_min, pz);
        stats.z_max = std::max(stats.z_max, pz);
    };

    while (std::getline(in, line)) {
        if (const size_t semi = line.find(';'); semi != std::string::npos) {
            // Orca's layer marker becomes the toolpath's layer comment.
            if (boost::starts_with(line, ";LAYER_CHANGE"))
                out.push_back(command("comment", {{"comment", "Layer Section " + std::to_string(stats.z_transitions)}}));
            line.erase(semi);
        }
        boost::trim(line);
        if (line.empty())
            continue;
        std::vector<std::string> words;
        boost::split(words, line, boost::is_space(), boost::token_compress_on);
        const std::string code = upper(words[0]);

        if (code == "G0" || code == "G1") {
            const double px = x, py = y, pz = z;
            const double pe = e[tool];
            if (auto v = word(words, 'X'))
                x = relative_xyz ? x + *v : *v;
            if (auto v = word(words, 'Y'))
                y = relative_xyz ? y + *v : *v;
            if (auto v = word(words, 'Z'))
                z = relative_xyz ? z + *v : *v;
            if (auto v = word(words, 'F'))
                feed = *v / 60.;
            if (auto v = word(words, 'E'))
                e[tool] = relative_e ? e[tool] + *v : *v + e_offset[tool];
            const bool moved = x != px || y != py || z != pz;
            if (!moved && e[tool] == pe)
                continue; // feed rate only
            std::string tag;
            if (e[tool] > pe)
                tag = moved ? "Infill" : "Restart";
            else if (e[tool] < pe)
                tag = "Retract";
            else
                tag = code == "G0" ? "Travel Move" : "Leaky Travel Move";
            json params = {{"x", x}, {"y", y}, {"z", z}, {"feedrate", feed}};
            json rel    = {{"x", false}, {"y", false}, {"z", false}};
            for (size_t t = 0; t < extruders; ++t) {
                params[axis_name(t)] = e[t];
                rel[axis_name(t)]    = false;
            }
            out.push_back(command("move", std::move(params), {{"relative", std::move(rel)}}, json::array({tag})));
            if (e[tool] > pe) {
                stats.extrusion_mm[tool] += e[tool] - pe;
                add_bounds(x, y, z);
            }
            const double dist = moved ? std::sqrt((x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz)) : std::abs(e[tool] - pe);
            if (feed > 0.)
                stats.duration_s += dist / feed;
            if (z > pz)
                ++stats.z_transitions;
        } else if (code == "G90") {
            relative_xyz = false;
        } else if (code == "G91") {
            relative_xyz = true;
        } else if (code == "M82") {
            relative_e = false;
        } else if (code == "M83") {
            relative_e = true;
        } else if (code == "G92") {
            if (auto v = word(words, 'E'))
                e_offset[tool] = e[tool] - *v;
        } else if (code == "M104" || code == "M109") {
            const size_t t = size_t(std::clamp(int(word(words, 'T').value_or(double(tool))), 0, int(extruders) - 1));
            if (auto s = word(words, 'S'))
                out.push_back(command("set_toolhead_temperature", {{"index", t}, {"temperature", int(std::lround(*s))}}));
        } else if (code == "M106") {
            if (!fan_on) {
                fan_on = true;
                out.push_back(command("toggle_fan", {{"index", 0}, {"value", true}}));
            }
            out.push_back(command("fan_duty", {{"index", 0}, {"value", std::clamp(word(words, 'S').value_or(255.) / 255., 0., 1.)}}));
        } else if (code == "M107") {
            fan_on = false;
            out.push_back(command("toggle_fan", {{"index", 0}, {"value", false}}));
        } else if (code.size() >= 2 && code[0] == 'T' && std::isdigit(static_cast<unsigned char>(code[1]))) {
            const size_t t = size_t(std::clamp(std::atoi(code.c_str() + 1), 0, int(extruders) - 1));
            if (t != tool) {
                tool = t;
                out.push_back(command("change_toolhead", {{"index", t}, {"x", x}, {"y", y}, {"z", z}}));
            }
        }
        // Everything else (heating waits, homing, M-codes the toolpath has no command for) is left to the
        // printer, which runs its own start and end sequences around a toolpath.
    }
    stats.commands = int(out.size());
    return out;
}

json makerbot_meta(const MakerbotMachine& machine, const GcodeSummary& summary, const ToolpathStats* stats)
{
    const size_t n = std::max<size_t>(1, machine.tool_types.size());
    auto         per_tool = [n](const auto& values, auto fallback) {
        json a = json::array();
        for (size_t i = 0; i < n; ++i)
            a.push_back(i < values.size() ? json(values[i]) : json(fallback));
        return a;
    };
    std::vector<std::string> materials = machine.materials;
    if (materials.empty())
        for (const std::string& t : summary.filament_types)
            materials.push_back(makerbot_material(t));

    json meta;
    meta["version"]       = "3.0.0";
    meta["bot_type"]      = machine.bot_type;
    meta["uuid"]          = boost::uuids::to_string(boost::uuids::random_generator()());
    meta["tool_types"]    = per_tool(machine.tool_types, std::string());
    meta["tool_type"]     = meta["tool_types"][0];
    meta["materials"]     = per_tool(materials, std::string("pla"));
    meta["material"]      = meta["materials"][0];
    meta["extruder_temperatures"] = per_tool(summary.temperatures, 0);
    meta["extruder_temperature"]  = meta["extruder_temperatures"][0];
    meta["platform_temperature"]  = summary.bed_temperature;
    meta["build_plane_temperature"] = 0;
    meta["duration_s"]            = summary.print_time_s > 0 ? summary.print_time_s : int(stats ? stats->duration_s : 0.);
    meta["commanded_duration_s"]  = meta["duration_s"];
    std::vector<double> lengths = summary.length_mm;
    if (stats != nullptr && lengths.empty())
        lengths = stats->extrusion_mm;
    meta["extrusion_distances_mm"] = per_tool(lengths, 0.);
    meta["extrusion_distance_mm"]  = meta["extrusion_distances_mm"][0];
    meta["extrusion_masses_g"]     = per_tool(summary.weight_g, 0.);
    meta["extrusion_mass_g"]       = meta["extrusion_masses_g"][0];
    meta["model_counts"]           = json::array({{{"count", 1}, {"name", "instance0"}}});
    if (stats != nullptr) {
        meta["total_commands"]    = stats->commands;
        meta["num_z_transitions"] = stats->z_transitions;
        meta["num_z_layers"]      = stats->z_transitions + 1;
        if (stats->has_bounds)
            meta["bounding_box"] = {{"x_min", stats->x_min}, {"x_max", stats->x_max}, {"y_min", stats->y_min},
                                    {"y_max", stats->y_max}, {"z_min", stats->z_min}, {"z_max", stats->z_max}};
    } else if (summary.layer_count > 0) {
        meta["num_z_layers"] = summary.layer_count;
    }
    return meta;
}

bool write_makerbot(const fs::path& gcode, const fs::path& out, const MakerbotMachine& machine, std::string& error)
{
    const std::string text = read_file(gcode);
    if (text.empty()) {
        error = "Could not read " + gcode.string();
        return false;
    }
    GcodeSummary           summary;
    std::vector<Thumbnail> thumbs;
    {
        std::istringstream ss(text);
        summary = summarize_gcode(ss);
    }
    {
        std::istringstream ss(text);
        thumbs = read_thumbnails(ss);
    }

    std::string   body;
    std::string   body_name;
    ToolpathStats stats;
    bool          have_stats = false;
    if (machine.kind == MakerbotKind::Method) {
        std::istringstream ss(text);
        body       = gcode_to_jsontoolpath(ss, std::max<size_t>(1, machine.tool_types.size()), stats).dump();
        body_name  = "print.jsontoolpath";
        have_stats = true;
    } else {
        body      = text;
        body_name = "print.gcode";
    }
    const std::string meta = makerbot_meta(machine, summary, have_stats ? &stats : nullptr).dump(4);

    std::vector<std::pair<std::string, const std::string*>> entries = {{"meta.json", &meta}, {body_name, &body}};
    // The printers show "thumbnail_<w>x<h>.png"; each one the G-code carries goes in under its own size.
    std::vector<std::string> names;
    names.reserve(thumbs.size());
    for (const Thumbnail& t : thumbs) {
        names.push_back("thumbnail_" + std::to_string(t.width) + "x" + std::to_string(t.height) + ".png");
        entries.emplace_back(names.back(), &t.png);
    }
    return write_zip(out, entries, error);
}

}} // namespace Slic3r::Ultimaker
