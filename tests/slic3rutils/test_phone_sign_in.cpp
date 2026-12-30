#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include "slic3r/Utils/CrealityCloud.hpp"
#include "slic3r/Utils/ElegooCloud.hpp"
#include "slic3r/Utils/PhoneSignIn.hpp"

using namespace Slic3r;
using nlohmann::json;
using State = PhoneSignIn::Server::State;

namespace {

std::string from_base64url(std::string s)
{
    for (char& c : s)
        c = c == '-' ? '+' : c == '_' ? '/' : c;
    s.append((4 - s.size() % 4) % 4, '=');
    std::string out(boost::beast::detail::base64::decoded_size(s.size()), '\0');
    out.resize(boost::beast::detail::base64::decode(&out[0], s.data(), s.size()).first);
    return out;
}

// What the phone reads from the QR code.
struct Code
{
    std::string host, id, key;
    int         port{0};
    explicit Code(const std::string& qr)
    {
        auto param = [&qr](const std::string& name) {
            const size_t at = qr.find(name + "=") + name.size() + 1;
            return qr.substr(at, qr.find('&', at) - at);
        };
        host = param("&h");
        host = host.substr(0, host.find(','));
        port = std::stoi(param("&p"));
        id   = param("&i");
        key  = from_base64url(param("&k"));
    }
};

// Sends one request in two parts and returns the whole answer; empty when nothing answers.
std::string ask(const Code& code, const std::string& head, const std::string& body = {})
{
    boost::asio::io_context      io;
    boost::asio::ip::tcp::socket socket(io);
    boost::system::error_code    ec;
    socket.connect({boost::asio::ip::make_address(code.host), static_cast<unsigned short>(code.port)}, ec);
    if (ec)
        return {};
    boost::asio::write(socket, boost::asio::buffer(head), ec);
    if (!body.empty())
        boost::asio::write(socket, boost::asio::buffer(body), ec);
    std::string answer;
    boost::asio::read(socket, boost::asio::dynamic_buffer(answer), ec);
    return answer;
}

std::string post(const Code& code, const std::string& body)
{
    return ask(code, "POST /signin/" + code.id + " HTTP/1.1\r\nHost: x\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n", body);
}

State wait_for(const PhoneSignIn::Server& server, State wanted)
{
    for (int i = 0; i < 200 && server.state() != wanted; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return server.state();
}

} // namespace

TEST_CASE("Phone sync: accounts survive the way to the phone and back", "[PhoneSignIn]")
{
    ElegooCloudAccount elegoo;
    elegoo.region           = "CN";
    elegoo.access_token     = "et";
    elegoo.refresh_token    = "er";
    elegoo.access_expire_ms = 1763000000000;
    elegoo.user_id          = "7";
    elegoo.nickname         = "me";
    CrealityCloud::Session creality;
    creality.user_id    = "9";
    creality.token      = "ct";
    creality.nickname   = "me";
    creality.region     = CrealityCloud::Region::China;
    creality.device_uid = "duid";
    const std::vector<PhoneSignIn::SyncedAccount> accounts = {
        {"bbl", "42", "me", {{"access_token", "bt"}, {"refresh_token", "br"}, {"region", "CN"}, {"login_message", "{}"}}},
        {"elegoo", "7", "me", ElegooCloud::account_to_json(elegoo)},
        {"creality", "9", "me", CrealityCloud::session_to_json(creality)},
        {"markforged", "ak", "me", {{"access_key", "ak"}, {"secret_key", "sk"}}},
    };
    json sent = json::array();
    for (const auto& a : accounts)
        sent.push_back(PhoneSignIn::to_phone(a));
    const auto back = PhoneSignIn::from_phone(json{{"v", 1}, {"accounts", sent}}.dump());

    REQUIRE(back.size() == accounts.size());
    for (size_t i = 0; i < accounts.size(); ++i) {
        CHECK(back[i].provider == accounts[i].provider);
        CHECK(back[i].key == accounts[i].key);
        CHECK(back[i].label == "me");
        if (i > 0)
            CHECK(back[i].data == accounts[i].data);
    }
    // Bambu's plug-in signs in with the message its sign-in page reports.
    CHECK(back[0].data["access_token"] == "bt");
    CHECK(back[0].data["region"] == "CN");
    const json message = json::parse(back[0].data["login_message"].get<std::string>());
    CHECK(message["data"]["token"] == "bt");
    CHECK(message["data"]["refresh_token"] == "br");
    CHECK(message["data"]["user"]["uid"] == "42");
}

TEST_CASE("Phone sync: unusable accounts are left out", "[PhoneSignIn]")
{
    CHECK(PhoneSignIn::to_phone({"bbl", "42", "me", nullptr}).is_null());
    CHECK(PhoneSignIn::to_phone({"snapmaker", "1", "me", {{"token", "t"}}}).is_null());
    // Services the phone can't use are told apart from accounts whose sign-in is missing.
    for (const char* service : {"bbl", "elegoo", "creality", "markforged"})
        CHECK(PhoneSignIn::has_phone_client(service));
    CHECK_FALSE(PhoneSignIn::has_phone_client("anycubic"));
    CHECK(PhoneSignIn::from_phone("not json").empty());
    CHECK(PhoneSignIn::from_phone(R"({"accounts":[5,{"service":"future","user_id":"1"},{"service":"elegoo","user_id":"1"},
        {"service":"bambu","access_token":"t"},{"service":"creality","user_id":5},{"service":"markforged","access_key":"a"}]})").empty());
}

TEST_CASE("Phone sync: only the right key and purpose open a payload", "[PhoneSignIn]")
{
    const std::string key(32, 'k');
    const std::string sealed = PhoneSignIn::seal(key, "hello", "a");
    CHECK(PhoneSignIn::unseal(key, sealed, "a") == "hello");
    CHECK_THROWS_AS(PhoneSignIn::unseal(key, sealed, "a:reply"), std::runtime_error);
    CHECK_THROWS_AS(PhoneSignIn::unseal(std::string(32, 'x'), sealed, "a"), std::runtime_error);
    CHECK_THROWS_AS(PhoneSignIn::unseal(key, sealed.substr(0, 20), "a"), std::runtime_error);
}

TEST_CASE("Phone sync: the phone takes the accounts once, then answers once", "[PhoneSignIn]")
{
    PhoneSignIn::Server server;
    std::string         error;
    if (!server.start("from the computer", std::chrono::seconds(30), error))
        SKIP("no private network here: " << error);
    const Code        code(server.qr_text());
    const std::string aad    = "unified-signin-v1:" + code.id;
    const std::string get    = "GET /signin/" + code.id + " HTTP/1.1\r\n\r\n";
    const std::string answer = PhoneSignIn::seal(code.key, "from the phone", aad + ":reply");

    // Nothing is taken before the phone has the accounts, or under another id.
    CHECK(post(code, answer).rfind("HTTP/1.1 404", 0) == 0);
    CHECK(ask(code, "GET /signin/other HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 404", 0) == 0);
    CHECK(server.state() == State::Waiting);

    const std::string got = ask(code, get);
    REQUIRE(got.rfind("HTTP/1.1 200", 0) == 0);
    const std::string offer = got.substr(got.find("\r\n\r\n") + 4);
    CHECK(PhoneSignIn::unseal(code.key, offer, aad) == "from the computer");
    REQUIRE(wait_for(server, State::Delivered) == State::Delivered);
    CHECK(server.delivered_to() == code.host);
    CHECK(ask(code, get).rfind("HTTP/1.1 404", 0) == 0);

    // The computer's own offer sent back, or an oversized answer, changes nothing.
    CHECK(post(code, offer).rfind("HTTP/1.1 400", 0) == 0);
    CHECK(ask(code, "POST /signin/" + code.id + " HTTP/1.1\r\nContent-Length: 99999999\r\n\r\n").rfind("HTTP/1.1 400", 0) == 0);
    CHECK(server.state() == State::Delivered);
    CHECK(server.take_received().empty());

    CHECK(post(code, answer).rfind("HTTP/1.1 204", 0) == 0);
    CHECK(server.state() == State::Received);
    CHECK(server.take_received() == "from the phone");
    CHECK(server.take_received().empty());
    CHECK(post(code, answer).empty()); // closed
}

TEST_CASE("Phone sync: a code nobody scans expires, one without an answer says so", "[PhoneSignIn]")
{
    PhoneSignIn::Server server;
    std::string         error;
    if (!server.start("x", std::chrono::seconds(1), error))
        SKIP("no private network here: " << error);
    const bool scanned = GENERATE(false, true);
    const Code code(server.qr_text());
    if (scanned)
        ask(code, "GET /signin/" + code.id + " HTTP/1.1\r\n\r\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK(server.state() == (scanned ? State::Unanswered : State::Expired));
    CHECK(post(code, "x").empty());
}
