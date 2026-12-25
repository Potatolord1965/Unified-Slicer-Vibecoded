#include "ResinProfileImport.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <ios>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include "Config.hpp"
#include "PrintConfig.hpp"

namespace Slic3r {
namespace ResinProfiles {

using json = nlohmann::json;

std::string source_name(Source source) { return source == Source::Chitubox ? "CHITUBOX" : "Lychee"; }

namespace {

// Both apps store single precision floats (0.05000000074505806 for 0.05): give back the shortest decimal
// that is the same float, so a profile reads 0.05 here too.
double from_f32(double v)
{
    const float f = float(v);
    if (!std::isfinite(f))
        return v;
    for (int digits = 1; digits <= 9; ++digits) {
        const double scale = std::pow(10., digits);
        const double r     = std::round(v * scale) / scale;
        if (float(r) == f)
            return r;
    }
    return v;
}

void set_float(DynamicPrintConfig &config, const char *key, std::optional<double> value)
{
    if (!value || !std::isfinite(*value))
        return;
    // Keep each value inside the range the setting accepts, so a stray value (CHITUBOX writes 0.001 mm/min
    // for a speed it doesn't use) can't make an invalid profile.
    const ConfigOptionDef *def = print_config_def.get(key);
    double v = *value;
    if (def != nullptr)
        v = std::clamp(v, double(def->min), double(def->max));
    config.set_key_value(key, new ConfigOptionFloat(v));
}

void set_int(DynamicPrintConfig &config, const char *key, std::optional<double> value)
{
    if (!value || !std::isfinite(*value) || *value < 0. || std::floor(*value) != *value)
        return;
    const ConfigOptionDef *def = print_config_def.get(key);
    double v = *value;
    if (def != nullptr)
        v = std::clamp(v, double(def->min), double(def->max));
    if (v > double(std::numeric_limits<int>::max()))
        return;
    config.set_key_value(key, new ConfigOptionInt(int(v)));
}

// Speeds below 1 mm/min stand for "not used" in both apps: keep the profile's own value then.
std::optional<double> speed(std::optional<double> v) { return v && *v >= 1. ? v : std::nullopt; }

// The scale compensation of both apps is a percentage, 100 = none; ours is a factor.
void set_scale(DynamicPrintConfig &config, std::optional<double> x, std::optional<double> y, std::optional<double> z)
{
    if (!x || !y || !z || *x <= 0. || *y <= 0. || *z <= 0.)
        return;
    set_float(config, "material_correction_x", from_f32(*x / 100.));
    set_float(config, "material_correction_y", from_f32(*y / 100.));
    set_float(config, "material_correction_z", from_f32(*z / 100.));
}

// Density in g/ml. A profile that has a bottle counts it from the bottle's weight and volume instead: the GUI
// keeps those in step when it saves the resin on top of one.
void set_density(DynamicPrintConfig &config, std::optional<double> density)
{
    if (!density || *density <= 0.)
        return;
    set_float(config, "material_density", from_f32(*density));
}

double fval(const DynamicPrintConfig &config, const char *key, double fallback)
{
    const ConfigOption *opt = config.option(key);
    if (opt == nullptr)
        opt = print_config_def.get(key) ? print_config_def.get(key)->default_value.get() : nullptr;
    return opt != nullptr ? opt->getFloat() : fallback;
}

// --- CHITUBOX ---------------------------------------------------------------------------------------

std::optional<double> chitu_number(const json &parent, const char *key)
{
    auto it = parent.find(key);
    if (it == parent.end())
        return std::nullopt;
    const json &v = it->is_object() && it->contains("currentvalue") ? (*it)["currentvalue"] : *it;
    if (v.is_number())
        return from_f32(v.get<double>());
    if (v.is_boolean())
        return v.get<bool>() ? 1. : 0.;
    return std::nullopt;
}

std::string chitu_text(const json &parent, const char *key)
{
    auto it = parent.find(key);
    if (it == parent.end())
        return {};
    const json &v = it->is_object() && it->contains("currentvalue") ? (*it)["currentvalue"] : *it;
    return v.is_string() ? v.get<std::string>() : std::string();
}

Resin chitubox_resin(const json &slice, const std::string &printer)
{
    static const json empty = json::object();
    const json &print    = slice.contains("print") && slice["print"].is_object() ? slice["print"] : empty;
    const json &advanced = slice.contains("advanced") && slice["advanced"].is_object() ? slice["advanced"] : empty;
    const json &material = slice.contains("resin") && slice["resin"].is_object() ? slice["resin"] : empty;
    auto p = [&print](const char *key) { return chitu_number(print, key); };
    auto a = [&advanced](const char *key) { return chitu_number(advanced, key); };

    Resin r;
    r.source  = Source::Chitubox;
    r.name    = slice.contains("name") && slice["name"].is_string() ? slice["name"].get<std::string>() : std::string();
    r.printer = printer;
    r.layer_height = p("layerheight").value_or(0.);

    DynamicPrintConfig &c = r.config;
    set_float(c, "exposure_time", p("normalexposuretime"));
    set_float(c, "initial_exposure_time", p("bottomlayerexposuretime"));
    set_int(c, "bottom_layer_count", p("bottomlayercount"));
    set_float(c, "lift_distance", p("normallayerliftheight"));
    set_float(c, "lift_speed", speed(p("normallayerliftspeed")));
    set_float(c, "bottom_lift_distance", p("bottomlayerliftheight"));
    set_float(c, "bottom_lift_speed", speed(p("bottomlayerliftspeed")));
    set_float(c, "retract_speed", speed(p("normallayerdropspeed")));
    // The second stage, on top of the first (Two Step Motion Control). A zero distance lifts in one stage.
    const double lift2 = p("normallayerliftheight2").value_or(0.);
    const double bottom_lift2 = p("bottomlayerliftheight2").value_or(0.);
    set_float(c, "lift_distance2", lift2);
    if (lift2 > 0.)
        set_float(c, "lift_speed2", speed(p("normallayerliftspeed2")));
    set_float(c, "bottom_lift_distance2", bottom_lift2);
    if (bottom_lift2 > 0.)
        set_float(c, "bottom_lift_speed2", speed(p("bottomlayerliftspeed2")));
    // The last part of the retract, near the film, at its own speed.
    const double retract2 = p("normallayerdropheight2").value_or(0.);
    set_float(c, "retract_distance2", retract2);
    if (retract2 > 0.)
        set_float(c, "retract_speed2", speed(p("normallayerdropspeed2")));

    // The waits: CHITUBOX either rests the plate at three points (wait mode 1) or keeps the light off for a
    // time that includes the moves (light-off delay). Our writers count the light-off delay as the waits plus
    // the moves, so the wait before exposure is what the moves leave of it.
    if (p("printwaitmode").value_or(0.) == 1.) {
        set_float(c, "wait_before_exposure", p("normalresttimeafterretract"));
        set_float(c, "wait_after_exposure", p("normalresttimebeforelift"));
        set_float(c, "wait_after_lift", p("normalresttimeafterlift"));
    } else if (std::optional<double> off = p("lightofftime")) {
        set_float(c, "wait_before_exposure", from_f32(std::max(0., *off - motion_time_s(c))));
        set_float(c, "wait_after_exposure", 0.);
        set_float(c, "wait_after_lift", 0.);
    }

    if (a("enable_scale_compensation").value_or(0.) == 1.)
        set_scale(c, a("compensation_x"), a("compensation_y"), a("compensation_z"));
    set_density(c, chitu_number(material, "resindensity"));

    // Turned on in CHITUBOX, with no place here.
    auto left_if = [&r](const char *key, std::optional<double> v, double idle) {
        if (v && *v != idle)
            r.not_imported.emplace_back(key);
    };
    left_if("transitionlayercount", p("transitionlayercount"), 0.);
    left_if("bottomlayerdropspeed", speed(p("bottomlayerdropspeed")), fval(c, "retract_speed", 0.));
    left_if("bottomlayerdropheight2", p("bottomlayerdropheight2"), 0.);
    left_if("edgeexposuremm", p("edgeexposuremm"), 0.);
    left_if("bottomedgeexposuremm", p("bottomedgeexposuremm"), 0.);
    left_if("normallightintensitypwm", a("normallightintensitypwm"), 255.);
    left_if("bottomlightintensitypwm", a("bottomlightintensitypwm"), 255.);
    left_if("bantialiasing", a("bantialiasing"), 0.);
    left_if("bimageblur", a("bimageblur"), 0.);
    if (p("printwaitmode").value_or(0.) == 1.) {
        left_if("bottomresttimeafterretract", p("bottomresttimeafterretract"), p("normalresttimeafterretract").value_or(0.));
        left_if("bottomresttimebeforelift", p("bottomresttimebeforelift"), p("normalresttimebeforelift").value_or(0.));
        left_if("bottomresttimeafterlift", p("bottomresttimeafterlift"), p("normalresttimeafterlift").value_or(0.));
    }
    return r;
}

// --- Lychee ------------------------------------------------------------------------------------------

// The Lychee key and file layout follow breadslicer (github.com/breadslicer-app/breadslicer),
// libs/print-profiles/src/import/lychee.rs, Copyright 2026 SynrgStudio, Apache-2.0.
// Each byte of a Lychee export is raised by the byte of this key, repeating along the file.
constexpr char LYCHEE_KEY[] = "a8ee1146-8d03-4b69-8a67-59009a3f9ee7";
constexpr size_t LYCHEE_KEY_LEN = sizeof(LYCHEE_KEY) - 1;

std::string lychee_shift(const std::string &bytes, int sign)
{
    std::string out(bytes.size(), '\0');
    for (size_t i = 0; i < bytes.size(); ++i)
        out[i] = char((unsigned char)(bytes[i]) + sign * (unsigned char)(LYCHEE_KEY[i % LYCHEE_KEY_LEN]));
    return out;
}

// nlohmann reads MessagePack recursively, one call per nested array or map, without a limit, so a crafted
// file could overflow the stack. This walks the file first and stops past a depth no Lychee export reaches.
class MsgpackDepthCheck : public nlohmann::json_sax<json>
{
public:
    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, const string_t &) override { return true; }
    bool string(string_t &) override { return true; }
    bool binary(binary_t &) override { return true; }
    bool start_object(std::size_t) override { return ++m_depth <= max_depth; }
    bool key(string_t &) override { return true; }
    bool end_object() override { --m_depth; return true; }
    bool start_array(std::size_t) override { return ++m_depth <= max_depth; }
    bool end_array() override { --m_depth; return true; }
    bool parse_error(std::size_t, const std::string &, const nlohmann::detail::exception &) override { return false; }

private:
    static constexpr size_t max_depth = 64;
    size_t                  m_depth   = 0;
};

// A number in this app's units: s, mm, mm/min. Lychee stores {value, unit}; a bare number is taken as
// already in these units, and a unit not listed here as unreadable, never guessed.
std::optional<double> lychee_number(const json &resin, const char *key)
{
    auto it = resin.find(key);
    if (it == resin.end())
        return std::nullopt;
    if (it->is_number())
        return from_f32(it->get<double>());
    if (!it->is_object() || !it->contains("value") || !(*it)["value"].is_number())
        return std::nullopt;
    const double v    = (*it)["value"].get<double>();
    const std::string unit = it->contains("unit") && (*it)["unit"].is_string() ? (*it)["unit"].get<std::string>() : std::string();
    if (unit.empty() || unit == "s" || unit == "mm" || unit == "mm/min")
        return from_f32(v);
    if (unit == "ms" || unit == "um" || unit == "\xC2\xB5m")
        return from_f32(v / 1000.);
    if (unit == "mm/s")
        return from_f32(v * 60.);
    return std::nullopt;
}

bool lychee_on(const json &resin, const char *key)
{
    auto it = resin.find(key);
    return it != resin.end() && it->is_boolean() && it->get<bool>();
}

std::string lychee_text(const json &obj, const char *key)
{
    auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

Resin lychee_resin(const json &resin, const std::string &printer)
{
    auto n = [&resin](const char *key) { return lychee_number(resin, key); };
    Resin r;
    r.source  = Source::Lychee;
    r.name    = lychee_text(resin, "name");
    const std::string brand = lychee_text(resin, "brand");
    if (!brand.empty() && r.name.rfind(brand, 0) != 0)
        r.name = brand + " " + r.name;
    r.printer      = printer;
    r.layer_height = n("normalLayerHeight").value_or(0.);

    DynamicPrintConfig &c = r.config;
    set_float(c, "exposure_time", n("normalLayerExposureTime"));
    set_float(c, "initial_exposure_time", n("burnLayerExposureTime"));
    set_int(c, "bottom_layer_count", n("burnLayerNumber"));
    set_float(c, "lift_distance", n("normalLayerZLiftDistance"));
    set_float(c, "lift_speed", speed(n("normalLayerLiftSpeed")));
    set_float(c, "bottom_lift_distance", n("burnLayerZLiftDistance"));
    set_float(c, "bottom_lift_speed", speed(n("burnLayerLiftSpeed")));

    std::optional<double> retract = speed(n("normalLayerBottomSpeed"));
    set_float(c, "lift_distance2", 0.);
    set_float(c, "bottom_lift_distance2", 0.);
    set_float(c, "retract_distance2", 0.);
    if (lychee_on(resin, "isTSMCOn")) {
        // Two Step Motion Control: the second distance is added to the first. The retract comes down the
        // second stage's distance, then the first stage's near the film: the slower of the two retract
        // speeds is the one near the film, whichever field Lychee keeps it in.
        const double lift2 = n("normalLayerZLiftDistanceTSMC").value_or(0.);
        const double bottom_lift2 = n("burnLayerZLiftDistanceTSMC").value_or(0.);
        if (lift2 > 0.) {
            set_float(c, "lift_distance2", lift2);
            set_float(c, "lift_speed2", speed(n("normalLayerLiftSpeedTSMC")));
            std::optional<double> retract_tsmc = speed(n("normalLayerBottomSpeedTSMC"));
            if (retract && retract_tsmc) {
                set_float(c, "retract_distance2", n("normalLayerZLiftDistance"));
                set_float(c, "retract_speed2", std::min(*retract, *retract_tsmc));
                retract = std::max(*retract, *retract_tsmc);
            }
        }
        if (bottom_lift2 > 0.) {
            set_float(c, "bottom_lift_distance2", bottom_lift2);
            set_float(c, "bottom_lift_speed2", speed(n("burnLayerLiftSpeedTSMC")));
        }
    }
    set_float(c, "retract_speed", retract);

    if (lychee_on(resin, "waitingModeIsLightOffDelay")) {
        // One pause with the light off before each layer.
        set_float(c, "wait_before_exposure", n("normalLayerLightOffDelay"));
        set_float(c, "wait_after_exposure", 0.);
        set_float(c, "wait_after_lift", 0.);
    } else {
        set_float(c, "wait_before_exposure", n("normalLayerWaitBeforePrint"));
        set_float(c, "wait_after_exposure", n("normalLayerWaitAfterPrint"));
        set_float(c, "wait_after_lift", n("normalLayerWaitAfterLift"));
    }
    set_scale(c, n("shrinkScaleX"), n("shrinkScaleY"), n("shrinkScaleZ"));

    for (const char *key : {"useTiltAbove", "useTiltBelow", "slowSection", "burnLayerDecreasing", "burnSupportsEnabled",
                            "supportCompensation"})
        if (lychee_on(resin, key))
            r.not_imported.emplace_back(key);
    for (const char *key : {"normalLayerCompensation", "burnLayerCompensation"})
        if (n(key).value_or(0.) != 0.)
            r.not_imported.emplace_back(key);
    for (const char *key : {"normalLayerPwm", "burnLayerPwm"})
        if (std::optional<double> pwm = n(key); pwm && *pwm != 100. && *pwm != 255.)
            r.not_imported.emplace_back(key);
    return r;
}

} // namespace

double motion_time_s(const DynamicPrintConfig &c)
{
    const double lift1   = fval(c, "lift_distance", 0.);
    const double lift2   = fval(c, "lift_distance2", 0.);
    const double retract2 = std::min(fval(c, "retract_distance2", 0.), lift1 + lift2);
    const double minutes = lift1 / std::max(fval(c, "lift_speed", 1.), 1.) +
                           (lift2 > 0. ? lift2 / std::max(fval(c, "lift_speed2", 1.), 1.) : 0.) +
                           (lift1 + lift2 - retract2) / std::max(fval(c, "retract_speed", 1.), 1.) +
                           (retract2 > 0. ? retract2 / std::max(fval(c, "retract_speed2", 1.), 1.) : 0.);
    return 60. * minutes;
}

Result read_chitubox_cfgx(const std::string &text)
{
    Result result;
    json doc = json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("printerinfo") || !doc["printerinfo"].is_object()) {
        result.error = Error::NotChitubox;
        return result;
    }
    std::string printer = chitu_text(doc["printerinfo"], "machinename");
    if (printer.empty())
        printer = chitu_text(doc["printerinfo"], "machinetype");
    if (doc.contains("material") && doc["material"].is_array())
        for (const json &material : doc["material"])
            if (material.is_object() && material.contains("slice") && material["slice"].is_array())
                for (const json &slice : material["slice"])
                    if (slice.is_object() && slice.contains("print")) {
                        Resin r = chitubox_resin(slice, printer);
                        if (!r.name.empty())
                            result.resins.emplace_back(std::move(r));
                    }
    if (result.resins.empty())
        result.error = Error::NoResins;
    return result;
}

Result read_lychee(const std::string &bytes)
{
    Result result;
    const std::string msgpack = lychee_shift(bytes, -1);
    MsgpackDepthCheck depth_check;
    if (!json::sax_parse(msgpack, &depth_check, json::input_format_t::msgpack, true)) {
        result.error = Error::NotLychee;
        return result;
    }
    json doc = json::from_msgpack(msgpack, true, false);
    if (doc.is_discarded() || !doc.is_array()) {
        result.error = Error::NotLychee;
        return result;
    }
    auto add = [&result](const json &resin, const std::string &printer) {
        if (resin.is_object() && resin.contains("normalLayerExposureTime")) {
            Resin r = lychee_resin(resin, printer);
            if (!r.name.empty())
                result.resins.emplace_back(std::move(r));
        }
    };
    for (const json &entry : doc) {
        if (!entry.is_object())
            continue;
        if (entry.contains("printer") && entry.contains("resins") && entry["resins"].is_array()) {
            // .lyp: a printer and its resins.
            const std::string printer = entry["printer"].is_object() ? lychee_text(entry["printer"], "name") : std::string();
            for (const json &resin : entry["resins"])
                add(resin, printer);
        } else {
            // .lyr: the resins alone.
            add(entry, std::string());
        }
    }
    if (result.resins.empty())
        result.error = Error::NoResins;
    return result;
}

Result read_file(const boost::filesystem::path &path)
{
    const std::string ext = boost::algorithm::to_lower_copy(path.extension().string());
    if (ext != ".cfgx" && ext != ".lyr" && ext != ".lyp")
        return Result{{}, Error::UnknownExtension};
    boost::nowide::ifstream in(path.string(), std::ios::binary);
    if (!in)
        return Result{{}, Error::CantOpen};
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return ext == ".cfgx" ? read_chitubox_cfgx(bytes) : read_lychee(bytes);
}

std::string lychee_obfuscate(const std::string &msgpack) { return lychee_shift(msgpack, +1); }

} // namespace ResinProfiles
} // namespace Slic3r
