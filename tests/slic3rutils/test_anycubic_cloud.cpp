#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Utils/AnycubicCloud.hpp"

namespace AC = Slic3r::Anycubic;
namespace fs = boost::filesystem;
using nlohmann::json;

TEST_CASE("Anycubic Cloud calls are signed as the website signs them", "[Anycubic]")
{
    // md5(app id + timestamp + version + secret + nonce + app id), worked out independently.
    const auto headers = AC::auth_headers(AC::AuthMode::Web, 1700000000000LL, "nonce-1");
    CHECK(headers.at("Xx-Signature") == "d45848af1da85ecb720be959b0b973c1");
    CHECK(headers.at("Xx-Timestamp") == "1700000000000");
    CHECK(headers.at("Xx-Nonce") == "nonce-1");
    CHECK(headers.at("Xx-Version") == "1.0.0");
    CHECK(headers.at("Xx-Device-Type") == "web");

    const auto slicer = AC::auth_headers(AC::AuthMode::Slicer, 1700000000000LL, "nonce-1");
    CHECK(slicer.at("Xx-Version") == "V3.0.0");
    CHECK(slicer.at("Xx-Device-Type") == "pcf");
    CHECK(slicer.at("Xx-Signature") != headers.at("Xx-Signature"));
}

TEST_CASE("Anycubic Cloud printer list is parsed", "[Anycubic]")
{
    const std::string body = R"({"code":1,"msg":"ok","data":[
        {"id":12345,"name":"Shop M7","model":"Anycubic Photon Mono M7 Pro","type":"LCD","machine_type":107,
         "device_status":1,"is_printing":2,"reason":"printing"},
        {"id":"678","name":"","model":"Kobra 3","type":"FDM","machine_type":20,"device_status":2,"is_printing":1},
        {"name":"no id"}]})";
    std::vector<AC::Printer> printers;
    REQUIRE(AC::parse_printers(body, printers));
    REQUIRE(printers.size() == 2);
    CHECK(printers[0].id == "12345");
    CHECK(printers[0].name == "Shop M7");
    CHECK(printers[0].resin());
    CHECK(printers[0].online);
    CHECK(printers[0].busy);
    CHECK(printers[1].id == "678");
    CHECK(printers[1].name == "Kobra 3"); // no name: the model
    CHECK_FALSE(printers[1].resin());
    CHECK_FALSE(printers[1].online);
    CHECK_FALSE(printers[1].busy);

    // An account without printers answers with null data.
    CHECK(AC::parse_printers(R"({"code":1,"msg":"","data":null})", printers));
    CHECK(printers.empty());
    CHECK_FALSE(AC::parse_printers("not json", printers));
}

TEST_CASE("Anycubic Cloud running jobs are parsed", "[Anycubic]")
{
    const std::string body = R"({"code":1,"data":[
        {"id":99,"printer_id":12345,"progress":42,"print_status":1,"pause":1,"remain_time":75,
         "slice_param":"{\"filename\":\"benchy.pwsz\"}"},
        {"id":100,"printer_id":5,"progress":"7","print_status":1,"pause":0,"gcode_name":"cube"}]})";
    std::vector<AC::Project> projects;
    REQUIRE(AC::parse_projects(body, projects));
    REQUIRE(projects.size() == 2);
    CHECK(projects[0].id == "99");
    CHECK(projects[0].printer_id == "12345");
    CHECK(projects[0].progress == 42);
    CHECK(projects[0].paused);
    CHECK(projects[0].remain_minutes == 75);
    CHECK(projects[0].name == "benchy.pwsz");
    CHECK(projects[1].progress == 7);
    CHECK_FALSE(projects[1].paused);
    CHECK(projects[1].name == "cube");
}

TEST_CASE("Anycubic Cloud user and errors are read", "[Anycubic]")
{
    AC::Session s;
    REQUIRE(AC::parse_user(R"({"code":1,"data":{"id":4242,"user_email":"a@b.c","user_nickname":"Ann"}})", s));
    CHECK(s.user_id == "4242");
    CHECK(s.email == "a@b.c");
    CHECK(s.label() == "a@b.c");
    CHECK_FALSE(AC::parse_user(R"({"code":0,"msg":"token expired","data":null})", s));

    std::string message;
    CHECK(AC::reply_data(R"({"code":0,"msg":"No file found","data":null})", message).is_null());
    CHECK(message == "No file found");
}

TEST_CASE("Anycubic Cloud print orders carry the cloud file", "[Anycubic]")
{
    const json body = AC::order_body(AC::Order::StartPrint, "12345", {}, AC::start_print_data("777", true));
    CHECK(body["order_id"] == 1);
    CHECK(body["printer_id"] == 12345);
    CHECK(body["project_id"] == 0);
    CHECK(body["data"]["file_id"] == 777);
    CHECK(body["data"]["is_delete_file"] == 1);
    CHECK(body["data"]["project_type"] == 1);

    const json stop = AC::order_body(AC::Order::Stop, "12345", "99", nullptr);
    CHECK(stop["order_id"] == 4);
    CHECK(stop["project_id"] == 99);
    CHECK(stop["data"].is_null());
}

TEST_CASE("Anycubic Slicer Next sign-in is found in its config", "[Anycubic]")
{
    CHECK(AC::find_access_token(R"({"app":{"x":1},"cloud":{"access_token":"abc"}})") == "abc");
    CHECK(AC::find_access_token(R"({"access_token":""})").empty());
    CHECK(AC::find_access_token("garbage").empty());
}

TEST_CASE("Anycubic Slicer Next sign-in is found in its debug log", "[Anycubic]")
{
    CHECK(AC::find_log_access_token("[info] accessToken = eyJh.eyJi.s-_1, next") == "eyJh.eyJi.s-_1");
    CHECK(AC::find_log_access_token("GET /x?id_token=eyJh.eyJi.sig&y=1") == "eyJh.eyJi.sig");
    CHECK(AC::find_log_access_token("accessToken=eyJa.b.c") == "eyJa.b.c");
    // The last one is the current sign-in's, whichever way it is written.
    CHECK(AC::find_log_access_token("id_token=eyJold.b.c\naccessToken = eyJnew.b.c\n") == "eyJnew.b.c");
    CHECK(AC::find_log_access_token("accessToken = eyJold.b.c\nid_token=eyJnew.b.c\n") == "eyJnew.b.c");
    CHECK(AC::find_log_access_token("accessToken = \naccessToken").empty());
    CHECK(AC::find_log_access_token("accessToken = eyJonly.two").empty());
    CHECK(AC::find_log_access_token("accessToken = opaque.b.c").empty());
}

TEST_CASE("Anycubic Slicer Next sign-in comes from its config, else its newest log", "[Anycubic]")
{
    const fs::path dir = fs::temp_directory_path() / fs::unique_path("ac-next-%%%%-%%%%");
    fs::create_directories(dir / "log");
    auto write = [&dir](const char* name, const char* text) { boost::nowide::ofstream((dir / name).string()) << text; };
    CHECK(AC::slicer_next_access_token(dir.string()).empty());

    write("log/debug_1.log", "accessToken = eyJold.b.c");
    write("log/debug_2.log", "accessToken = eyJnew.b.c");
    write("log/debug_3.log", "no sign-in in this run");
    write("log/other.log", "accessToken = eyJother.b.c");
    fs::last_write_time(dir / "log" / "debug_1.log", 1000);
    fs::last_write_time(dir / "log" / "debug_2.log", 2000);
    fs::last_write_time(dir / "log" / "debug_3.log", 3000);
    // From 1.4.1 on the config is there, but encrypted.
    write("AnycubicSlicerNext.conf", R"({"anycubic_cloud":{"q8Zx==":"7fKp=="}})");
    CHECK(AC::slicer_next_access_token(dir.string()) == "eyJnew.b.c");

    write("AnycubicSlicerNext.conf", R"({"anycubic_cloud":{"access_token":"plain"}})");
    CHECK(AC::slicer_next_access_token(dir.string()) == "plain");
    CHECK(AC::slicer_next_access_token({}).empty());
    fs::remove_all(dir);
}

TEST_CASE("Anycubic sign-in tokens are read from the website only", "[Anycubic]")
{
    CHECK(AC::is_website_page("https://cloud-universe.anycubic.com/file"));
    CHECK(AC::is_website_page("https://cloud-universe.anycubic.com"));
    CHECK_FALSE(AC::is_website_page("http://cloud-universe.anycubic.com/file"));
    CHECK_FALSE(AC::is_website_page("https://cloud-universe.anycubic.com.evil.example/file"));
    CHECK_FALSE(AC::is_website_page("https://evil.example/?https://cloud-universe.anycubic.com"));
}

TEST_CASE("Anycubic Cloud sign-in is saved and cleared", "[Anycubic]")
{
    const fs::path file = fs::temp_directory_path() / fs::unique_path("ac-session-%%%%-%%%%.json");
    AC::SessionStore::set_file(file.string());
    AC::Session s;
    s.token        = "user-token";
    s.mode         = AC::AuthMode::Slicer;
    s.access_token = "access";
    s.user_id      = "4242";
    AC::SessionStore::set(s);
    const AC::Session back = AC::SessionStore::get();
    CHECK(back.token == "user-token");
    CHECK(back.mode == AC::AuthMode::Slicer);
    CHECK(back.access_token == "access");
    CHECK(back.user_id == "4242");
    CHECK(fs::exists(file));
    AC::SessionStore::clear();
    CHECK_FALSE(AC::SessionStore::get().valid());
    fs::remove(file);
}

TEST_CASE("Anycubic Cloud keeps a renewed token for the active account only", "[Anycubic]")
{
    const fs::path file = fs::temp_directory_path() / fs::unique_path("ac-session-%%%%-%%%%.json");
    AC::SessionStore::set_file(file.string());
    AC::Session active;
    active.token   = "old-token";
    active.user_id = "4242";
    AC::SessionStore::set(active);

    AC::Session other = active;
    other.user_id     = "7";
    other.token       = "other-token";
    AC::SessionStore::keep_renewed(other);
    CHECK(AC::SessionStore::get().token == "old-token");

    AC::Session renewed = active;
    renewed.token       = "new-token";
    AC::SessionStore::keep_renewed(renewed);
    CHECK(AC::SessionStore::get().token == "new-token");

    AC::SessionStore::clear();
    AC::SessionStore::keep_renewed(renewed);
    CHECK_FALSE(AC::SessionStore::get().valid());
    fs::remove(file);
}
