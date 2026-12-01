#include "SnapmakerTask.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r { namespace SnapmakerTask {

using nlohmann::json;

namespace {

std::string upper(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s)
{
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool ends_with(const std::string& s, const std::string& suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool is_hex(const std::string& s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

// "#RRGGBB" from the printer's "RRGGBBAA" (or "#RRGGBB"); white when unreadable.
std::string head_colour(std::string rgba)
{
    if (!rgba.empty() && rgba[0] == '#')
        rgba.erase(0, 1);
    if (rgba.size() < 6 || !is_hex(rgba.substr(0, 6)))
        return "#FFFFFF";
    return "#" + upper(rgba.substr(0, 6));
}

template<class T> T at_or(const json& array, size_t i, T fallback)
{
    if (!array.is_array() || i >= array.size())
        return fallback;
    const json& v = array[i];
    if constexpr (std::is_same_v<T, bool>)
        return v.is_boolean() ? v.get<bool>() : fallback;
    else
        return v.is_string() ? v.get<std::string>() : fallback;
}

// Characters the U1's filament macro takes in a quoted value.
std::string macro_value(const std::string& s)
{
    std::string out;
    for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '.' || c == '_' || c == '+' || c == '/' || c == '-')
            out += c;
    out = trim(out);
    return out.substr(0, 80);
}

std::string json_str(const json& j, const char* key)
{
    return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

int json_int(const json& j, const char* key, int fallback)
{
    if (!j.contains(key))
        return fallback;
    const json& v = j[key];
    if (v.is_number_integer())
        return v.get<int>();
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (!s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; }) && s.size() < 6)
            return std::stoi(s);
    }
    return fallback;
}

// Splits text into lines and calls fn(line_without_ending, begin, end_of_content) for each; stops when
// fn returns false.
template<class Fn> void for_each_line(const std::string& text, Fn&& fn)
{
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl  = text.find('\n', pos);
        size_t end = nl == std::string::npos ? text.size() : nl;
        size_t content_end = end > pos && text[end - 1] == '\r' ? end - 1 : end;
        if (!fn(pos, content_end))
            return;
        pos = nl == std::string::npos ? text.size() : nl + 1;
    }
}

bool layer_change_marker(const std::string& line)
{
    std::string t = trim(line);
    if (t.empty() || t[0] != ';')
        return false;
    t = upper(trim(t.substr(1)));
    return t.rfind("CHANGE_LAYER", 0) == 0 || t.rfind("LAYER_CHANGE", 0) == 0 || t.rfind("LAYER:", 0) == 0;
}

} // namespace

bool Status::idle() const
{
    static const std::set<std::string> ready = {"standby", "complete", "cancelled", "error"};
    return klippy_ready && ready.count(print_state) > 0;
}

std::string status_query_string() { return "webhooks&print_stats&print_task_config"; }

json status_query_params()
{
    return json{{"objects", {{"webhooks", nullptr}, {"print_stats", nullptr}, {"print_task_config", nullptr}}}};
}

bool parse_status(const json& result, Status& out)
{
    out = Status();
    if (!result.is_object() || !result.contains("status") || !result["status"].is_object())
        return false;
    const json& status = result["status"];
    if (status.contains("webhooks") && status["webhooks"].is_object())
        out.klippy_ready = json_str(status["webhooks"], "state") == "ready";
    if (status.contains("print_stats") && status["print_stats"].is_object())
        out.print_state = json_str(status["print_stats"], "state");
    if (!status.contains("print_task_config") || !status["print_task_config"].is_object())
        return false;
    out.task         = status["print_task_config"];
    const json& task = out.task;
    const json  empty;
    const json& exist   = task.contains("filament_exist") ? task["filament_exist"] : empty;
    const json& types   = task.contains("filament_type") ? task["filament_type"] : empty;
    const json& subs    = task.contains("filament_sub_type") ? task["filament_sub_type"] : empty;
    const json& colours = task.contains("filament_color_rgba") ? task["filament_color_rgba"] : empty;
    const json& vendors = task.contains("filament_vendor") ? task["filament_vendor"] : empty;
    if (!exist.is_array() || exist.size() < size_t(HEAD_COUNT) || !types.is_array() || types.size() < size_t(HEAD_COUNT))
        return false;
    for (int i = 0; i < HEAD_COUNT; ++i) {
        Head h;
        h.id                   = i;
        const std::string type = trim(at_or<std::string>(types, i, ""));
        h.loaded               = at_or<bool>(exist, i, false) && !type.empty() && upper(type) != "NONE";
        if (h.loaded) {
            h.type   = combine_type(type, at_or<std::string>(subs, i, ""));
            h.vendor = trim(at_or<std::string>(vendors, i, ""));
            if (upper(h.vendor) == "NONE")
                h.vendor.clear();
        }
        h.color = head_colour(at_or<std::string>(colours, i, ""));
        out.heads.push_back(std::move(h));
    }
    return true;
}

std::string combine_type(const std::string& type, const std::string& sub_type)
{
    const std::string base = upper(trim(type));
    const std::string sub  = upper(trim(sub_type));
    if (base.empty())
        return "PLA";
    if (sub.empty() || sub == "NONE" || sub == "GENERIC" || sub == "UNKNOWN")
        return base;
    if (sub == "CF" || sub == "GF")
        return ends_with(base, "-" + sub) ? base : base + "-" + sub;
    if (sub == "SNAPSPEED" || sub == "HS")
        return base + " HIGH SPEED";
    if (sub == "SILK" || sub == "WOOD" || sub == "MATTE" || sub == "MARBLE")
        return base + " " + sub;
    // Brand names (Polylite, Basic, ...) say nothing about the material.
    return base;
}

void split_type(const std::string& combined, std::string& type, std::string& sub_type)
{
    const std::string t = upper(trim(combined));
    sub_type.clear();
    type = t;
    for (const char* sub : {"CF", "GF"})
        if (ends_with(t, std::string("-") + sub)) {
            type     = t.substr(0, t.size() - 3);
            sub_type = sub;
            return;
        }
    if (ends_with(t, " HIGH SPEED")) {
        type     = t.substr(0, t.size() - 11);
        sub_type = "SNAPSPEED";
        return;
    }
    for (const char* sub : {"SILK", "WOOD", "MATTE", "MARBLE"})
        if (ends_with(t, std::string(" ") + sub)) {
            type     = t.substr(0, t.size() - std::string(sub).size() - 1);
            sub_type = sub;
            return;
        }
}

std::string material_family(const std::string& type)
{
    const std::string t = upper(trim(type));
    std::string       token;
    for (char c : t) {
        if (!std::isalnum(static_cast<unsigned char>(c)))
            break;
        token += c;
    }
    // Nylons: PA6, PA12, PA66 ... are all PA.
    if (token.size() > 2 && token.rfind("PA", 0) == 0 && std::isdigit(static_cast<unsigned char>(token[2])))
        return "PA";
    return token;
}

bool same_material(const std::string& a, const std::string& b)
{
    const std::string fa = material_family(a);
    return !fa.empty() && fa == material_family(b);
}

std::map<int, int> complete_mapping(const std::map<int, int>& chosen, const std::vector<int>& used)
{
    std::map<int, int> out = chosen;
    for (int id : used)
        if (out.count(id) == 0 && id >= 0 && id < HEAD_COUNT)
            out[id] = id;
    return out;
}

std::string settings_script(const Settings& s)
{
    std::vector<std::string> lines;
    std::set<int>            used;
    for (const auto& [logical, physical] : s.mapping) {
        if (logical < 0 || logical > 31 || physical < 0 || physical >= HEAD_COUNT)
            continue;
        lines.push_back("SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=" + std::to_string(logical) + " MAP_EXTRUDER=" + std::to_string(physical));
        used.insert(physical);
    }
    if (!used.empty()) {
        std::string list;
        for (int h : used)
            list += (list.empty() ? "" : ",") + std::to_string(h);
        lines.push_back("SET_PRINT_USED_EXTRUDERS EXTRUDERS=" + list);
    }
    lines.push_back(std::string("SET_PRINT_PREFERENCES BED_LEVEL=") + (s.prefs.leveling ? "1" : "0") +
                    " FLOW_CALIBRATE=" + (s.prefs.flow_calibration ? "1" : "0") + " TIME_LAPSE_CAMERA=" + (s.prefs.timelapse ? "1" : "0"));
    std::string out;
    for (const std::string& l : lines)
        out += (out.empty() ? "" : "\n") + l;
    return out;
}

bool verify(const json& task, const Settings& s)
{
    if (!task.is_object())
        return false;
    auto flag = [&](const char* key, bool want) { return task.contains(key) && task[key].is_boolean() && task[key].get<bool>() == want; };
    if (!flag("auto_bed_leveling", s.prefs.leveling) || !flag("flow_calibrate", s.prefs.flow_calibration) ||
        !flag("time_lapse_camera", s.prefs.timelapse))
        return false;
    std::set<int> used;
    for (const auto& [logical, physical] : s.mapping)
        if (logical >= 0 && logical <= 31 && physical >= 0 && physical < HEAD_COUNT)
            used.insert(physical);
    if (used.empty())
        return true;
    const json& table = task.contains("extruder_map_table") ? task["extruder_map_table"] : json();
    const json& heads = task.contains("extruders_used") ? task["extruders_used"] : json();
    if (!table.is_array() || !heads.is_array() || heads.size() < size_t(HEAD_COUNT))
        return false;
    for (const auto& [logical, physical] : s.mapping) {
        if (logical < 0 || logical > 31 || physical < 0 || physical >= HEAD_COUNT)
            continue;
        if (size_t(logical) >= table.size() || !table[logical].is_number_integer() || table[logical].get<int>() != physical)
            return false;
    }
    for (int i = 0; i < HEAD_COUNT; ++i)
        if (!heads[i].is_boolean() || heads[i].get<bool>() != (used.count(i) > 0))
            return false;
    return true;
}

Result apply(const Transport& transport, const Settings& settings, Status& status, std::string& detail)
{
    detail.clear();
    json result;
    if (!transport.query(result, detail) || !parse_status(result, status))
        return Result::NoStatus;
    if (!status.idle())
        return Result::Busy;
    if (!transport.run(settings_script(settings), detail))
        return Result::Rejected;
    Status after;
    json   confirmed;
    std::string ignored;
    if (!transport.query(confirmed, ignored) || !parse_status(confirmed, after) || !verify(after.task, settings))
        return Result::NotConfirmed;
    return Result::Ok;
}

void to_extended_info(const Settings& s, std::map<std::string, std::string>& info)
{
    std::string map;
    for (const auto& [logical, physical] : s.mapping)
        map += (map.empty() ? "" : ",") + std::to_string(logical) + ":" + std::to_string(physical);
    info["sm_setup"]     = "1";
    info["sm_map"]       = map;
    info["sm_level"]     = s.prefs.leveling ? "1" : "0";
    info["sm_flow"]      = s.prefs.flow_calibration ? "1" : "0";
    info["sm_timelapse"] = s.prefs.timelapse ? "1" : "0";
}

bool from_extended_info(const std::map<std::string, std::string>& info, Settings& s)
{
    s = Settings();
    auto get = [&](const char* key) {
        auto it = info.find(key);
        return it == info.end() ? std::string() : it->second;
    };
    if (get("sm_setup") != "1")
        return false;
    s.prefs.leveling         = get("sm_level") != "0";
    s.prefs.flow_calibration = get("sm_flow") == "1";
    s.prefs.timelapse        = get("sm_timelapse") != "0";
    const std::string map    = get("sm_map");
    size_t            pos    = 0;
    while (pos < map.size()) {
        size_t            comma = map.find(',', pos);
        const std::string pair  = map.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const size_t      colon = pair.find(':');
        if (colon != std::string::npos && colon > 0 && colon < 3 && pair.size() - colon == 2 &&
            std::all_of(pair.begin(), pair.begin() + colon, [](unsigned char c) { return std::isdigit(c) != 0; }) &&
            std::isdigit(static_cast<unsigned char>(pair[colon + 1]))) {
            const int logical  = std::stoi(pair.substr(0, colon));
            const int physical = pair[colon + 1] - '0';
            if (logical <= 31 && physical < HEAD_COUNT)
                s.mapping[logical] = physical;
        }
        pos = comma == std::string::npos ? map.size() : comma + 1;
    }
    return true;
}

size_t recolor_gcode(std::string& gcode, const std::map<int, int>& mapping, const std::vector<Head>& heads)
{
    std::map<int, std::string> shade; // logical tool -> "#RRGGBB"
    for (const auto& [logical, physical] : mapping)
        for (const Head& h : heads)
            if (h.id == physical && h.loaded)
                shade[logical] = h.color;
    if (shade.empty())
        return 0;
    size_t      count = 0;
    std::string out;
    out.reserve(gcode.size());
    size_t copied = 0;
    for_each_line(gcode, [&](size_t begin, size_t end) {
        const std::string line = gcode.substr(begin, end - begin);
        const size_t      semi = line.find(';');
        if (semi == std::string::npos || !trim(line.substr(0, semi)).empty())
            return true;
        const size_t eq = line.find('=', semi);
        if (eq == std::string::npos)
            return true;
        const std::string key = trim(line.substr(semi + 1, eq - semi - 1));
        if (key != "filament_colour" && key != "extruder_colour")
            return true;
        // Values are ';'-separated, one per filament.
        std::vector<std::string> parts;
        size_t                   p = eq + 1;
        for (;;) {
            size_t q = line.find(';', p);
            parts.push_back(line.substr(p, q == std::string::npos ? std::string::npos : q - p));
            if (q == std::string::npos)
                break;
            p = q + 1;
        }
        bool changed = false;
        for (const auto& [logical, colour] : shade) {
            if (size_t(logical) >= parts.size())
                continue;
            std::string& token = parts[logical];
            const size_t lead  = token.find_first_not_of(" \t");
            if (lead == std::string::npos)
                continue;
            const size_t tail = token.find_last_not_of(" \t");
            std::string  old  = token.substr(lead, tail - lead + 1);
            if (old.size() < 7 || old[0] != '#' || !is_hex(old.substr(1)) || (old.size() != 7 && old.size() != 9))
                continue;
            const std::string value = colour + (old.size() == 9 ? old.substr(7) : std::string());
            if (upper(old) == upper(value))
                continue;
            token   = token.substr(0, lead) + value + token.substr(tail + 1);
            changed = true;
            ++count;
        }
        if (changed) {
            std::string rebuilt = line.substr(0, eq + 1);
            for (size_t i = 0; i < parts.size(); ++i)
                rebuilt += (i ? ";" : "") + parts[i];
            out.append(gcode, copied, begin - copied);
            out += rebuilt;
            copied = end;
        }
        return true;
    });
    if (count > 0) {
        out.append(gcode, copied, std::string::npos);
        gcode.swap(out);
    }
    return count;
}

size_t apply_startup_preferences(std::string& gcode, const Preferences& prefs)
{
    const std::pair<const char*, bool> commands[] = {{"SET_PRINT_AUTO_BED_LEVELING", prefs.leveling},
                                                     {"SET_TIME_LAPSE_CAMERA", prefs.timelapse}};
    std::vector<std::pair<size_t, size_t>> ranges;
    std::vector<std::string>               replacement;
    for_each_line(gcode, [&](size_t begin, size_t end) {
        const std::string line = gcode.substr(begin, end - begin);
        if (layer_change_marker(line))
            return false;
        const std::string code = upper(trim(line.substr(0, line.find(';'))));
        for (const auto& [name, on] : commands) {
            const std::string prefix = std::string(name) + " ENABLE=";
            if (code.size() == prefix.size() + 1 && code.rfind(prefix, 0) == 0 && (code.back() == '0' || code.back() == '1')) {
                const std::string wanted = prefix + (on ? "1" : "0");
                if (code != wanted) {
                    ranges.emplace_back(begin, end);
                    replacement.push_back(wanted);
                }
            }
        }
        return true;
    });
    for (size_t i = ranges.size(); i-- > 0;)
        gcode.replace(ranges[i].first, ranges[i].second - ranges[i].first, replacement[i]);
    return ranges.size();
}

std::string timestamped_name(const std::string& file_name, std::time_t when)
{
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &when);
#else
    localtime_r(&when, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    const std::string lower = [&] {
        std::string l = file_name;
        for (char& c : l)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return l;
    }();
    size_t dot = std::string::npos;
    for (const char* ext : {".gcode.3mf", ".gcode", ".3mf"})
        if (ends_with(lower, ext)) {
            dot = file_name.size() - std::string(ext).size();
            break;
        }
    if (dot == std::string::npos) {
        const size_t slash = file_name.find_last_of("/\\");
        const size_t last  = file_name.rfind('.');
        dot                = last != std::string::npos && (slash == std::string::npos || last > slash) ? last : file_name.size();
    }
    return file_name.substr(0, dot) + "_" + stamp + file_name.substr(dot);
}

std::string filament_command(const json& print, const std::string& vendor)
{
    if (!print.is_object() || !print.contains("command") || !print["command"].is_string())
        return {};
    const std::string command = print["command"].get<std::string>();
    const int         ams     = json_int(print, "ams_id", -1);
    const int         slot    = json_int(print, "slot_id", -1);
    const int         head    = ams >= 0 && slot >= 0 ? ams * 4 + slot : -1;
    if (command == "ams_change_filament") {
        // An unload names no head (slot 255), so only loads are handled.
        if (head < 0 || head >= HEAD_COUNT || slot == 255)
            return {};
        return "AUTO_FEEDING EXTRUDER=" + std::to_string(head) + " LOAD=1";
    }
    if (command != "ams_filament_setting" || head < 0 || head >= HEAD_COUNT)
        return {};
    std::string colour = json_str(print, "tray_color");
    if (!colour.empty() && colour[0] == '#')
        colour.erase(0, 1);
    if (colour.size() == 6)
        colour += "FF";
    if (colour.size() != 8 || !is_hex(colour))
        return {};
    colour                       = upper(colour);
    const std::string colour_arg = " FILAMENT_COLOR_RGBA=" + colour;
    const std::string combined   = macro_value(json_str(print, "tray_type"));
    if (combined.empty())
        return "SET_PRINT_FILAMENT_CONFIG CONFIG_EXTRUDER=" + std::to_string(head) + colour_arg;
    std::string type, sub;
    split_type(combined, type, sub);
    type = macro_value(type);
    sub  = macro_value(sub);
    if (type.empty())
        return {};
    std::string v = macro_value(vendor);
    if (v.empty())
        v = "Generic";
    return "SET_PRINT_FILAMENT_CONFIG CONFIG_EXTRUDER=" + std::to_string(head) + " VENDOR=\"" + v + "\" FILAMENT_TYPE=\"" + type +
           "\" FILAMENT_SUBTYPE=\"" + sub + "\"" + colour_arg;
}

}} // namespace Slic3r::SnapmakerTask
