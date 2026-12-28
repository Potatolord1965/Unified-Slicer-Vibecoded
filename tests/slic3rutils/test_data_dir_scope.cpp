#include <catch2/catch_test_macros.hpp>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include <string>

#include "slic3r/Utils/DataDirScope.hpp"
#include "slic3r/Utils/OrcaCloudServiceAgent.hpp"
#include "test_utils.hpp"

#ifdef _WIN32
#include <boost/algorithm/string/case_conv.hpp>
#include <wx/secretstore.h>
#endif

using namespace Slic3r;
namespace fs = boost::filesystem;

TEST_CASE("The installed app keeps the sign-in names earlier versions used", "[DataDirScope]")
{
    ScopedTemporaryDir installed("scope-installed");
    const std::string  dir = installed.path().string();

    CHECK(DataDirScope::id(dir, dir).empty());
    CHECK(DataDirScope::secret_service("OrcaSlicer/Auth", dir, dir) == "OrcaSlicer/Auth");
    CHECK(DataDirScope::web_view_dir(dir, dir).empty());
    // --datadir may name the default folder in another spelling.
    CHECK(DataDirScope::id((installed.path() / ".").string(), dir).empty());
    CHECK(DataDirScope::id("", dir).empty());
}

TEST_CASE("A copy with its own data folder has its own sign-in names", "[DataDirScope]")
{
    ScopedTemporaryDir installed("scope-installed"), first("scope-first"), second("scope-second");
    const std::string  installed_dir = installed.path().string();
    const std::string  first_name    = DataDirScope::secret_service("OrcaSlicer/Auth", first.path().string(), installed_dir);
    const std::string  second_name   = DataDirScope::secret_service("OrcaSlicer/Auth", second.path().string(), installed_dir);

    CHECK(first_name != "OrcaSlicer/Auth");
    CHECK(second_name != "OrcaSlicer/Auth");
    CHECK(first_name != second_name);
    CHECK(fs::path(DataDirScope::web_view_dir(first.path().string(), installed_dir)).parent_path() == first.path());
}

TEST_CASE("A data folder keeps its id however its path is written", "[DataDirScope]")
{
    ScopedTemporaryDir installed("scope-installed"), copy("scope-copy");
    const std::string  installed_dir = installed.path().string();
    const std::string  id            = DataDirScope::id(copy.path().string(), installed_dir);

    REQUIRE_FALSE(id.empty());
    CHECK(DataDirScope::id(copy.path().string() + "/", installed_dir) == id);
    CHECK(DataDirScope::id((copy.path() / "." / "sub" / "..").string(), installed_dir) == id);
    // Relative to the folder's own parent: on Windows the working directory may be on another drive.
    const fs::path working_dir = fs::current_path();
    fs::current_path(copy.path().parent_path());
    const std::string relative_id = DataDirScope::id(copy.path().filename().string(), installed_dir);
    fs::current_path(working_dir);
    CHECK(relative_id == id);
#ifdef _WIN32
    CHECK(DataDirScope::id(boost::algorithm::to_upper_copy(copy.path().string()), installed_dir) == id);
#endif
}

TEST_CASE("The Orca sign-in is kept under the agent's data folder", "[DataDirScope][OrcaCloudServiceAgent]")
{
    ScopedTemporaryDir    dir("scope-agent");
    OrcaCloudServiceAgent agent(dir.path().string());
    agent.set_config_dir(dir.path().string());

    const std::string name = agent.secret_store_service().ToStdString();
    CHECK(name == DataDirScope::secret_service("OrcaSlicer/Auth", dir.path().string()));
    CHECK(name != "OrcaSlicer/Auth");
}

#ifdef _WIN32
// Uses the real Windows Credential Manager. Every entry is named after a temporary folder, so the
// sign-in of an app installed on this computer is never touched.
TEST_CASE("Two copies can neither read nor clear each other's Orca sign-in", "[DataDirScope][OrcaCloudServiceAgent]")
{
    ScopedTemporaryDir    first_dir("scope-first"), second_dir("scope-second");
    OrcaCloudServiceAgent first(first_dir.path().string()), second(second_dir.path().string());
    first.set_config_dir(first_dir.path().string());
    second.set_config_dir(second_dir.path().string());
    REQUIRE(first.secret_store_service() != "OrcaSlicer/Auth");
    REQUIRE(second.secret_store_service() != "OrcaSlicer/Auth");
    REQUIRE(wxSecretStore::GetDefault().IsOk());

    std::string secret;
    first.persist_user_secret("first-token");
    CHECK_FALSE(second.load_user_secret(secret));

    // Finishing the set-up of a new copy, or logging out in it, clears every backend.
    second.clear_user_secret(true);
    REQUIRE(first.load_user_secret(secret));
    CHECK(secret == "first-token");

    second.persist_user_secret("second-token");
    REQUIRE(first.load_user_secret(secret));
    CHECK(secret == "first-token");

    first.clear_user_secret(true);
    CHECK_FALSE(first.load_user_secret(secret));
    REQUIRE(second.load_user_secret(secret));
    CHECK(secret == "second-token");
    second.clear_user_secret(true);
}
#endif
