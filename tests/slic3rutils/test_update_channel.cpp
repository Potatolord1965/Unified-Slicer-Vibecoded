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

TEST_CASE("The beta and stable settings choose the channel of any build", "[UpdateChannel]")
{
    CHECK(UpdateChannel::follows_beta("beta", "1.4.1"));
    CHECK(UpdateChannel::follows_beta("Beta", "1.4.1"));
    CHECK_FALSE(UpdateChannel::follows_beta("stable", "1.4.1"));
    CHECK_FALSE(UpdateChannel::follows_beta("Stable", "1.5.0-beta.3"));
}

TEST_CASE("Without a channel set, pre-release builds follow the beta channel", "[UpdateChannel]")
{
    // The stable feed never offers a pre-release, so a beta left on it would never update.
    CHECK(UpdateChannel::follows_beta("", "1.5.0-beta.3"));
    CHECK(UpdateChannel::follows_beta("something else", "1.5.0-beta.1"));
    CHECK_FALSE(UpdateChannel::follows_beta("", "1.4.1"));
    CHECK_FALSE(UpdateChannel::follows_beta("", "not a version"));
}

TEST_CASE("The beta channel offers the newest release, pre-releases included", "[UpdateChannel]")
{
    // Newest first, as GitHub lists them, with the companion apps' non-version tags in between.
    const nlohmann::json releases = nlohmann::json::array({release("companion-latest", true), release("v1.5.0", true),
                                                           release("v1.4.1", false), release("v1.4.0", false)});
    CHECK(pick(releases, "1.4.1") == "v1.5.0");
    CHECK(pick(releases, "1.4.0") == "v1.5.0");
    // One beta to the next.
    const nlohmann::json betas = nlohmann::json::array({release("v1.5.0-beta.3", true), release("v1.5.0-beta.1", true),
                                                        release("v1.4.1", false)});
    CHECK(pick(betas, "1.5.0-beta.1") == "v1.5.0-beta.3");
    CHECK(pick(betas, "1.5.0-beta.2") == "v1.5.0-beta.3");
    CHECK(pick(betas, "1.5.0-beta.3").empty());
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
