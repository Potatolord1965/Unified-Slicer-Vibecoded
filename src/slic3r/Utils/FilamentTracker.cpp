#include "FilamentTracker.hpp"

#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

namespace Slic3r { namespace FilamentTracker {

using nlohmann::json;
namespace fs = boost::filesystem;

namespace {

constexpr size_t MAX_JOBS = 200;

std::recursive_mutex& db_mutex()
{
    static std::recursive_mutex m;
    return m;
}

std::mutex& listener_mutex()
{
    static std::mutex m;
    return m;
}

std::function<void(const std::vector<LowStock>&)>& listener()
{
    static std::function<void(const std::vector<LowStock>&)> fn;
    return fn;
}

fs::path db_file() { return fs::path(data_dir()) / "filament_tracker" / "spools.json"; }

// Where the Filament Tracker plug-in of earlier builds kept the same file.
fs::path old_db_file() { return fs::path(data_dir()) / "orca_plugins" / "filament_tracker" / "filament_tracker_data" / "spools.json"; }

json default_db()
{
    return {{"version", 1},
            {"spools", json::array()},
            {"slots", json::object()},
            // The preset each slot's choice was made for: a slot keeps its spool, or its explicit
            // "no spool" (""), only while the project's filament in that slot is still that preset.
            {"slot_presets", json::object()},
            {"jobs", json::array()},
            {"options", {{"auto_deduct_on_upload", false}, {"low_stock_g", 50}}}};
}

double num(const json& v, double fallback = 0)
{
    if (v.is_number())
        return v.get<double>();
    if (v.is_string()) {
        // Always '.', whatever the locale (std::stod follows it).
        const std::string text  = boost::trim_copy(v.get<std::string>());
        size_t            used  = 0;
        const double      value = string_to_double_decimal_point(text, &used);
        if (used > 0)
            return value;
    }
    return fallback;
}

double field(const json& obj, const char* key, double fallback = 0) { return obj.is_object() && obj.contains(key) ? num(obj[key], fallback) : fallback; }

std::string text(const json& obj, const char* key)
{
    return obj.is_object() && obj.contains(key) && obj[key].is_string() ? obj[key].get<std::string>() : std::string();
}

double round2(double v) { return std::round(v * 100) / 100; }

std::string new_id()
{
    static std::mt19937_64 rng{std::random_device{}()};
    static const char      digits[] = "0123456789abcdef";
    std::string            id;
    for (int i = 0; i < 12; ++i)
        id += digits[rng() % 16];
    return id;
}

int64_t now_s() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

json* find_spool(json& db, const std::string& id)
{
    for (json& s : db["spools"])
        if (text(s, "id") == id)
            return &s;
    return nullptr;
}

const json* find_spool(const json& db, const std::string& id)
{
    for (const json& s : db["spools"])
        if (text(s, "id") == id)
            return &s;
    return nullptr;
}

json* find_job(json& db, const std::string& id)
{
    for (json& j : db["jobs"])
        if (text(j, "id") == id)
            return &j;
    return nullptr;
}

std::string slot_spool(const json& db, int slot)
{
    const std::string key = std::to_string(slot);
    return db["slots"].contains(key) && db["slots"][key].is_string() ? db["slots"][key].get<std::string>() : std::string();
}

// "a;b;c", "a,b" or "\"a\";\"b\"" as a list.
std::vector<std::string> split_list(std::string value)
{
    boost::algorithm::trim(value);
    std::vector<std::string> out;
    if (!value.empty() && value.front() == '"') {
        static const std::regex quoted("\"([^\"]*)\"");
        for (auto it = std::sregex_iterator(value.begin(), value.end(), quoted); it != std::sregex_iterator(); ++it)
            out.push_back(boost::algorithm::trim_copy((*it)[1].str()));
        return out;
    }
    const char        sep = value.find(';') != std::string::npos ? ';' : ',';
    std::stringstream ss(value);
    std::string       item;
    while (std::getline(ss, item, sep))
        out.push_back(boost::algorithm::trim_copy(item));
    return out;
}

std::string file_md5(const std::string& path)
{
    std::string p = path, md5;
    bbl_calc_md5(p, md5);
    boost::algorithm::to_lower(md5);
    return md5;
}

// "presets" (a list), else the single "preset" of earlier versions; blanks and repeats dropped.
std::vector<std::string> presets_of(const json& spool)
{
    std::vector<std::string> out;
    auto add = [&out](const json& v) {
        if (!v.is_string())
            return;
        const std::string name = boost::algorithm::trim_copy(v.get<std::string>());
        if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end())
            out.push_back(name);
    };
    if (spool.is_object() && spool.contains("presets") && spool["presets"].is_array())
        for (const json& v : spool["presets"])
            add(v);
    else if (spool.is_object() && spool.contains("preset"))
        add(spool["preset"]);
    return out;
}

void normalize(json& db)
{
    const json defaults = default_db();
    if (!db.is_object())
        db = defaults;
    for (auto it = defaults.begin(); it != defaults.end(); ++it)
        if (!db.contains(it.key()) || db[it.key()].type() != it.value().type())
            db[it.key()] = it.value();
    for (auto it = defaults["options"].begin(); it != defaults["options"].end(); ++it)
        if (!db["options"].contains(it.key()))
            db["options"][it.key()] = it.value();
    // Spools saved before a spool could link several presets have one "preset".
    for (json& spool : db["spools"])
        if (spool.is_object() && !(spool.contains("presets") && spool["presets"].is_array()))
            spool["presets"] = presets_of(spool);
}

} // namespace

// --- Storage --------------------------------------------------------------------------------------

json load()
{
    std::lock_guard<std::recursive_mutex> lock(db_mutex());
    boost::system::error_code ec;
    fs::path                  file = db_file();
    // Bring over the plug-in's data the first time.
    if (!fs::exists(file, ec) && fs::exists(old_db_file(), ec))
        file = old_db_file();
    json db;
    boost::nowide::ifstream in(file.string());
    if (in) {
        std::stringstream ss;
        ss << in.rdbuf();
        db = json::parse(ss.str(), nullptr, false);
    }
    normalize(db);
    return db;
}

void save(const json& db)
{
    std::lock_guard<std::recursive_mutex> lock(db_mutex());
    const fs::path            file = db_file();
    boost::system::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path tmp = file.string() + ".tmp";
    {
        boost::nowide::ofstream out(tmp.string(), std::ios::binary | std::ios::trunc);
        if (!out) {
            BOOST_LOG_TRIVIAL(error) << "Filament Tracker: cannot write " << tmp.string();
            return;
        }
        out << db.dump(1);
    }
    fs::rename(tmp, file, ec);
    if (ec)
        BOOST_LOG_TRIVIAL(error) << "Filament Tracker: cannot save " << file.string() << ": " << ec.message();
}

// --- G-code ---------------------------------------------------------------------------------------

json parse_gcode_usage(const std::string& gcode_path)
{
    static const std::vector<std::pair<std::string, std::regex>> keys = {
        {"grams", std::regex(R"(^;\s*filament used \[g\]\s*=\s*(.+)$)")},
        {"mm", std::regex(R"(^;\s*filament used \[mm\]\s*=\s*(.+)$)")},
        {"presets", std::regex(R"(^;\s*filament_settings_id\s*=\s*(.+)$)")},
        {"types", std::regex(R"(^;\s*filament_type\s*=\s*(.+)$)")},
        {"colours", std::regex(R"(^;\s*filament_colour\s*=\s*(.+)$)")},
    };
    std::map<std::string, std::vector<std::string>> found;

    // The usage is at the head (BBL-style header) or near the tail of the file.
    boost::nowide::ifstream in(gcode_path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open " + gcode_path);
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    std::vector<std::string> chunks;
    auto read_at = [&](std::streamoff pos, std::streamoff len) {
        std::string buf(size_t(len), '\0');
        in.clear();
        in.seekg(pos);
        in.read(buf.data(), len);
        buf.resize(size_t(in.gcount()));
        chunks.push_back(std::move(buf));
    };
    read_at(0, std::min<std::streamoff>(size, 256 * 1024));
    if (size > 256 * 1024)
        read_at(std::max<std::streamoff>(256 * 1024, size - 512 * 1024), size - std::max<std::streamoff>(256 * 1024, size - 512 * 1024));
    for (const std::string& chunk : chunks) {
        std::stringstream ss(chunk);
        std::string       line;
        while (std::getline(ss, line)) {
            if (line.empty() || line[0] != ';')
                continue;
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            for (const auto& [key, rx] : keys) {
                std::smatch m;
                if (!found.count(key) && std::regex_match(line, m, rx))
                    found[key] = split_list(m[1].str());
            }
        }
    }
    std::vector<double> grams;
    for (const std::string& g : found["grams"])
        grams.push_back(num(json(g)));
    const size_t n   = grams.size();
    auto         pad = [n](std::vector<std::string> list) {
        list.resize(n);
        return list;
    };
    std::vector<double> mm;
    for (const std::string& v : found["mm"])
        mm.push_back(num(json(v)));
    mm.resize(n, 0.0);
    return {{"grams", grams}, {"mm", mm}, {"presets", pad(found["presets"])}, {"types", pad(found["types"])}, {"colours", pad(found["colours"])}};
}

// --- Operations -----------------------------------------------------------------------------------

json& upsert_spool(json& db, const json& data)
{
    const std::string id    = text(data, "id");
    json*             spool = id.empty() ? nullptr : find_spool(db, id);
    if (spool == nullptr) {
        db["spools"].push_back({{"id", new_id()}, {"created", now_s()}, {"archived", false}});
        spool = &db["spools"].back();
    }
    for (const char* key : {"name", "brand", "material", "color", "hex", "notes"})
        if (data.contains(key))
            (*spool)[key] = boost::algorithm::trim_copy(data[key].is_string() ? data[key].get<std::string>() : std::string());
    // Linked presets: a list, or one preset as earlier versions sent. "preset" keeps the first, for
    // older versions reading the same file.
    if (data.contains("presets") || data.contains("preset")) {
        const std::vector<std::string> presets = presets_of(data);
        (*spool)["presets"]                    = presets;
        (*spool)["preset"]                     = presets.empty() ? std::string() : presets.front();
    } else if (!spool->contains("presets")) {
        (*spool)["presets"] = json::array();
    }
    for (const char* key : {"total_g", "remaining_g", "tare_g", "cost_per_kg", "diameter"})
        if (data.contains(key))
            (*spool)[key] = round2(num(data[key]));
    if (!spool->contains("total_g"))
        (*spool)["total_g"] = 1000.0;
    if (!spool->contains("remaining_g"))
        (*spool)["remaining_g"] = (*spool)["total_g"];
    if (!spool->contains("tare_g"))
        (*spool)["tare_g"] = 0.0;
    if (!spool->contains("diameter"))
        (*spool)["diameter"] = 1.75;
    if (text(*spool, "name").empty()) {
        std::string name;
        for (const char* key : {"brand", "material", "color"})
            if (const std::string v = text(*spool, key); !v.empty())
                name += (name.empty() ? "" : " ") + v;
        (*spool)["name"] = name.empty() ? _u8L("Spool") : name;
    }
    return *spool;
}

void weigh_spool(json& db, const std::string& spool_id, double gross_g)
{
    json* spool = find_spool(db, spool_id);
    if (spool == nullptr)
        throw std::runtime_error(_u8L("Spool not found."));
    (*spool)["remaining_g"] = round2(std::max(0.0, gross_g - field(*spool, "tare_g")));
}

json& duplicate_spool(json& db, const std::string& spool_id)
{
    const json* source = find_spool(db, spool_id);
    if (source == nullptr)
        throw std::runtime_error(_u8L("Spool not found."));
    json copy = *source;
    copy["id"]          = new_id();
    copy["created"]     = now_s();
    copy["archived"]    = false;
    copy["remaining_g"] = field(copy, "total_g", 1000.0);
    db["spools"].push_back(std::move(copy));
    return db["spools"].back();
}

namespace {
// db["slot_presets"], made an object first: databases from older versions, or built by hand, lack it.
json& slot_presets_of(json& db)
{
    json& slot_presets = db["slot_presets"];
    if (!slot_presets.is_object())
        slot_presets = json::object();
    return slot_presets;
}

void drop_from_slots(json& db, const std::string& spool_id)
{
    for (auto it = db["slots"].begin(); it != db["slots"].end();) {
        if (it.value() != spool_id) {
            ++it;
            continue;
        }
        slot_presets_of(db).erase(it.key());
        it = db["slots"].erase(it);
    }
}

bool links_preset(const json& spool, const std::string& preset)
{
    const std::vector<std::string> linked = presets_of(spool);
    return std::find(linked.begin(), linked.end(), preset) != linked.end();
}

// The spool a job's filament `index` came from: the one its slot had when the job was captured,
// else (jobs captured before that was recorded) the slot's spool now.
std::string job_spool(const json& db, const json& job, size_t index)
{
    if (job.contains("spools") && job["spools"].is_array() && index < job["spools"].size() && job["spools"][index].is_string())
        return job["spools"][index].get<std::string>();
    return slot_spool(db, int(index) + 1);
}
} // namespace

void set_archived(json& db, const std::string& spool_id, bool archived)
{
    json* spool = find_spool(db, spool_id);
    if (spool == nullptr)
        throw std::runtime_error(_u8L("Spool not found."));
    (*spool)["archived"] = archived;
    if (archived)
        drop_from_slots(db, spool_id);
}

void delete_spool(json& db, const std::string& spool_id)
{
    json& spools = db["spools"];
    spools.erase(std::remove_if(spools.begin(), spools.end(), [&spool_id](const json& s) { return text(s, "id") == spool_id; }), spools.end());
    drop_from_slots(db, spool_id);
}

void link_preset(json& db, const std::string& spool_id, const std::string& preset)
{
    json* spool = find_spool(db, spool_id);
    if (spool == nullptr)
        throw std::runtime_error(_u8L("Spool not found."));
    std::vector<std::string> presets = presets_of(*spool);
    const std::string        name    = boost::algorithm::trim_copy(preset);
    if (name.empty() || std::find(presets.begin(), presets.end(), name) != presets.end())
        return;
    presets.push_back(name);
    (*spool)["presets"] = presets;
    (*spool)["preset"]  = presets.front();
}

void auto_assign_slots(json& db, const std::vector<std::string>& presets)
{
    json& slots        = db["slots"];
    json& slot_presets = slot_presets_of(db);
    for (size_t i = 0; i < presets.size(); ++i) {
        const std::string key = std::to_string(i + 1);
        if (presets[i].empty())
            continue;
        if (slots.contains(key)) {
            const std::string chosen = slots[key].is_string() ? slots[key].get<std::string>() : std::string();
            const json*       spool  = chosen.empty() ? nullptr : find_spool(static_cast<const json&>(db), chosen);
            bool              keep;
            if (slot_presets.contains(key))
                keep = slot_presets[key] == presets[i]; // chosen for this preset: a spool or an explicit "no spool"
            else
                keep = spool != nullptr && links_preset(*spool, presets[i]); // a choice from before presets were recorded
            if (keep && !chosen.empty() && (spool == nullptr || spool->value("archived", false)))
                keep = false;
            if (keep) {
                slot_presets[key] = presets[i];
                continue;
            }
            slots.erase(key);
        }
        slot_presets.erase(key);
        const json* best = nullptr;
        for (const json& s : db["spools"]) {
            if (s.value("archived", false) || field(s, "remaining_g") <= 0 || !links_preset(s, presets[i]))
                continue;
            if (best == nullptr || field(s, "remaining_g") < field(*best, "remaining_g")) // use up the emptiest first
                best = &s;
        }
        if (best != nullptr) {
            slots[key]        = text(*best, "id");
            slot_presets[key] = presets[i];
        }
    }
}

void assign_slot(json& db, int slot, const std::string& spool_id, const std::string& preset)
{
    const std::string key = std::to_string(slot);
    db["slots"][key]      = spool_id; // "" is an explicit "no spool"
    json&             slot_presets = slot_presets_of(db);
    if (preset.empty())
        slot_presets.erase(key);
    else
        slot_presets[key] = preset;
    if (!spool_id.empty() && !preset.empty())
        link_preset(db, spool_id, preset);
    // Waiting prints of this slot's filament now come off the chosen spool.
    const size_t index = size_t(slot - 1);
    for (json& job : db["jobs"])
        if (text(job, "status") == "pending" && job.contains("spools") && job["spools"].is_array() && index < job["spools"].size() &&
            job.contains("presets") && job["presets"].is_array() && index < job["presets"].size() && job["presets"][index] == preset)
            job["spools"][index] = spool_id;
}

json* add_job(json& db, const json& usage, const std::string& name, const std::string& host, const std::string& md5)
{
    const json& grams = usage["grams"];
    if (!std::any_of(grams.begin(), grams.end(), [](const json& g) { return num(g) > 0; }))
        return nullptr;
    for (const json& job : db["jobs"])
        if (text(job, "md5") == md5 && text(job, "status") == "pending")
            return nullptr; // the same file captured twice (export, then upload)
    const std::vector<std::string> presets = usage["presets"].get<std::vector<std::string>>();
    auto_assign_slots(db, presets);
    json spools = json::array();
    for (size_t i = 0; i < grams.size(); ++i)
        spools.push_back(slot_spool(db, int(i) + 1));
    json job{{"spools", spools}, {"id", new_id()},          {"time", now_s()},           {"name", name},
             {"host", host},            {"md5", md5},                {"grams", grams},
             {"presets", usage["presets"]}, {"types", usage["types"]}, {"colours", usage["colours"]},
             {"status", "pending"},     {"deducted", json::object()}};
    db["jobs"].insert(db["jobs"].begin(), std::move(job));
    if (db["jobs"].size() > MAX_JOBS)
        db["jobs"].erase(db["jobs"].begin() + MAX_JOBS, db["jobs"].end());
    return &db["jobs"][0];
}

std::vector<LowStock> low_stock(const json& db, const json& job)
{
    std::vector<LowStock> out;
    const json&           grams = job["grams"];
    for (size_t i = 0; i < grams.size(); ++i) {
        const double g     = num(grams[i]);
        const json*  spool = find_spool(db, job_spool(db, job, i));
        if (g > 0 && spool != nullptr && field(*spool, "remaining_g") < g)
            out.push_back({int(i) + 1, text(*spool, "name"), field(*spool, "remaining_g"), g});
    }
    return out;
}

double complete_job(json& db, const std::string& job_id, double fraction)
{
    json* job = find_job(db, job_id);
    if (job == nullptr)
        throw std::runtime_error(_u8L("Job not found."));
    const std::string status = text(*job, "status");
    if (status == "printed" || status == "failed")
        throw std::runtime_error(_u8L("This job was already subtracted."));
    fraction = std::clamp(fraction, 0.0, 1.0);
    json        deducted = json::object();
    double      total    = 0;
    const json& grams    = (*job)["grams"];
    for (size_t i = 0; i < grams.size(); ++i) {
        json* spool = find_spool(db, job_spool(db, *job, i));
        if (spool == nullptr || num(grams[i]) <= 0)
            continue;
        // What actually came off the spool, which Undo gives back: never more than it had.
        const double before        = field(*spool, "remaining_g");
        (*spool)["remaining_g"]    = round2(std::max(0.0, before - round2(num(grams[i]) * fraction)));
        const double used          = round2(before - field(*spool, "remaining_g"));
        const std::string id       = text(*spool, "id");
        deducted[id]               = round2(field(deducted, id.c_str()) + used);
        total += used;
    }
    (*job)["deducted"] = deducted;
    (*job)["status"]   = fraction >= 1.0 ? "printed" : "failed";
    (*job)["fraction"] = fraction;
    return total;
}

void undo_job(json& db, const std::string& job_id)
{
    json* job = find_job(db, job_id);
    if (job == nullptr)
        throw std::runtime_error(_u8L("Job not found."));
    if (job->contains("deducted") && (*job)["deducted"].is_object())
        for (auto it = (*job)["deducted"].begin(); it != (*job)["deducted"].end(); ++it)
            if (json* spool = find_spool(db, it.key()))
                (*spool)["remaining_g"] = round2(field(*spool, "remaining_g") + num(it.value()));
    (*job)["deducted"] = json::object();
    (*job)["status"]   = "pending";
}

json stats(const json& db)
{
    int    count = 0;
    double left = 0, value = 0, used = 0;
    for (const json& s : db["spools"]) {
        if (s.value("archived", false))
            continue;
        ++count;
        left += field(s, "remaining_g");
        value += field(s, "remaining_g") / 1000.0 * field(s, "cost_per_kg");
    }
    for (const json& j : db["jobs"])
        if (j.contains("deducted") && j["deducted"].is_object())
            for (const json& g : j["deducted"])
                used += num(g);
    return {{"spools", count}, {"remaining_g", std::round(left * 10) / 10}, {"value", round2(value)}, {"used_g", std::round(used * 10) / 10}};
}

// --- Capture --------------------------------------------------------------------------------------

std::vector<LowStock> capture(const std::string& gcode_path, const std::string& output_name, const std::string& host)
{
    std::vector<LowStock> warnings;
    try {
        const json usage = parse_gcode_usage(gcode_path);
        {
            std::lock_guard<std::recursive_mutex> lock(db_mutex());
            json              db         = load();
            const std::string name       = fs::path(output_name.empty() ? gcode_path : output_name).filename().string();
            const std::string md5        = file_md5(gcode_path);
            const bool        sent       = !host.empty() && host != "File";
            const bool        auto_count = sent && db["options"].value("auto_deduct_on_upload", false);
            if (json* job = add_job(db, usage, name, host.empty() ? "File" : host, md5)) {
                warnings = low_stock(db, *job);
                if (auto_count)
                    complete_job(db, text(*job, "id"), 1.0);
            } else {
                // The same file again: exported first and now sent, its pending job is this print.
                json* pending = nullptr;
                for (json& j : db["jobs"])
                    if (text(j, "md5") == md5 && text(j, "status") == "pending")
                        pending = &j;
                if (pending == nullptr || !sent)
                    return warnings;
                (*pending)["host"] = host;
                if (auto_count)
                    complete_job(db, text(*pending, "id"), 1.0);
            }
            save(db);
        }
        std::function<void(const std::vector<LowStock>&)> fn;
        {
            std::lock_guard<std::mutex> lock(listener_mutex());
            fn = listener();
        }
        if (fn)
            fn(warnings);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Filament Tracker could not read the G-code: " << e.what();
    }
    return warnings;
}

void set_on_changed(std::function<void(const std::vector<LowStock>&)> fn)
{
    std::lock_guard<std::mutex> lock(listener_mutex());
    listener() = std::move(fn);
}

}} // namespace Slic3r::FilamentTracker
