#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <ios>
#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/ResinProfileImport.hpp"

using namespace Slic3r;
using namespace Slic3r::ResinProfiles;
using json = nlohmann::json;
using Catch::Approx;

namespace {

double get(const Resin &r, const char *key)
{
    REQUIRE(r.config.has(key));
    return r.config.option(key)->getFloat();
}

bool lists(const Resin &r, const std::string &key)
{
    return std::find(r.not_imported.begin(), r.not_imported.end(), key) != r.not_imported.end();
}

json cv(const json &v) { return json{{"currentvalue", v}}; }

// The layout of a CHITUBOX 2 .cfgx export, trimmed: the values are single precision floats as CHITUBOX
// writes them.
json chitubox_doc()
{
    json print = {{"visible", true},
                  {"layerheight", cv(0.05000000074505806)},
                  {"bottomlayercount", cv(5)},
                  {"normalexposuretime", cv(2.8499999046325684)},
                  {"bottomlayerexposuretime", cv(30.0)},
                  {"transitionlayercount", cv(30)},
                  {"printwaitmode", cv(1)},
                  {"normalresttimebeforelift", cv(0.5)},
                  {"bottomresttimebeforelift", cv(0.5)},
                  {"normalresttimeafterretract", cv(1.5)},
                  {"bottomresttimeafterretract", cv(1.5)},
                  {"normalresttimeafterlift", cv(0.0)},
                  {"bottomresttimeafterlift", cv(0.0)},
                  {"lightofftime", cv(0.5)},
                  {"bottomlightofftime", cv(0.0)},
                  {"bottomlayerliftheight", cv(3.0)},
                  {"normallayerliftheight", cv(5.0)},
                  {"bottomlayerliftheight2", cv(0.0)},
                  {"normallayerliftheight2", cv(0.0)},
                  {"bottomlayerliftspeed", cv(120.0)},
                  {"normallayerliftspeed", cv(120.0)},
                  {"bottomlayerliftspeed2", cv(0.0)},
                  {"normallayerliftspeed2", cv(0.0)},
                  {"bottomlayerdropspeed", cv(180.0)},
                  {"normallayerdropspeed", cv(180.0)},
                  {"bottomlayerdropspeed2", cv(0.0)},
                  {"normallayerdropspeed2", cv(0.0)},
                  {"normallayerdropheight2", cv(0.0)},
                  {"bottomlayerdropheight2", cv(0.0)},
                  {"edgeexposuremm", cv(0.0)},
                  {"bottomedgeexposuremm", cv(0.0)}};
    json advanced = {{"bottomlightintensitypwm", cv(255)}, {"normallightintensitypwm", cv(255)},
                     {"bantialiasing", cv(false)},          {"bimageblur", cv(false)},
                     {"enable_scale_compensation", cv(false)}, {"compensation_x", cv(100.0)},
                     {"compensation_y", cv(100.0)},         {"compensation_z", cv(100.0)}};
    json resin = {{"resintype", cv("ABS-Like")}, {"resindensity", cv(1.100000023841858)}, {"resincost", cv(32.0)}};
    json slice = {{"name", "ABS-Like 3.0"}, {"resin", resin}, {"print", print}, {"advanced", advanced}};
    return {{"version", ""},
            {"printerinfo", {{"vendor", "AnyCubic"}, {"machinename", cv("AnyCubic Photon Mono X2")},
                             {"resolutionx", cv(4096)}, {"resolutiony", cv(2560)}}},
            {"current_material", 0},
            {"material", json::array({{{"name", "Default"}, {"slice", json::array({slice})}}})}};
}

json &chitu_print(json &doc) { return doc["material"][0]["slice"][0]["print"]; }

std::string lychee_file(const json &value)
{
    const std::vector<std::uint8_t> packed = json::to_msgpack(value);
    return lychee_obfuscate(std::string(packed.begin(), packed.end()));
}

json lychee_resin()
{
    return {{"name", "Tough Grey"},
            {"brand", "Siraya"},
            {"normalLayerHeight", {{"value", 50}, {"unit", "um"}}},
            {"normalLayerExposureTime", {{"value", 2500}, {"unit", "ms"}}},
            {"burnLayerExposureTime", {{"value", 35}, {"unit", "s"}}},
            {"burnLayerNumber", 4},
            {"normalLayerZLiftDistance", {{"value", 6}, {"unit", "mm"}}},
            {"normalLayerLiftSpeed", {{"value", 1}, {"unit", "mm/s"}}},
            {"normalLayerBottomSpeed", {{"value", 150}, {"unit", "mm/min"}}},
            {"burnLayerZLiftDistance", {{"value", 7}, {"unit", "mm"}}},
            {"burnLayerLiftSpeed", {{"value", 40}, {"unit", "mm/min"}}},
            {"waitingModeIsLightOffDelay", false},
            {"normalLayerWaitBeforePrint", {{"value", 2}, {"unit", "s"}}},
            {"normalLayerWaitAfterPrint", {{"value", 500}, {"unit", "ms"}}},
            {"normalLayerWaitAfterLift", {{"value", 0}, {"unit", "s"}}},
            {"isTSMCOn", false},
            {"shrinkScaleX", 100},
            {"shrinkScaleY", 100},
            {"shrinkScaleZ", 100}};
}

} // namespace

TEST_CASE("A CHITUBOX .cfgx resin becomes resin settings", "[ResinProfileImport]")
{
    const Result result = read_chitubox_cfgx(chitubox_doc().dump(4));
    REQUIRE(result.error == Error::None);
    REQUIRE(result.resins.size() == 1);
    const Resin &r = result.resins.front();
    CHECK(r.source == Source::Chitubox);
    CHECK(r.name == "ABS-Like 3.0");
    CHECK(r.printer == "AnyCubic Photon Mono X2");
    CHECK(r.layer_height == 0.05);
    CHECK(get(r, "exposure_time") == 2.85);
    CHECK(get(r, "initial_exposure_time") == 30.);
    CHECK(r.config.opt_int("bottom_layer_count") == 5);
    CHECK(get(r, "lift_distance") == 5.);
    CHECK(get(r, "lift_speed") == 120.);
    CHECK(get(r, "bottom_lift_distance") == 3.);
    CHECK(get(r, "bottom_lift_speed") == 120.);
    CHECK(get(r, "retract_speed") == 180.);
    CHECK(get(r, "lift_distance2") == 0.);
    CHECK(get(r, "bottom_lift_distance2") == 0.);
    CHECK(get(r, "retract_distance2") == 0.);
    // Wait mode 1: the three rest times.
    CHECK(get(r, "wait_before_exposure") == 1.5);
    CHECK(get(r, "wait_after_exposure") == 0.5);
    CHECK(get(r, "wait_after_lift") == 0.);
    CHECK(get(r, "material_density") == 1.1);
    CHECK_FALSE(r.config.has("material_correction_x"));
    // Turned on in CHITUBOX, no place here.
    CHECK(lists(r, "transitionlayercount"));
    CHECK_FALSE(lists(r, "normallightintensitypwm"));
    CHECK_FALSE(lists(r, "bottomresttimeafterretract"));
}

TEST_CASE("CHITUBOX's light-off delay leaves out the time the plate moves", "[ResinProfileImport]")
{
    json doc = chitubox_doc();
    json &p  = chitu_print(doc);
    p["printwaitmode"]        = cv(0);
    p["lightofftime"]         = cv(10.0);
    p["normallayerliftheight"] = cv(5.0);
    p["normallayerliftspeed"] = cv(60.0);  // 5 s up
    p["normallayerdropspeed"] = cv(150.0); // 2 s down
    const Result result = read_chitubox_cfgx(doc.dump());
    REQUIRE(result.resins.size() == 1);
    const Resin &r = result.resins.front();
    CHECK(motion_time_s(r.config) == Approx(7.));
    CHECK(get(r, "wait_before_exposure") == Approx(3.));
    CHECK(get(r, "wait_after_exposure") == 0.);
    CHECK(get(r, "wait_after_lift") == 0.);

    // A delay shorter than the moves waits nothing.
    p["lightofftime"] = cv(4.0);
    CHECK(get(read_chitubox_cfgx(doc.dump()).resins.front(), "wait_before_exposure") == 0.);
}

TEST_CASE("CHITUBOX two-stage motion, scale and unused speeds", "[ResinProfileImport]")
{
    json doc = chitubox_doc();
    json &p  = chitu_print(doc);
    p["normallayerliftheight"]  = cv(2.0);
    p["normallayerliftspeed"]   = cv(40.0);
    p["normallayerliftheight2"] = cv(4.0);
    p["normallayerliftspeed2"]  = cv(180.0);
    p["normallayerdropspeed"]   = cv(180.0);
    p["normallayerdropheight2"] = cv(2.0);
    p["normallayerdropspeed2"]  = cv(40.0);
    p["bottomlayerliftheight2"] = cv(3.0);
    p["bottomlayerliftspeed2"]  = cv(0.0010000000474974513); // CHITUBOX's "not used"
    p["bottomlayerdropspeed"]   = cv(0.0010000000474974513);
    json &a = doc["material"][0]["slice"][0]["advanced"];
    a["enable_scale_compensation"] = cv(true);
    a["compensation_x"]            = cv(101.0);
    a["compensation_y"]            = cv(101.0);
    a["compensation_z"]            = cv(100.5);
    a["normallightintensitypwm"]   = cv(200);
    const Resin r = read_chitubox_cfgx(doc.dump()).resins.front();
    CHECK(get(r, "lift_distance") == 2.);
    CHECK(get(r, "lift_speed") == 40.);
    CHECK(get(r, "lift_distance2") == 4.);
    CHECK(get(r, "lift_speed2") == 180.);
    CHECK(get(r, "retract_speed") == 180.);
    CHECK(get(r, "retract_distance2") == 2.);
    CHECK(get(r, "retract_speed2") == 40.);
    CHECK(get(r, "bottom_lift_distance2") == 3.);
    // The unused speed keeps the profile's own.
    CHECK_FALSE(r.config.has("bottom_lift_speed2"));
    CHECK_FALSE(lists(r, "bottomlayerdropspeed"));
    CHECK(get(r, "material_correction_x") == 1.01);
    CHECK(get(r, "material_correction_z") == 1.005);
    CHECK(lists(r, "normallightintensitypwm"));
}

TEST_CASE("Files that aren't CHITUBOX exports are refused", "[ResinProfileImport]")
{
    CHECK(read_chitubox_cfgx("not json").error == Error::NotChitubox);
    CHECK(read_chitubox_cfgx(R"({"material":[]})").error == Error::NotChitubox);
    json doc        = chitubox_doc();
    doc["material"] = json::array();
    CHECK(read_chitubox_cfgx(doc.dump()).error == Error::NoResins);
}

TEST_CASE("A Lychee resin export becomes resin settings, units converted", "[ResinProfileImport]")
{
    const Result result = read_lychee(lychee_file(json::array({lychee_resin()})));
    REQUIRE(result.error == Error::None);
    REQUIRE(result.resins.size() == 1);
    const Resin &r = result.resins.front();
    CHECK(r.source == Source::Lychee);
    CHECK(r.name == "Siraya Tough Grey");
    CHECK(r.printer.empty());
    CHECK(r.layer_height == 0.05);
    CHECK(get(r, "exposure_time") == 2.5);
    CHECK(get(r, "initial_exposure_time") == 35.);
    CHECK(r.config.opt_int("bottom_layer_count") == 4);
    CHECK(get(r, "lift_distance") == 6.);
    CHECK(get(r, "lift_speed") == 60.); // 1 mm/s
    CHECK(get(r, "retract_speed") == 150.);
    CHECK(get(r, "bottom_lift_distance") == 7.);
    CHECK(get(r, "bottom_lift_speed") == 40.);
    CHECK(get(r, "wait_before_exposure") == 2.);
    CHECK(get(r, "wait_after_exposure") == 0.5);
    CHECK(get(r, "wait_after_lift") == 0.);
    CHECK(get(r, "lift_distance2") == 0.);
    CHECK(get(r, "material_correction_x") == 1.);
    CHECK(r.not_imported.empty());
}

TEST_CASE("Lychee two-stage motion and printer exports", "[ResinProfileImport]")
{
    json resin                          = lychee_resin();
    resin["isTSMCOn"]                   = true;
    resin["normalLayerZLiftDistanceTSMC"] = {{"value", 4}, {"unit", "mm"}};
    resin["normalLayerLiftSpeedTSMC"]   = {{"value", 180}, {"unit", "mm/min"}};
    resin["normalLayerBottomSpeedTSMC"] = {{"value", 40}, {"unit", "mm/min"}};
    resin["useTiltAbove"]               = true;
    resin["normalLayerExposureTime"]    = {{"value", 2}, {"unit", "furlongs"}}; // never guessed
    const json lyp = json::array({{{"printer", {{"name", "ELEGOO Saturn 4"}}}, {"resins", json::array({resin})}}});
    const Result result = read_lychee(lychee_file(lyp));
    REQUIRE(result.resins.size() == 1);
    const Resin &r = result.resins.front();
    CHECK(r.printer == "ELEGOO Saturn 4");
    CHECK(get(r, "lift_distance2") == 4.);
    CHECK(get(r, "lift_speed2") == 180.);
    // The slower retract speed comes down the first stage's distance, near the film.
    CHECK(get(r, "retract_speed") == 150.);
    CHECK(get(r, "retract_distance2") == 6.);
    CHECK(get(r, "retract_speed2") == 40.);
    CHECK_FALSE(r.config.has("exposure_time"));
    CHECK(lists(r, "useTiltAbove"));
}

TEST_CASE("Files that aren't Lychee exports are refused", "[ResinProfileImport]")
{
    CHECK(read_lychee("").error == Error::NotLychee);
    CHECK(read_lychee(std::string(64, 'x')).error == Error::NotLychee);
    // The export of plain MessagePack, without Lychee's key.
    const std::vector<std::uint8_t> plain = json::to_msgpack(json::array({lychee_resin()}));
    CHECK(read_lychee(std::string(plain.begin(), plain.end())).error != Error::None);
    CHECK(read_lychee(lychee_file(json::array({json{{"name", "x"}}}))).error == Error::NoResins);
    // Arrays nested deeper than the stack holds (0x91: an array of one), ending in nil.
    std::string nested(1000000, char(0x91));
    nested += char(0xC0);
    CHECK(read_lychee(lychee_obfuscate(nested)).error == Error::NotLychee);
}

TEST_CASE("Resin profile files are read by their extension", "[ResinProfileImport]")
{
    namespace fs = boost::filesystem;
    const fs::path dir = fs::temp_directory_path() / fs::unique_path("resin-import-%%%%-%%%%");
    fs::create_directories(dir);
    {
        boost::nowide::ofstream(( dir / "a.CFGX").string(), std::ios::binary) << chitubox_doc().dump();
        boost::nowide::ofstream((dir / "b.lyr").string(), std::ios::binary) << lychee_file(json::array({lychee_resin()}));
        boost::nowide::ofstream((dir / "c.txt").string(), std::ios::binary) << "x";
    }
    CHECK(read_file(dir / "a.CFGX").resins.size() == 1);
    CHECK(read_file(dir / "b.lyr").resins.size() == 1);
    CHECK(read_file(dir / "c.txt").error == Error::UnknownExtension);
    CHECK(read_file(dir / "missing.lyp").error == Error::CantOpen);
    boost::system::error_code ec;
    fs::remove_all(dir, ec);
}
