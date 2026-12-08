#include <catch2/catch_test_macros.hpp>

#include <string>

#include <nlohmann/json.hpp>

#include "slic3r/Utils/UpdateChannel.hpp"

using namespace Slic3r;

namespace {

nlohmann::json release(const std::string& tag, bool prerelease, bool draft = false)
{
    return {{"tag_name", tag}, {"prerelease", prerelease}, {"draft", draft}};
}

std::string pick(const nlohmann::json& releases, const std::string& current)
{
    const nlohmann::json* rel = UpdateChannel::newest_beta_release(releases, current);
    return rel == nullptr ? std::string() : rel->value("tag_name", "");
}

} // namespace

TEST_CASE("Only \"beta\" selects the beta channel", "[UpdateChannel]")
{
    CHECK(UpdateChannel::is_beta("beta"));
    CHECK(UpdateChannel::is_beta("Beta"));
    CHECK_FALSE(UpdateChannel::is_beta(""));
    CHECK_FALSE(UpdateChannel::is_beta("stable"));
}

TEST_CASE("The beta channel offers the newest release, pre-releases included", "[UpdateChannel]")
{
    // Newest first, as GitHub lists them, with the companion apps' non-version tags in between.
    const nlohmann::json releases = nlohmann::json::array({release("companion-latest", true), release("v1.5.0", true),
                                                           release("v1.4.1", false), release("v1.4.0", false)});
    CHECK(pick(releases, "1.4.1") == "v1.5.0");
    CHECK(pick(releases, "1.4.0") == "v1.5.0");
}

TEST_CASE("The beta channel offers nothing that isn't newer", "[UpdateChannel]")
{
    const nlohmann::json releases = nlohmann::json::array({release("v1.5.0", true), release("v1.4.1", false)});
    CHECK(pick(releases, "1.5.0").empty());
    CHECK(pick(releases, "1.6.0").empty());
}

TEST_CASE("The beta channel skips drafts and picks by version, not list order", "[UpdateChannel]")
{
    const nlohmann::json releases = nlohmann::json::array({release("v1.6.0", false, true), release("v1.4.2", false),
                                                           release("v1.5.0", true)});
    CHECK(pick(releases, "1.4.1") == "v1.5.0");
}

TEST_CASE("The beta channel ignores an answer that isn't a release list", "[UpdateChannel]")
{
    CHECK(pick(nlohmann::json::object(), "1.4.1").empty());
    CHECK(pick(nlohmann::json::array({release("v1.5.0", true)}), "not a version").empty());
}
