#include <catch2/catch_test_macros.hpp>

#include <set>
#include <string>

#include "slic3r/Utils/CloudServiceStatus.hpp"
#include "slic3r/Utils/CrealityCloud.hpp"

using namespace Slic3r;

using Services = std::set<std::string>;

TEST_CASE("The status file turns services off by version", "[CloudServiceStatus]")
{
    const std::string body = R"({"off": {"creality": true, "elegoo": false, "snapmaker": "1.6.0", "markforged": 3, "ultimaker": "soon"}})";

    CHECK(CloudServiceStatus::parse(body, "1.5.2") == Services{"creality", "snapmaker"});
    CHECK(CloudServiceStatus::parse(body, "1.6.0-beta.1") == Services{"creality", "snapmaker"});
    CHECK(CloudServiceStatus::parse(body, "1.6.0") == Services{"creality"});
    CHECK(CloudServiceStatus::parse(R"({"off": {}})", "1.5.2") == Services{});
}

TEST_CASE("An answer that is not a status file changes nothing", "[CloudServiceStatus]")
{
    for (const char* body : {"", "404: Not Found", "[]", "{}", R"({"off": ["creality"]})"})
        CHECK_FALSE(CloudServiceStatus::parse(body, "1.5.2").has_value());
}

TEST_CASE("The list survives the app config", "[CloudServiceStatus]")
{
    const Services services{"creality", "snapmaker"};
    CHECK(CloudServiceStatus::from_config(CloudServiceStatus::to_config(services)) == services);
    CHECK(CloudServiceStatus::from_config("").empty());
}

TEST_CASE("A service that is off sends no request", "[CloudServiceStatus]")
{
    CloudServiceStatus::set_off({"creality"});
    CHECK(CloudServiceStatus::is_off("creality"));
    CHECK_FALSE(CloudServiceStatus::is_off("elegoo"));

    CrealityCloud::Session session;
    std::string error;
    const int code = CrealityCloud::Client::login(session.region, 1, "user@example.com", "password", session, error);
    CloudServiceStatus::set_off({});

    CHECK(code != CrealityCloud::CODE_OK);
    CHECK(error == CloudServiceStatus::off_message("Creality"));
}
