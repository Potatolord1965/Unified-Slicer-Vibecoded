// The features that earlier builds shipped as Python plugins and are now built in: the Elegoo CC2
// LAN and Markforged Eiger status translation, and the Filament Tracker's bookkeeping.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Utils/ElegooCC2LanPrinterAgent.hpp"
#include "slic3r/Utils/ElegooCloud.hpp"
#include "slic3r/Utils/FilamentTracker.hpp"
#include "slic3r/Utils/MarkforgedEigerPrinterAgent.hpp"

using namespace Slic3r;
using nlohmann::json;
namespace FT = Slic3r::FilamentTracker;

TEST_CASE("Elegoo CC2 status maps to the Device tab states", "[ElegooCC2]")
{
    auto state = [](int st, int sub) { return ElegooCC2LanPrinterAgent::gcode_state({{"machine_status", {{"status", st}, {"sub_status", sub}}}}); };
    CHECK(state(1, 0) == "IDLE");
    CHECK(state(1, 2077) == "FINISH");
    CHECK(state(2, 0) == "RUNNING");
    CHECK(state(2, 2503) == "RUNNING"); // stopping still moves
    CHECK(state(2, 2504) == "FAILED");
    CHECK(state(2, 2501) == "PAUSE");
    CHECK(state(2, 1045) == "PREPARE");
    CHECK(state(14, 0) == "FAILED");
    CHECK(state(7, 0) == "PREPARE"); // unknown jobs never show as idle
    CHECK(ElegooCC2LanPrinterAgent::gcode_state(json::object()) == "PREPARE");

    const json status{{"machine_status", {{"status", 2}, {"sub_status", 0}, {"progress", 42}}},
                      {"print_status", {{"remaining_time_sec", 600}, {"current_layer", 3}, {"total_layer", 10}, {"filename", "cube.gcode"}}},
                      {"extruder", {{"temperature", 215.5}, {"target", 220}}},
                      {"heater_bed", {{"temperature", 60}, {"target", 60}}},
                      {"fans", {{"fan", {{"speed", 100}}}}},
                      {"toolhead", {{"homed_axes", "XYZ"}}},
                      {"led", {{"status", 1}}}};
    const json p = ElegooCC2LanPrinterAgent::status_payload(status)["print"];
    CHECK(p["gcode_state"] == "RUNNING");
    CHECK(p["mc_print_stage"] == 1);
    CHECK(p["mc_percent"] == 42);
    CHECK(p["mc_remaining_time"] == 10);
    CHECK(p["layer_num"] == 3);
    CHECK(p["total_layer_num"] == 10);
    CHECK(p["subtask_name"] == "cube.gcode");
    CHECK(p["nozzle_temper"].get<double>() == Catch::Approx(215.5));
    CHECK(p["fan_gear"] == 255);
    CHECK(p["home_flag"] == ((1 << 8) | 7));
    CHECK(p["lights_report"][0]["mode"] == "on");
}

TEST_CASE("Elegoo CC2 start request carries the chosen options", "[ElegooCC2]")
{
    ElegooCC2LanPrinterAgent::StartOptions options;
    json                                   p = ElegooCC2LanPrinterAgent::start_params("cube.gcode", options);
    CHECK(p["filename"] == "cube.gcode");
    CHECK(p["storage_media"] == "local");
    CHECK(p["config"]["print_layout"] == "A");
    CHECK(p["config"]["printer_check"] == false);
    CHECK(p["config"]["delay_video"] == false);

    options.timelapse = options.bed_leveling = true;
    options.plate_side = 'B';
    p = ElegooCC2LanPrinterAgent::start_params("cube.gcode", options);
    CHECK(p["config"]["print_layout"] == "B");
    CHECK(p["config"]["printer_check"] == true);
    CHECK(p["config"]["delay_video"] == true);
}

TEST_CASE("Elegoo cloud report gives the state and the running job's progress", "[ElegooCloud]")
{
    const auto report = [](const char* status, const char* progress) {
        return ElegooCloud::parse_report({{"machine_status",
                                           {{{"reportLinkKey", "status"}, {"reportValue", status}},
                                            {{"reportLinkKey", "sub_status"}, {"reportValue", "0"}},
                                            {{"reportLinkKey", "progress"}, {"reportValue", progress}}}}});
    };
    CHECK(report("2", "42").state == 2);
    CHECK(report("2", "42").progress == 42);
    CHECK(report("1", "100").state == 1);
    CHECK(report("1", "100").progress == -1); // left over from the last job
    CHECK(ElegooCloud::parse_report(json::object()).state == -1);
    CHECK(ElegooCloud::parse_report(json::object()).progress == -1);
}

TEST_CASE("Eiger device state maps to the Device tab states", "[Markforged]")
{
    CHECK(MarkforgedEigerPrinterAgent::gcode_state({{"state", "Ready"}}) == "IDLE");
    CHECK(MarkforgedEigerPrinterAgent::gcode_state({{"state", "Printing"}, {"active_job", {{"printing_state", "Heating"}}}}) == "PREPARE");
    CHECK(MarkforgedEigerPrinterAgent::gcode_state({{"state", "Printing"}}) == "RUNNING");
    CHECK(MarkforgedEigerPrinterAgent::gcode_state({{"state", "Print Paused"}}) == "PAUSE");
    CHECK(MarkforgedEigerPrinterAgent::gcode_state({{"state", "Fiber Jam"}}) == "FAILED");

    const json p = MarkforgedEigerPrinterAgent::status_payload(
        {{"state", "Printing"},
         {"loaded_primary_material", "Onyx"},
         {"active_job", {{"progress", 30}, {"estimated_seconds_remaining", 1200}, {"current_layer", 5}, {"layer_count", 50}, {"build", {{"title", "bracket"}}}}}})["print"];
    CHECK(p["mc_percent"] == 30);
    CHECK(p["mc_remaining_time"] == 20);
    CHECK(p["subtask_name"] == "bracket");
    CHECK(p["eiger"]["loaded_primary_material"] == "Onyx");
}

TEST_CASE("Filament Tracker reads usage, captures jobs and subtracts them", "[FilamentTracker]")
{
    namespace fs = boost::filesystem;
    const fs::path gcode = fs::temp_directory_path() / fs::unique_path("ft-%%%%%%.gcode");
    {
        boost::nowide::ofstream out(gcode.string());
        out << "; HEADER\nG1 X0\n"
            << "; filament used [mm] = 1000.00, 200.00\n"
            << "; filament used [g] = 30.00, 6.00\n"
            << "; filament_settings_id = \"Generic PLA\";\"Generic PETG\"\n"
            << "; filament_type = PLA;PETG\n"
            << "; filament_colour = #FF0000;#00FF00\n";
    }
    const json usage = FT::parse_gcode_usage(gcode.string());
    fs::remove(gcode);
    REQUIRE(usage["grams"].size() == 2);
    CHECK(usage["grams"][0].get<double>() == Catch::Approx(30.0));
    CHECK(usage["presets"][1] == "Generic PETG");
    CHECK(usage["types"][0] == "PLA");

    json db = {{"version", 1}, {"spools", json::array()}, {"slots", json::object()}, {"jobs", json::array()},
               {"options", {{"auto_deduct_on_upload", false}, {"low_stock_g", 50}}}};
    const std::string full  = FT::upsert_spool(db, {{"brand", "Acme"}, {"material", "PLA"}, {"preset", "Generic PLA"}, {"total_g", 1000}, {"remaining_g", 800}})["id"];
    const std::string empty = FT::upsert_spool(db, {{"name", "Nearly empty"}, {"preset", "Generic PLA"}, {"total_g", 1000}, {"remaining_g", 20}})["id"];
    CHECK(db["spools"][0]["name"] == "Acme PLA");

    json* job = FT::add_job(db, usage, "cube.gcode", "File", "abc");
    REQUIRE(job != nullptr);
    // The emptiest matching spool is used first.
    CHECK(db["slots"]["1"] == empty);
    CHECK(FT::add_job(db, usage, "cube.gcode", "OctoPrint", "abc") == nullptr); // same file, still pending

    const std::vector<FT::LowStock> low = FT::low_stock(db, *job);
    REQUIRE(low.size() == 1);
    CHECK(low[0].slot == 1);

    const std::string id   = (*job)["id"];
    FT::assign_slot(db, 1, full, "Generic PLA");
    CHECK(FT::complete_job(db, id, 0.5) == Catch::Approx(15.0));
    CHECK(db["spools"][0]["remaining_g"].get<double>() == Catch::Approx(785.0));
    CHECK(db["jobs"][0]["status"] == "failed");
    CHECK_THROWS(FT::complete_job(db, id, 1.0));
    FT::undo_job(db, id);
    CHECK(db["spools"][0]["remaining_g"].get<double>() == Catch::Approx(800.0));
    CHECK(db["jobs"][0]["status"] == "pending");

    FT::weigh_spool(db, full, 500);
    CHECK(db["spools"][0]["remaining_g"].get<double>() == Catch::Approx(500.0));
    CHECK(FT::stats(db)["spools"] == 2);
}

TEST_CASE("Filaments tab: duplicate, use up and delete spools", "[FilamentTracker]")
{
    json db = {{"version", 1}, {"spools", json::array()}, {"slots", json::object()}, {"jobs", json::array()},
               {"options", {{"auto_deduct_on_upload", false}, {"low_stock_g", 50}}}};
    // A spool saved by an earlier version (the plug-in's fields) still loads and edits.
    db["spools"].push_back({{"id", "old1"}, {"name", "Acme PLA Red"}, {"brand", "Acme"}, {"material", "PLA"}, {"color", "Red"},
                            {"hex", "#ff0000"}, {"total_g", 1000}, {"remaining_g", 420}, {"tare_g", 230}, {"archived", false}});
    db["slots"]["1"] = "old1";

    const json copy = FT::duplicate_spool(db, "old1");
    CHECK(copy["id"] != "old1");
    CHECK(copy["brand"] == "Acme");
    CHECK(copy["remaining_g"].get<double>() == Catch::Approx(1000.0)); // a new, full spool
    CHECK(db["spools"].size() == 2);

    // Editing with an empty name names it from brand, material and colour.
    FT::upsert_spool(db, {{"id", "old1"}, {"name", ""}, {"color", "Blue"}});
    CHECK(db["spools"][0]["name"] == "Acme PLA Blue");
    CHECK(db["spools"][0]["remaining_g"].get<double>() == Catch::Approx(420.0));

    FT::set_archived(db, "old1", true);
    CHECK(db["spools"][0]["archived"] == true);
    CHECK_FALSE(db["slots"].contains("1"));
    CHECK(FT::stats(db)["spools"] == 1);

    db["slots"]["2"] = copy["id"];
    FT::delete_spool(db, copy["id"]);
    CHECK(db["spools"].size() == 1);
    CHECK(db["slots"].empty());
    CHECK_THROWS(FT::duplicate_spool(db, "missing"));
}

TEST_CASE("Filaments tab: one spool linked to several presets", "[FilamentTracker]")
{
    json db = {{"version", 1}, {"spools", json::array()}, {"slots", json::object()}, {"jobs", json::array()},
               {"options", {{"auto_deduct_on_upload", false}, {"low_stock_g", 50}}}};
    // An earlier version's single "preset" reads as a one-entry list.
    const std::string id = FT::upsert_spool(db, {{"brand", "Elegoo"}, {"material", "PLA"}, {"preset", "Elegoo PLA @CC2"}})["id"];
    CHECK(db["spools"][0]["presets"] == json::array({"Elegoo PLA @CC2"}));

    FT::upsert_spool(db, {{"id", id}, {"presets", {"Elegoo PLA @CC2", " Generic PLA @X1C ", "Elegoo PLA @CC2", ""}}});
    CHECK(db["spools"][0]["presets"] == json::array({"Elegoo PLA @CC2", "Generic PLA @X1C"}));
    CHECK(db["spools"][0]["preset"] == "Elegoo PLA @CC2"); // kept for older versions

    // A project on the other printer finds the same spool.
    FT::auto_assign_slots(db, {"Generic PLA @X1C"});
    CHECK(db["slots"]["1"] == id);

    FT::link_preset(db, id, "Bambu PLA Basic @X1C");
    FT::link_preset(db, id, "Generic PLA @X1C"); // already linked
    CHECK(db["spools"][0]["presets"].size() == 3);

    FT::upsert_spool(db, {{"id", id}, {"presets", json::array()}});
    CHECK(db["spools"][0]["presets"].empty());
    CHECK(db["spools"][0]["preset"] == "");
}

TEST_CASE("Filament tab: slots follow the project's presets, Undo gives back what came off", "[FilamentTracker]")
{
    json db = {{"version", 1}, {"spools", json::array()}, {"slots", json::object()}, {"jobs", json::array()},
               {"options", {{"auto_deduct_on_upload", false}, {"low_stock_g", 50}}}};
    const std::string pla  = FT::upsert_spool(db, {{"material", "PLA"}, {"presets", json::array({"Generic PLA"})}, {"remaining_g", 20}})["id"];
    const std::string petg = FT::upsert_spool(db, {{"material", "PETG"}, {"presets", json::array({"Generic PETG"})}, {"remaining_g", 900}})["id"];

    FT::auto_assign_slots(db, {"Generic PLA"});
    CHECK(db["slots"]["1"] == pla);
    // Slot 1 switched to PETG: the PLA spool no longer fits, the PETG one does.
    FT::auto_assign_slots(db, {"Generic PETG"});
    CHECK(db["slots"]["1"] == petg);

    // "No spool" holds for the same preset and is dropped when the preset changes.
    FT::assign_slot(db, 1, "", "Generic PETG");
    FT::auto_assign_slots(db, {"Generic PETG"});
    CHECK(db["slots"]["1"] == "");
    FT::auto_assign_slots(db, {"Generic PLA"});
    CHECK(db["slots"]["1"] == pla);

    // A print takes 30 g from a spool with 20 g: Undo gives back 20 g, not 30 g.
    const json usage = {{"grams", json::array({30.0})}, {"mm", json::array({0.0})}, {"presets", json::array({"Generic PLA"})}, {"types", json::array({"PLA"})}, {"colours", json::array({"#FF0000"})}};
    json*      job   = FT::add_job(db, usage, "a.gcode", "File", "m1");
    REQUIRE(job != nullptr);
    CHECK((*job)["spools"][0] == pla);
    const std::string id = (*job)["id"];
    // Changing the project afterwards doesn't move a captured print to another spool.
    FT::auto_assign_slots(db, {"Generic PETG"});
    CHECK(FT::complete_job(db, id, 1.0) == Catch::Approx(20.0));
    FT::undo_job(db, id);
    CHECK(db["spools"][0]["remaining_g"].get<double>() == Catch::Approx(20.0));
    CHECK(db["spools"][1]["remaining_g"].get<double>() == Catch::Approx(900.0));
}
