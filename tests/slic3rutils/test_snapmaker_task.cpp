#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "slic3r/Utils/SnapmakerTask.hpp"

namespace SMT = Slic3r::SnapmakerTask;
using nlohmann::json;

namespace {

json u1_status(const std::string& state = "standby")
{
    return json{{"status",
                 {{"webhooks", {{"state", "ready"}}},
                  {"print_stats", {{"state", state}}},
                  {"print_task_config",
                   {{"filament_exist", {true, true, false, true}},
                    {"filament_type", {"PLA", "PETG", "", "PLA"}},
                    {"filament_sub_type", {"SNAPSPEED", "CF", "", "Basic"}},
                    {"filament_color_rgba", {"FF0000FF", "00ff00ff", "FFFFFFFF", "0000FFFF"}},
                    {"filament_vendor", {"Snapmaker", "Generic", "NONE", "Polymaker"}},
                    {"extruder_map_table", {0, 1, 2, 3}},
                    {"extruders_used", {true, false, false, false}},
                    {"auto_bed_leveling", true},
                    {"flow_calibrate", false},
                    {"time_lapse_camera", true}}}}}};
}

} // namespace

TEST_CASE("U1 heads are read from print_task_config", "[SnapmakerTask]")
{
    SMT::Status s;
    REQUIRE(SMT::parse_status(u1_status(), s));
    CHECK(s.idle());
    REQUIRE(s.heads.size() == 4);
    CHECK(s.heads[0].type == "PLA HIGH SPEED");
    CHECK(s.heads[1].type == "PETG-CF");
    CHECK(s.heads[1].color == "#00FF00");
    CHECK_FALSE(s.heads[2].loaded);
    CHECK(s.heads[3].type == "PLA"); // a brand sub type says nothing about the material
    CHECK(s.heads[3].vendor == "Polymaker");

    SMT::Status busy;
    REQUIRE(SMT::parse_status(u1_status("printing"), busy));
    CHECK_FALSE(busy.idle());
    CHECK_FALSE(SMT::parse_status(json{{"status", {{"webhooks", {{"state", "ready"}}}}}}, busy));
}

TEST_CASE("Filament types combine and split like the U1 reports them", "[SnapmakerTask]")
{
    CHECK(SMT::combine_type("pla", "cf") == "PLA-CF");
    CHECK(SMT::combine_type("PLA", "MATTE") == "PLA MATTE");
    CHECK(SMT::combine_type("", "") == "PLA");
    std::string type, sub;
    SMT::split_type("PETG-CF", type, sub);
    CHECK((type == "PETG" && sub == "CF"));
    SMT::split_type("PLA High Speed", type, sub);
    CHECK((type == "PLA" && sub == "SNAPSPEED"));
    SMT::split_type("TPU", type, sub);
    CHECK((type == "TPU" && sub.empty()));
    CHECK(SMT::same_material("PLA Matte", "pla+"));
    CHECK(SMT::same_material("PA12-CF", "PA6"));
    CHECK_FALSE(SMT::same_material("PLA", "PETG"));
    CHECK_FALSE(SMT::same_material("", ""));
}

TEST_CASE("Unmapped filaments fall back to the head of the same number", "[SnapmakerTask]")
{
    const std::map<int, int> expected{{0, 0}, {1, 2}};
    CHECK(SMT::complete_mapping({{1, 2}}, {0, 1, 5}) == expected);
}

TEST_CASE("U1 print setup script and readback", "[SnapmakerTask]")
{
    SMT::Settings s;
    s.mapping                = {{0, 3}, {1, 1}};
    s.prefs.flow_calibration = true;
    s.prefs.timelapse        = false;
    CHECK(SMT::settings_script(s) == "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=0 MAP_EXTRUDER=3\n"
                                     "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=1 MAP_EXTRUDER=1\n"
                                     "SET_PRINT_USED_EXTRUDERS EXTRUDERS=1,3\n"
                                     "SET_PRINT_PREFERENCES BED_LEVEL=1 FLOW_CALIBRATE=1 TIME_LAPSE_CAMERA=0");
    json task = {{"auto_bed_leveling", true},
                 {"flow_calibrate", true},
                 {"time_lapse_camera", false},
                 {"extruder_map_table", {3, 1, 2, 3}},
                 {"extruders_used", {false, true, false, true}}};
    CHECK(SMT::verify(task, s));
    task["extruders_used"][0] = true;
    CHECK_FALSE(SMT::verify(task, s));

    SMT::Settings prefs_only;
    CHECK(SMT::settings_script(prefs_only) == "SET_PRINT_PREFERENCES BED_LEVEL=1 FLOW_CALIBRATE=0 TIME_LAPSE_CAMERA=1");
}

TEST_CASE("U1 print setup is applied only to an idle printer and confirmed", "[SnapmakerTask]")
{
    json                     printer = u1_status();
    std::vector<std::string> sent;
    SMT::Transport           t;
    t.query = [&](json& result, std::string&) {
        result = printer;
        return true;
    };
    t.run = [&](const std::string& script, std::string&) {
        sent.push_back(script);
        json& task                 = printer["status"]["print_task_config"];
        task["extruder_map_table"] = {2, 1, 2, 3};
        task["extruders_used"]     = {false, false, true, false};
        return true;
    };
    SMT::Settings s;
    s.mapping = {{0, 2}};
    SMT::Status status;
    std::string detail;
    CHECK(SMT::apply(t, s, status, detail) == SMT::Result::Ok);
    CHECK(sent.size() == 1);
    CHECK(status.heads.size() == 4);

    // The printer ignores the batch: not confirmed.
    printer = u1_status();
    t.run   = [&](const std::string&, std::string&) { return true; };
    CHECK(SMT::apply(t, s, status, detail) == SMT::Result::NotConfirmed);

    printer = u1_status("printing");
    CHECK(SMT::apply(t, s, status, detail) == SMT::Result::Busy);

    printer = u1_status();
    t.run   = [&](const std::string&, std::string& error) {
        error = "Unknown command";
        return false;
    };
    CHECK(SMT::apply(t, s, status, detail) == SMT::Result::Rejected);
    CHECK(detail == "Unknown command");
}

TEST_CASE("U1 print setup travels in the job's extended info", "[SnapmakerTask]")
{
    SMT::Settings s;
    s.mapping         = {{0, 3}, {12, 1}};
    s.prefs.leveling  = false;
    s.prefs.timelapse = false;
    std::map<std::string, std::string> info{{"sm_sn", "X"}};
    SMT::to_extended_info(s, info);
    SMT::Settings back;
    REQUIRE(SMT::from_extended_info(info, back));
    CHECK(back.mapping == s.mapping);
    CHECK_FALSE(back.prefs.leveling);
    CHECK_FALSE(back.prefs.timelapse);
    CHECK_FALSE(SMT::from_extended_info({{"sm_sn", "X"}}, back));
}

TEST_CASE("U1 G-code edits touch only the start preferences and colour lists", "[SnapmakerTask]")
{
    std::string g = "SET_PRINT_AUTO_BED_LEVELING ENABLE=1\r\nSET_TIME_LAPSE_CAMERA ENABLE=1\r\nPRINT_START\r\n;LAYER_CHANGE\r\n"
                    "SET_TIME_LAPSE_CAMERA ENABLE=1\r\n; filament_colour = #111111;#222222;\"#333333\"\n; extruder_colour = #AAAAAA;#BBBBBBFF\n";
    SMT::Preferences p;
    p.timelapse = false;
    CHECK(SMT::apply_startup_preferences(g, p) == 1);
    CHECK(g.find("SET_TIME_LAPSE_CAMERA ENABLE=0\r\nPRINT_START") != std::string::npos);
    CHECK(g.find(";LAYER_CHANGE\r\nSET_TIME_LAPSE_CAMERA ENABLE=1") != std::string::npos);

    SMT::Status s;
    REQUIRE(SMT::parse_status(u1_status(), s));
    CHECK(SMT::recolor_gcode(g, {{0, 3}, {1, 1}}, s.heads) == 4);
    CHECK(g.find("; filament_colour = #0000FF;#00FF00;\"#333333\"\n") != std::string::npos);
    CHECK(g.find("; extruder_colour = #0000FF;#00FF00FF\n") != std::string::npos);
    // An empty head gives no colour.
    CHECK(SMT::recolor_gcode(g, {{2, 2}}, s.heads) == 0);
}

TEST_CASE("U1 upload names carry a timestamp", "[SnapmakerTask]")
{
    const std::string a = SMT::timestamped_name("part.gcode", 0);
    CHECK(a.rfind("part_", 0) == 0);
    CHECK(a.size() == std::string("part_YYYYMMDD-HHMMSS.gcode").size());
    CHECK(a.substr(a.size() - 6) == ".gcode");
    const std::string b = SMT::timestamped_name("a.b.gcode.3mf", 0);
    CHECK(b.substr(b.size() - 10) == ".gcode.3mf");
}

TEST_CASE("Device panel filament commands become U1 macros", "[SnapmakerTask]")
{
    json edit = {{"command", "ams_filament_setting"}, {"ams_id", 0}, {"slot_id", 2}, {"tray_color", "FF8800FF"}, {"tray_type", "PETG-CF"}};
    CHECK(SMT::filament_command(edit, "Polymaker \"x\"") ==
          "SET_PRINT_FILAMENT_CONFIG CONFIG_EXTRUDER=2 VENDOR=\"Polymaker x\" FILAMENT_TYPE=\"PETG\" FILAMENT_SUBTYPE=\"CF\" "
          "FILAMENT_COLOR_RGBA=FF8800FF");
    edit["tray_type"] = "";
    CHECK(SMT::filament_command(edit, "") == "SET_PRINT_FILAMENT_CONFIG CONFIG_EXTRUDER=2 FILAMENT_COLOR_RGBA=FF8800FF");
    edit["slot_id"] = 7;
    CHECK(SMT::filament_command(edit, "").empty());

    json load = {{"command", "ams_change_filament"}, {"ams_id", 0}, {"slot_id", 1}};
    CHECK(SMT::filament_command(load, "") == "AUTO_FEEDING EXTRUDER=1 LOAD=1");
    load["slot_id"] = 255; // unload: names no head
    CHECK(SMT::filament_command(load, "").empty());
    CHECK(SMT::filament_command(json{{"command", "pause"}}, "").empty());
}
