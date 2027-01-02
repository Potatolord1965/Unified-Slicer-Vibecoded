#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/DeviceHub/CloudAccounts.hpp"
#include "slic3r/GUI/DeviceHub/CloudPrinterProvider.hpp"
#include "slic3r/Utils/CrealityCloud.hpp"
#include "slic3r/Utils/ElegooCloud.hpp"

using Slic3r::GUI::CloudAccountSet;

namespace {

// A service with one signed-in account at a time, like the real ones: `active` is the user id the
// service is signed in as, `tokens` what each user's sign-in holds.
struct FakeService
{
    std::string                        active;
    std::map<std::string, std::string> tokens;
    int                                detached{0};
    int                                asked{0}; // times the set asked which account is active

    CloudAccountSet::Hooks hooks()
    {
        CloudAccountSet::Hooks h;
        h.active_key   = [this] {
            ++asked;
            return active;
        };
        h.active_label = [this] { return active.empty() ? std::string() : "User " + active; };
        h.capture      = [this]() -> nlohmann::json { return {{"user", active}, {"token", tokens[active]}}; };
        h.apply        = [this](const nlohmann::json& d) {
            active = d.value("user", std::string());
            return !active.empty();
        };
        h.detach = [this] {
            active.clear();
            ++detached;
        };
        return h;
    }
};

struct TempDataDir
{
    std::string previous = Slic3r::data_dir();
    TempDataDir()
    {
        const auto dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("cloud-accounts-%%%%-%%%%");
        boost::filesystem::create_directories(dir);
        Slic3r::set_data_dir(dir.string());
    }
    ~TempDataDir()
    {
        boost::system::error_code ec;
        boost::filesystem::remove_all(Slic3r::data_dir(), ec);
        Slic3r::set_data_dir(previous);
    }
};

} // namespace

TEST_CASE("Cloud accounts: adding, switching and signing out", "[CloudAccounts]")
{
    TempDataDir    dir;
    FakeService    svc;
    svc.active    = "a";
    svc.tokens    = {{"a", "ta"}, {"b", "tb"}};
    CloudAccountSet set("test", svc.hooks());

    // The account signed in before is kept on first look.
    REQUIRE(set.accounts().size() == 1);

    // Adding one sets the current one aside while the sign-in runs, and keeps both.
    set.add([&svc] { svc.active = "b"; });
    CHECK(svc.detached == 1);
    CHECK(svc.active == "b");
    REQUIRE(set.accounts().size() == 2);

    // Switching signs the service in with the saved sign-in.
    REQUIRE(set.switch_to("a"));
    CHECK(svc.active == "a");
    CHECK_FALSE(set.switch_to("unknown"));
    CHECK(svc.active == "a");

    // Accounts survive a restart.
    {
        CloudAccountSet again("test", svc.hooks());
        CHECK(again.accounts().size() == 2);
    }

    // Signing out of the active account makes the other one active.
    bool signed_out = false;
    set.remove("a", [&] {
        signed_out = true;
        svc.active.clear();
    });
    CHECK(signed_out);
    CHECK(svc.active == "b");
    REQUIRE(set.accounts().size() == 1);
    CHECK(set.accounts().front().key == "b");
}

TEST_CASE("Cloud accounts: a cancelled sign-in goes back to the account in use", "[CloudAccounts]")
{
    TempDataDir    dir;
    FakeService    svc;
    svc.active = "a";
    CloudAccountSet set("test", svc.hooks());

    set.add([] { /* the user closed the sign-in window */ });
    CHECK(svc.active == "a");
    CHECK(set.accounts().size() == 1);
}

TEST_CASE("Cloud accounts: refreshed tokens of an account not in use are kept", "[CloudAccounts]")
{
    TempDataDir    dir;
    FakeService    svc;
    svc.active = "a";
    CloudAccountSet set("test", svc.hooks());
    set.add([&svc] { svc.active = "b"; });

    nlohmann::json before;
    for (const auto& acc : set.accounts())
        if (acc.key == "a")
            before = acc.data;
    set.update("a", before, {{"user", "a"}, {"token", "new"}});
    for (const auto& acc : set.accounts())
        if (acc.key == "a")
            CHECK(acc.data.value("token", std::string()) == "new");
}

TEST_CASE("Cloud accounts: a refresh doesn't replace a sign-in saved while it ran", "[CloudAccounts]")
{
    TempDataDir    dir;
    FakeService    svc;
    svc.active = "a";
    CloudAccountSet set("test", svc.hooks());
    set.add([&svc] { svc.active = "b"; });

    nlohmann::json before;
    for (const auto& acc : set.accounts())
        if (acc.key == "a")
            before = acc.data;
    // The user signed in to "a" again, with a new token, while a fetch refreshed the old one.
    set.update("a", before, {{"user", "a"}, {"token", "signed in again"}});
    set.update("a", before, {{"user", "a"}, {"token", "refreshed"}});
    for (const auto& acc : set.accounts())
        if (acc.key == "a")
            CHECK(acc.data.value("token", std::string()) == "signed in again");
}

TEST_CASE("Cloud accounts: saved() lists the accounts without asking the service", "[CloudAccounts]")
{
    // Send dialogs and uploads read the accounts on worker threads, where the service's own
    // sign-in must not be touched.
    TempDataDir    dir;
    FakeService    svc;
    svc.active = "a";
    CloudAccountSet set("test", svc.hooks());
    set.add([&svc] { svc.active = "b"; });

    svc.asked = 0;
    svc.active = "c"; // signed in elsewhere in the app, not seen by the set yet
    const auto saved = set.saved();
    CHECK(svc.asked == 0);
    REQUIRE(saved.size() == 2);
    for (const auto& acc : saved)
        CHECK(acc.data.value("token", std::string("missing")) != "missing");

    // A set loaded from the file lists them too.
    CloudAccountSet again("test", svc.hooks());
    CHECK(again.saved().size() == 2);
    CHECK(svc.asked == 0);
}

TEST_CASE("Cloud accounts: an Elegoo sign-in survives being saved as an account", "[CloudAccounts]")
{
    Slic3r::ElegooCloudAccount a;
    a.region           = "CN";
    a.access_token     = "access";
    a.refresh_token    = "refresh";
    a.access_expire_ms = 1800000000000LL;
    a.user_id          = "42";
    a.nickname         = "Maker";
    a.email            = "maker@example.com";
    a.avatar           = "a.png";
    const Slic3r::ElegooCloudAccount back = Slic3r::ElegooCloud::account_from_json(Slic3r::ElegooCloud::account_to_json(a));
    CHECK(back.region == "CN");
    CHECK(back.access_token == "access");
    CHECK(back.refresh_token == "refresh");
    CHECK(back.access_expire_ms == 1800000000000LL);
    CHECK(back.user_id == "42");
    CHECK(back.nickname == "Maker");
    CHECK(back.email == "maker@example.com");
    CHECK(back.avatar == "a.png");
    CHECK(Slic3r::ElegooCloud::account_key(back) == "42");

    // A sign-in saved without a user id is told apart by its e-mail; anything else reads as signed out.
    a.user_id.clear();
    CHECK(Slic3r::ElegooCloud::account_key(a) == "maker@example.com");
    CHECK(Slic3r::ElegooCloud::account_from_json(nlohmann::json()).access_token.empty());
    CHECK(Slic3r::ElegooCloud::account_from_json(nlohmann::json::array()).region == "global");
}

TEST_CASE("Cloud accounts: own names and turning accounts off", "[CloudAccounts]")
{
    TempDataDir dir;
    FakeService svc;
    svc.active = "a";
    int  changes = 0;
    auto hooks   = svc.hooks();
    hooks.changed = [&changes] { ++changes; };
    CloudAccountSet set("test", hooks);
    set.add([&svc] { svc.active = "b"; });
    CHECK(changes > 0);

    auto find = [&set](const std::string& key) {
        for (const auto& acc : set.accounts())
            if (acc.key == key)
                return acc;
        return Slic3r::GUI::SavedCloudAccount{};
    };

    // A name of the user's own is shown instead of the service's, and kept.
    changes = 0;
    set.set_nickname("a", "Work");
    CHECK(changes == 1);
    CHECK(find("a").display_name() == "Work");
    CHECK(find("b").display_name() == "User b");
    set.set_nickname("a", "");
    CHECK(find("a").display_name() == "User a");
    set.set_nickname("a", "Work");

    // Turning off the active account makes the other one active.
    REQUIRE(set.set_enabled("b", false));
    CHECK(svc.active == "a");
    CHECK_FALSE(find("b").enabled);
    // The last account that is on stays on.
    CHECK_FALSE(set.set_enabled("a", false));
    CHECK(find("a").enabled);
    // Nothing to change.
    CHECK_FALSE(set.set_enabled("b", false));

    // Both survive a restart.
    {
        CloudAccountSet again("test", svc.hooks());
        for (const auto& acc : again.saved()) {
            CHECK(acc.enabled == (acc.key == "a"));
            CHECK(acc.nickname == (acc.key == "a" ? "Work" : ""));
        }
    }

    // Signing out of the only account that is on makes the one that is off active, and on again.
    set.remove("a", [&svc] { svc.active.clear(); });
    CHECK(svc.active == "b");
    CHECK(find("b").enabled);
}

TEST_CASE("Cloud accounts: accounts from the phone are added next to the ones here", "[CloudAccounts]")
{
    TempDataDir dir;
    FakeService service;
    service.tokens = {{"1", "a"}, {"2", "b"}};
    auto       set = std::make_shared<CloudAccountSet>("test", service.hooks());
    using Result   = CloudAccountSet::ImportResult;
    auto data      = [](const char* user, const char* token) { return nlohmann::json{{"user", user}, {"token", token}}; };

    // The first account of a signed-out service is the one in use.
    CHECK(set->import_account("1", "One", data("1", "a")) == Result::Added);
    CHECK(service.active == "1");
    // Another one leaves it in use.
    CHECK(set->import_account("2", "Two", data("2", "b")) == Result::Added);
    CHECK(service.active == "1");
    CHECK(service.detached == 0);
    // One already here keeps its own sign-in.
    CHECK(set->import_account("2", "Two", data("2", "other")) == Result::AlreadyHere);
    REQUIRE(set->accounts().size() == 2);
    CHECK(set->accounts()[1].label == "Two");
    CHECK(set->accounts()[1].data["token"] == "b");

    // Signed out by the service (an expired sign-in): the phone's sign-in replaces the saved one.
    service.active.clear();
    service.tokens["2"] = "new";
    CHECK(set->import_account("2", "Two", data("2", "new")) == Result::Added);
    CHECK(service.active == "2");
    CHECK(set->accounts()[1].data["token"] == "new");

    // One the service refuses is not saved.
    service.active.clear();
    CHECK(set->import_account("3", "Three", {{"token", "c"}}) == Result::Failed);
    CHECK(set->saved().size() == 2);
}

TEST_CASE("Cloud accounts: the phone's sign-in replaces an expired one", "[CloudAccounts]")
{
    TempDataDir dir;
    FakeService service;
    service.active       = "1";
    service.tokens       = {{"1", "a"}, {"2", "b"}};
    bool active_expired  = false;
    auto hooks           = service.hooks();
    hooks.active_expired = [&active_expired] { return active_expired; };
    CloudAccountSet set("test", hooks);
    using Result = CloudAccountSet::ImportResult;
    auto data    = [](const char* user, const char* token) { return nlohmann::json{{"user", user}, {"token", token}}; };
    REQUIRE(set.import_account("2", "Two", data("2", "b")) == Result::Added);

    SECTION("of an account not in use, which stays so")
    {
        // The answer to an older sign-in says nothing about the saved one.
        set.set_expired("2", data("2", "older"), true);
        CHECK_FALSE(set.accounts()[1].expired);
        set.set_expired("2", data("2", "b"), true);
        CHECK(CloudAccountSet("test", hooks).accounts()[1].expired); // survives a restart
        CHECK(set.import_account("2", "Two", data("2", "new")) == Result::Added);
        CHECK(set.accounts()[1].data["token"] == "new");
        CHECK_FALSE(set.accounts()[1].expired);
        CHECK(service.active == "1");
        CHECK(set.import_account("2", "Two", data("2", "newer")) == Result::AlreadyHere);
    }
    SECTION("of the account in use, which the service is signed in with again")
    {
        active_expired = true;
        CHECK(set.accounts()[0].expired);
        int applied = 0;
        hooks.apply = [&](const nlohmann::json& d) {
            ++applied;
            service.tokens["1"] = d.value("token", std::string());
            active_expired      = false;
            return true;
        };
        CloudAccountSet again("test", hooks);
        CHECK(again.import_account("1", "One", data("1", "new")) == Result::Added);
        CHECK(applied == 1);
        CHECK(again.accounts()[0].data["token"] == "new");
        CHECK_FALSE(again.accounts()[0].expired);
    }
}

TEST_CASE("Cloud accounts: a refused Creality token marks only its own session", "[CloudAccounts]")
{
    TempDataDir dir;
    namespace CC = Slic3r::CrealityCloud;
    CC::SessionStore::set_file((boost::filesystem::path(Slic3r::data_dir()) / "creality.json").string());
    CC::Session s;
    s.user_id = "9";
    s.token   = "old";
    CC::SessionStore::set(s);
    CC::SessionStore::set_rejected("other", true);
    CHECK_FALSE(CC::SessionStore::rejected());
    CC::SessionStore::set_rejected("old", true);
    CHECK(CC::SessionStore::rejected());
    s.token = "new";
    CC::SessionStore::set(s);
    CHECK_FALSE(CC::SessionStore::rejected());
    CC::SessionStore::clear();
}

namespace {

// Elegoo's cloud as far as a sign-in goes: one valid access and refresh token, both replaced by a
// renewal. Answers ElegooCloud instead of the network while it lives.
struct FakeElegoo
{
    std::mutex            mutex;
    std::string           access{"a1"}, refresh{"r1"};
    int                   renewals{0};
    std::string           renewal_reply; // answers a renewal instead, with renewal_status
    unsigned              renewal_status{200};
    std::function<void()> during_renewal;

    FakeElegoo()
    {
        Slic3r::ElegooCloud::set_transport([this](const std::string&, const std::string& path, const std::string& token,
                                                  const nlohmann::json* body, std::string& reply) -> unsigned {
            if (path.find("token/refresh") != std::string::npos) {
                if (during_renewal)
                    during_renewal();
                std::lock_guard<std::mutex> lock(mutex);
                ++renewals;
                if (!renewal_reply.empty() || renewal_status != 200) {
                    reply = renewal_reply;
                    return renewal_status;
                }
                if (body == nullptr || body->value("refreshToken", std::string()) != refresh) {
                    reply = R"({"code":400,"msg":"invalid refresh token"})";
                    return 200;
                }
                const std::string n = std::to_string(renewals + 1);
                access              = "a" + n;
                refresh             = "r" + n;
                reply = nlohmann::json{{"code", 0}, {"data", {{"accessToken", access}, {"refreshToken", refresh}}}}.dump();
                return 200;
            }
            std::lock_guard<std::mutex> lock(mutex);
            reply = token == access ? R"({"code":0,"data":{}})" : R"({"code":401})";
            return 200;
        });
    }
    ~FakeElegoo() { Slic3r::ElegooCloud::set_transport(nullptr); }
};

Slic3r::ElegooCloudAccount elegoo_account(const std::string& access, const std::string& refresh)
{
    Slic3r::ElegooCloudAccount a;
    a.user_id       = "7";
    a.access_token  = access;
    a.refresh_token = refresh;
    return a;
}

// A provider that only has accounts.
class FakeProvider : public Slic3r::GUI::CloudPrinterProvider
{
public:
    explicit FakeProvider(std::shared_ptr<CloudAccountSet> set) { m_account_set = std::move(set); }
    std::string id() const override { return "test"; }
    wxString    display_name() const override { return "Test"; }
    bool        is_logged_in() const override { return true; }
    void        login(wxWindow*) override {}
    void        logout() override {}
    void        refresh_printers(PrintersCallback) override {}
};

} // namespace

TEST_CASE("Cloud accounts: an account the service signed out is not shown as signed in", "[CloudAccounts]")
{
    TempDataDir dir;
    FakeService svc;
    svc.active = "a";
    svc.tokens = {{"a", "ta"}};
    auto         set = std::make_shared<CloudAccountSet>("test", svc.hooks());
    FakeProvider provider(set);
    REQUIRE(provider.accounts().size() == 1);
    CHECK(provider.accounts()[0].signed_in);

    svc.active.clear();
    set->set_refused("a", {{"user", "a"}, {"token", "ta"}});
    REQUIRE(provider.accounts().size() == 1); // still listed, to sign in again
    CHECK_FALSE(provider.accounts()[0].signed_in);
    CHECK(CloudAccountSet("test", svc.hooks()).accounts()[0].expired); // after a restart too

    svc.active = "a";
    svc.tokens = {{"a", "new"}};
    CHECK(provider.accounts()[0].signed_in);
}

TEST_CASE("Cloud accounts: a cancelled sign-in goes back with tokens renewed meanwhile", "[CloudAccounts]")
{
    TempDataDir dir;
    FakeService svc;
    svc.active = "a";
    svc.tokens = {{"a", "old"}};
    auto        hooks = svc.hooks();
    std::string applied;
    hooks.apply = [&](const nlohmann::json& d) {
        applied         = d.value("token", std::string());
        svc.active      = d.value("user", std::string());
        svc.tokens["a"] = applied;
        return true;
    };
    CloudAccountSet set("test", hooks);
    set.add([&set] { set.update("a", {{"user", "a"}, {"token", "old"}}, {{"user", "a"}, {"token", "renewed"}}); });
    CHECK(applied == "renewed");
}

TEST_CASE("Elegoo sign-in: renewing an expired token", "[CloudAccounts]")
{
    using Slic3r::ElegooCloud;
    using Slic3r::ElegooCloudAccount;
    TempDataDir  dir;
    FakeElegoo   service;
    ElegooCloud& cloud = ElegooCloud::instance();
    cloud.set_account(elegoo_account("expired", "r1"));
    std::vector<std::pair<std::string, std::string>> changes; // refresh token before, and after ("" when refused)
    cloud.set_sign_in_listener([&changes](const ElegooCloudAccount& before, const ElegooCloudAccount* renewed) {
        changes.emplace_back(before.refresh_token, renewed != nullptr ? renewed->refresh_token : std::string());
    });

    SECTION("calls side by side renew it once")
    {
        std::vector<std::thread> threads;
        std::atomic<int>         failed{0};
        for (int i = 0; i < 8; ++i)
            threads.emplace_back([&] {
                try {
                    cloud.check_sign_in();
                } catch (const std::exception&) {
                    ++failed;
                }
            });
        for (std::thread& t : threads)
            t.join();
        CHECK(failed == 0);
        CHECK(service.renewals == 1);
        CHECK(cloud.account().refresh_token == "r2");
        CHECK(changes.empty());
    }
    SECTION("refused, the account is signed out and reported")
    {
        service.refresh = "renewed elsewhere";
        cloud.set_account(elegoo_account("expired", "retired"));
        CHECK_THROWS_AS(cloud.check_sign_in(), Slic3r::ElegooAuthError);
        CHECK_FALSE(cloud.signed_in());
        REQUIRE(changes.size() == 1);
        CHECK(changes[0].first == "retired");
        CHECK(changes[0].second.empty());
        // The retired token is not sent again.
        CHECK_THROWS_AS(ElegooCloud::for_account(elegoo_account("expired", "retired"))->check_sign_in(), Slic3r::ElegooAuthError);
        CHECK(service.renewals == 1);
    }
    SECTION("a fault at the service or its firewall keeps the sign-in")
    {
        const auto [status, reply] = GENERATE(table<unsigned, std::string>({{200u, R"({"code":500,"msg":"system busy"})"},
                                                                             {200u, R"({"code":429})"},
                                                                             {502u, "<html>Bad gateway</html>"},
                                                                             {403u, "error code: 1010"},
                                                                             {0u, ""}}));
        service.renewal_status = status;
        service.renewal_reply  = reply;
        CHECK_THROWS_AS(cloud.check_sign_in(), Slic3r::ElegooCloudError);
        CHECK(cloud.signed_in());
        CHECK(changes.empty());
    }
    SECTION("set aside meanwhile, the new tokens are reported")
    {
        service.during_renewal = [&cloud] { cloud.sign_out(); };
        CHECK_THROWS(cloud.check_sign_in());
        REQUIRE(changes.size() == 1);
        CHECK(changes[0].second == "r2");
    }
    SECTION("another copy of the app renewed it")
    {
        // What that copy saved, while this one still holds the old tokens.
        namespace fs        = boost::filesystem;
        const fs::path file = ElegooCloud::data_folder() / "account.dat";
        cloud.set_account(elegoo_account("a1", "r1"));
        fs::copy_file(file, file.string() + ".new");
        cloud.set_account(elegoo_account("expired", "r0"));
        fs::remove(file);
        fs::rename(file.string() + ".new", file);
        CHECK_NOTHROW(cloud.check_sign_in());
        CHECK(cloud.account().refresh_token == "r1");
    }
    cloud.set_sign_in_listener(nullptr);
    cloud.sign_out();
}
