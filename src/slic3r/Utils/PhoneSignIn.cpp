#include "PhoneSignIn.hpp"

#include "CloudProvider.hpp"
#include "CrealityCloud.hpp"
#include "ElegooCloud.hpp"
#include "SecretBox.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <ios>
#include <istream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/host_name.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace Slic3r { namespace PhoneSignIn {

using nlohmann::json;
namespace asio = boost::asio;
using asio::ip::tcp;

namespace {

constexpr size_t KEY_LEN = 32, NONCE_LEN = 12, TAG_LEN = 16, ID_LEN = 16;
const char*      AAD_PREFIX = "unified-signin-v1:";
// Ends the additional data of the phone's answer, so the computer's own payload can't be sent back as one.
const char*      AAD_REPLY  = ":reply";
// A few accounts take a few kilobytes; anything far bigger isn't an answer.
constexpr size_t MAX_REPLY = 1 << 20;

std::string random_bytes(size_t n)
{
    std::string out(n, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(&out[0]), static_cast<int>(n)) != 1)
        throw std::runtime_error("no random bytes");
    return out;
}

boost::filesystem::path bambu_file() { return boost::filesystem::path(data_dir()) / "bambu_phone_session.bin"; }

std::mutex& bambu_mutex()
{
    static std::mutex m;
    return m;
}

// The session as last remembered, read from bambu_file() once; guarded by bambu_mutex(). The
// Accounts tab asks every few seconds, which must not open the keychain each time.
std::optional<BambuSession>& bambu_cache()
{
    static std::optional<BambuSession> s;
    return s;
}

// A phone on the same network: a private (RFC 1918), shared (RFC 6598) or link-local IPv4 address.
bool is_local_network(const asio::ip::address& a)
{
    if (!a.is_v4())
        return false;
    const auto b = a.to_v4().to_bytes();
    return b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168) ||
           (b[0] == 100 && (b[1] & 0xC0) == 64) || (b[0] == 169 && b[1] == 254);
}

std::string json_string(const json& j, const char* key)
{
    const auto it = j.find(key);
    if (it == j.end())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number_integer())
        return std::to_string(it->get<long long>());
    return {};
}

// This computer's private IPv4 addresses a phone on the same network may reach, the default
// route's first. The phone app accepts no others.
std::vector<std::string> local_ipv4s()
{
    std::vector<std::string> out;
    auto add = [&out](const asio::ip::address& a) {
        if (!is_local_network(a))
            return;
        const auto b = a.to_v4().to_bytes();
        if (b[0] == 169 && b[1] == 254) // link-local: no DHCP answer
            return;
        const std::string s = a.to_string();
        if (std::find(out.begin(), out.end(), s) == out.end())
            out.push_back(s);
    };
    try {
        // Connecting a UDP socket sends nothing; it only picks the interface of the default route.
        asio::io_context      io;
        asio::ip::udp::socket s(io);
        s.connect(asio::ip::udp::endpoint(asio::ip::make_address("192.0.2.1"), 9));
        add(s.local_endpoint().address());
    } catch (const std::exception&) {}
    try {
        asio::io_context io;
        tcp::resolver    resolver(io);
        for (const auto& e : resolver.resolve(asio::ip::host_name(), ""))
            add(e.endpoint().address());
    } catch (const std::exception&) {}
    if (out.size() > 4)
        out.resize(4);
    return out;
}

} // namespace

std::string base64url(const std::string& bytes)
{
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string        out;
    unsigned int       acc = 0;
    int                bits = 0;
    for (unsigned char c : bytes) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(chars[(acc >> bits) & 0x3F]);
        }
    }
    if (bits > 0)
        out.push_back(chars[(acc << (6 - bits)) & 0x3F]);
    return out;
}

std::string seal(const std::string& key, const std::string& plain, const std::string& aad)
{
    if (key.size() != KEY_LEN)
        throw std::runtime_error("bad key");
    const std::string nonce = random_bytes(NONCE_LEN);
    std::string       out   = nonce;
    out.resize(NONCE_LEN + plain.size() + TAG_LEN);

    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    auto  u   = [](const std::string& s) { return reinterpret_cast<const unsigned char*>(s.data()); };
    auto* dst = reinterpret_cast<unsigned char*>(&out[NONCE_LEN]);
    int   len = 0, total = 0;
    bool  ok  = ctx && EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN, nullptr) == 1 &&
              EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, u(key), u(nonce)) == 1 &&
              EVP_EncryptUpdate(ctx.get(), nullptr, &len, u(aad), static_cast<int>(aad.size())) == 1 &&
              EVP_EncryptUpdate(ctx.get(), dst, &len, u(plain), static_cast<int>(plain.size())) == 1;
    total = len;
    ok    = ok && EVP_EncryptFinal_ex(ctx.get(), dst + total, &len) == 1;
    total += len;
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, TAG_LEN, dst + total) == 1;
    if (!ok || static_cast<size_t>(total) != plain.size())
        throw std::runtime_error("encryption failed");
    return out;
}

std::string unseal(const std::string& key, const std::string& sealed, const std::string& aad)
{
    if (key.size() != KEY_LEN || sealed.size() < NONCE_LEN + TAG_LEN)
        throw std::runtime_error("bad key or data");
    const size_t size = sealed.size() - NONCE_LEN - TAG_LEN;
    std::string  out(size, '\0');
    std::string  tag = sealed.substr(NONCE_LEN + size);

    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    auto  u   = [](const std::string& s) { return reinterpret_cast<const unsigned char*>(s.data()); };
    auto* dst = reinterpret_cast<unsigned char*>(&out[0]);
    int   len = 0;
    const bool ok = ctx && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN, nullptr) == 1 &&
                    EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, u(key), u(sealed)) == 1 &&
                    EVP_DecryptUpdate(ctx.get(), nullptr, &len, u(aad), static_cast<int>(aad.size())) == 1 &&
                    EVP_DecryptUpdate(ctx.get(), dst, &len, u(sealed) + NONCE_LEN, static_cast<int>(size)) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, TAG_LEN, &tag[0]) == 1 &&
                    EVP_DecryptFinal_ex(ctx.get(), dst + len, &len) == 1;
    if (!ok)
        throw std::runtime_error("decryption failed");
    return out;
}

// ---- Accounts ------------------------------------------------------------------------------------

bool has_phone_client(const std::string& provider)
{
    return provider == BBL_CLOUD_PROVIDER || provider == ELEGOO_CLOUD_PROVIDER || provider == "creality" || provider == "markforged";
}

json to_phone(const SyncedAccount& a)
{
    json out = {{"label", a.label}};
    if (a.provider == BBL_CLOUD_PROVIDER) {
        const std::string token = json_string(a.data, "access_token");
        if (token.empty() || a.key.empty())
            return nullptr;
        out.update({{"service", "bambu"},
                    {"region", json_string(a.data, "region") == "CN" ? "china" : "global"},
                    {"access_token", token},
                    {"refresh_token", json_string(a.data, "refresh_token")},
                    {"user_id", a.key}});
    } else if (a.provider == ELEGOO_CLOUD_PROVIDER) {
        const ElegooCloudAccount e = ElegooCloud::account_from_json(a.data);
        if (e.access_token.empty() || e.user_id.empty())
            return nullptr;
        out.update({{"service", "elegoo"},
                    {"region", e.region},
                    {"access_token", e.access_token},
                    {"refresh_token", e.refresh_token},
                    {"access_expire_ms", e.access_expire_ms},
                    {"user_id", e.user_id}});
    } else if (a.provider == "creality") {
        const CrealityCloud::Session s = CrealityCloud::session_from_json(a.data);
        if (!s.valid())
            return nullptr;
        out.update({{"service", "creality"},
                    {"region", s.region == CrealityCloud::Region::China ? "china" : "global"},
                    {"token", s.token},
                    {"user_id", s.user_id},
                    {"device_uid", s.device_uid.empty() ? CrealityCloud::SessionStore::device_uid() : s.device_uid}});
    } else if (a.provider == "markforged") {
        const std::string access = json_string(a.data, "access_key");
        const std::string secret = json_string(a.data, "secret_key");
        if (access.empty() || secret.empty())
            return nullptr;
        out.update({{"service", "markforged"}, {"access_key", access}, {"secret_key", secret}});
    } else {
        return nullptr;
    }
    return out;
}

std::vector<SyncedAccount> from_phone(const std::string& payload)
{
    std::vector<SyncedAccount> out;
    const json                 root = json::parse(payload, nullptr, false);
    if (!root.is_object() || !root.contains("accounts") || !root["accounts"].is_array())
        return out;
    for (const json& a : root["accounts"]) {
        if (!a.is_object())
            continue;
        const std::string service = json_string(a, "service");
        const std::string user_id = json_string(a, "user_id");
        const std::string region  = json_string(a, "region");
        SyncedAccount     acc;
        acc.key   = user_id;
        acc.label = json_string(a, "label");
        if (service == "bambu") {
            const std::string token   = json_string(a, "access_token");
            const std::string refresh = json_string(a, "refresh_token");
            if (token.empty())
                continue;
            // The message Bambu's sign-in page reports, which signs the plug-in in. The phone doesn't
            // know how long the tokens last: Bambu issues them for 90 days, and refuses them after that.
            const json message = {{"command", "user_login"},
                                  {"data",
                                   {{"token", token},
                                    {"refresh_token", refresh},
                                    {"expires_in", "7776000"},
                                    {"refresh_expires_in", "7776000"},
                                    {"user", {{"uid", user_id}, {"name", acc.label}, {"account", acc.label}, {"avatar", ""}}}}}};
            acc.provider = BBL_CLOUD_PROVIDER;
            acc.data     = {{"login_message", message.dump()},
                            {"access_token", token},
                            {"refresh_token", refresh},
                            {"region", region == "china" ? "CN" : "global"}};
        } else if (service == "elegoo") {
            ElegooCloudAccount e;
            e.region        = region == "CN" ? "CN" : "global";
            e.access_token  = json_string(a, "access_token");
            e.refresh_token = json_string(a, "refresh_token");
            if (a.contains("access_expire_ms") && a["access_expire_ms"].is_number_integer())
                e.access_expire_ms = a["access_expire_ms"].get<int64_t>();
            e.user_id  = user_id;
            e.nickname = acc.label;
            if (e.access_token.empty())
                continue;
            acc.provider = ELEGOO_CLOUD_PROVIDER;
            acc.data     = ElegooCloud::account_to_json(e);
        } else if (service == "creality") {
            CrealityCloud::Session s;
            s.user_id    = user_id;
            s.token      = json_string(a, "token");
            s.nickname   = acc.label;
            s.region     = CrealityCloud::region_from_string(region);
            s.device_uid = json_string(a, "device_uid");
            if (!s.valid())
                continue;
            acc.provider = "creality";
            acc.data     = CrealityCloud::session_to_json(s);
        } else if (service == "markforged") {
            const std::string secret = json_string(a, "secret_key");
            acc.key                  = json_string(a, "access_key");
            if (secret.empty())
                continue;
            acc.provider = "markforged";
            acc.data     = {{"access_key", acc.key}, {"secret_key", secret}};
        }
        if (!acc.provider.empty() && !acc.key.empty())
            out.push_back(std::move(acc));
    }
    return out;
}

// ---- Bambu session -------------------------------------------------------------------------------

void remember_bambu_login(const std::string& user_login_message)
{
    try {
        const json j = json::parse(user_login_message, nullptr, false);
        if (!j.is_object() || !j.contains("data") || !j["data"].is_object())
            return;
        const json& d = j["data"];
        BambuSession s;
        s.access_token  = json_string(d, "token");
        s.refresh_token = json_string(d, "refresh_token");
        if (d.contains("user") && d["user"].is_object()) {
            s.user_id = json_string(d["user"], "uid");
            s.name    = json_string(d["user"], "name");
            if (s.name.empty())
                s.name = json_string(d["user"], "account");
        }
        if (s.access_token.empty() || s.user_id.empty())
            return;
        s.login_message = user_login_message;
        const json out = {{"access_token", s.access_token}, {"refresh_token", s.refresh_token}, {"user_id", s.user_id}, {"name", s.name},
                          {"login_message", s.login_message}};

        std::lock_guard<std::mutex> lock(bambu_mutex());
        bambu_cache() = s;
        SecretBox::write_private_file(bambu_file().string(), SecretBox::seal(out.dump(), "bambu"));
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "PhoneSignIn: could not keep the Bambu session: " << e.what();
    }
}

void forget_bambu_login()
{
    std::lock_guard<std::mutex> lock(bambu_mutex());
    bambu_cache() = BambuSession();
    boost::system::error_code ec;
    boost::filesystem::remove(bambu_file(), ec);
}

BambuSession bambu_session()
{
    std::lock_guard<std::mutex> lock(bambu_mutex());
    if (bambu_cache())
        return *bambu_cache();
    BambuSession s;
    try {
        boost::nowide::ifstream f(bambu_file().string(), std::ios::binary);
        if (f) {
            const std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            const json        j = json::parse(SecretBox::open(data, "bambu"), nullptr, false);
            if (j.is_object()) {
                s.access_token  = json_string(j, "access_token");
                s.refresh_token = json_string(j, "refresh_token");
                s.user_id       = json_string(j, "user_id");
                s.name          = json_string(j, "name");
                s.login_message = json_string(j, "login_message");
            }
        }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "PhoneSignIn: could not read the Bambu session: " << e.what();
    }
    // Kept even when unreadable: the next sign-in replaces it.
    bambu_cache() = s;
    return s;
}

// ---- Server --------------------------------------------------------------------------------------

struct Server::Impl
{
    asio::io_context   io;
    tcp::acceptor      acceptor{io};
    asio::steady_timer expiry{io};
    std::thread        thread;
    std::atomic<State> state{State::Idle};
    std::string        id;
    std::string        key;  // of the QR code; wiped with the body when the server closes
    std::string        body; // sealed payload; wiped once delivered or withdrawn
    std::string        qr;
    std::chrono::seconds     lifetime{0};
    std::vector<std::string> hosts; // the addresses in the QR code
    mutable std::mutex       peer_mutex;
    std::string              delivered_to; // guarded by peer_mutex
    std::string              received;     // the phone's answer, opened; guarded by peer_mutex

    static void wipe(std::string& s)
    {
        s.assign(s.size(), '\0');
        s.clear();
    }

    void close()
    {
        wipe(body);
        wipe(key);
        boost::system::error_code ec;
        acceptor.close(ec);
        expiry.cancel();
    }

    void start_expiry()
    {
        expiry.expires_after(lifetime);
        expiry.async_wait([this](const boost::system::error_code& ec) {
            if (ec)
                return;
            if (state == State::Waiting)
                state = State::Expired;
            else if (state == State::Delivered)
                state = State::Unanswered;
            close();
        });
    }

    // The phone has the payload: it isn't served again, but the phone may still answer.
    void delivered(const std::string& peer)
    {
        if (state != State::Waiting)
            return;
        {
            std::lock_guard<std::mutex> lock(peer_mutex);
            delivered_to = peer;
        }
        wipe(body);
        state = State::Delivered;
        start_expiry();
    }

    void accept()
    {
        acceptor.async_accept([this](const boost::system::error_code& ec, tcp::socket socket) {
            if (ec || !acceptor.is_open())
                return;
            // Only phones on the network the QR code names: the port listens on every interface.
            boost::system::error_code local_ec, remote_ec;
            const tcp::endpoint       local  = socket.local_endpoint(local_ec);
            const tcp::endpoint       remote = socket.remote_endpoint(remote_ec);
            if (!local_ec && !remote_ec && is_local_network(remote.address()) &&
                std::find(hosts.begin(), hosts.end(), local.address().to_string()) != hosts.end())
                serve(std::make_shared<Connection>(io, std::move(socket), remote.address().to_string()));
            accept();
        });
    }

    struct Connection
    {
        Connection(asio::io_context& io, tcp::socket s, std::string p) : socket(std::move(s)), deadline(io), peer(std::move(p)) {}
        tcp::socket        socket;
        asio::steady_timer deadline;
        std::string        peer;
        asio::streambuf    head{8192};
        std::string        content; // of a POST
    };
    using ConnectionPtr = std::shared_ptr<Connection>;

    // Answers one request; a request for anything but the offer gets a 404 (a guess of the 128-bit
    // id never succeeds, so no number of them withdraws the offer).
    void serve(const ConnectionPtr& c)
    {
        c->deadline.expires_after(std::chrono::seconds(10));
        c->deadline.async_wait([c](const boost::system::error_code& ec) {
            if (!ec) {
                boost::system::error_code ignored;
                c->socket.close(ignored);
            }
        });
        asio::async_read_until(c->socket, c->head, "\r\n\r\n", [this, c](const boost::system::error_code& ec, size_t) {
            if (ec) {
                c->deadline.cancel();
                return;
            }
            std::istream in(&c->head);
            std::string  request_line;
            std::getline(in, request_line);
            const std::string path = " /signin/" + id + " HTTP/";
            if (state == State::Waiting && boost::starts_with(request_line, "GET" + path))
                respond(c, "200 OK", body, true);
            else if (state == State::Delivered && boost::starts_with(request_line, "POST" + path))
                read_answer(c, in);
            else
                respond(c, "404 Not Found");
        });
    }

    // Reads the phone's accounts, sealed like the payload it got. An answer that doesn't open was not
    // made with this code: it changes nothing, and the phone can still send its own.
    void read_answer(const ConnectionPtr& c, std::istream& in)
    {
        const std::string name = "content-length:";
        size_t            size = 0;
        for (std::string line; std::getline(in, line) && line != "\r";)
            if (boost::istarts_with(line, name))
                std::istringstream(line.substr(name.size())) >> size;
        if (size == 0 || size > MAX_REPLY) {
            respond(c, "400 Bad Request");
            return;
        }
        c->content.resize(size);
        in.read(&c->content[0], static_cast<std::streamsize>(std::min(size, c->head.size())));
        const size_t have = static_cast<size_t>(in.gcount());
        asio::async_read(c->socket, asio::buffer(&c->content[0] + have, size - have), [this, c](const boost::system::error_code& ec, size_t) {
            if (ec) {
                c->deadline.cancel();
                return;
            }
            if (state != State::Delivered || key.empty()) {
                respond(c, "404 Not Found");
                return;
            }
            try {
                std::string plain = unseal(key, c->content, AAD_PREFIX + id + AAD_REPLY);
                std::lock_guard<std::mutex> lock(peer_mutex);
                received = std::move(plain);
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "PhoneSignIn: the phone's answer could not be read: " << e.what();
                respond(c, "400 Bad Request");
                return;
            }
            state = State::Received;
            close();
            respond(c, "204 No Content");
        });
    }

    void respond(const ConnectionPtr& c, const std::string& status, const std::string& content = {}, bool offer = false)
    {
        std::ostringstream head;
        head << "HTTP/1.1 " << status << "\r\n";
        if (offer)
            head << "Content-Type: application/octet-stream\r\nCache-Control: no-store\r\n";
        if (!boost::starts_with(status, "204")) // which has no content, so no length either
            head << "Content-Length: " << content.size() << "\r\n";
        head << "Connection: close\r\n\r\n";
        auto response = std::make_shared<std::string>(head.str() + content);
        asio::async_write(c->socket, asio::buffer(*response), [this, c, response, offer](const boost::system::error_code& ec, size_t) {
            c->deadline.cancel();
            wipe(*response);
            boost::system::error_code ignored;
            c->socket.shutdown(tcp::socket::shutdown_both, ignored);
            c->socket.close(ignored);
            // A dropped connection leaves the offer up for the phone's retry.
            if (offer && !ec)
                delivered(c->peer);
        });
    }
};

Server::Server() = default;
Server::~Server() { stop(); }

bool Server::start(const std::string& payload, std::chrono::seconds lifetime, std::string& error)
{
    stop();
    m = std::make_unique<Impl>();
    try {
        const std::vector<std::string> hosts = local_ipv4s();
        if (hosts.empty()) {
            error = "no network";
            m.reset();
            return false;
        }
        m->key      = random_bytes(KEY_LEN);
        m->hosts    = hosts;
        m->lifetime = lifetime;
        m->id       = base64url(random_bytes(ID_LEN));
        m->body     = seal(m->key, payload, AAD_PREFIX + m->id);

        m->acceptor.open(tcp::v4());
        m->acceptor.bind(tcp::endpoint(tcp::v4(), 0));
        m->acceptor.listen();
        const unsigned short port = m->acceptor.local_endpoint().port();

        std::string h;
        for (const std::string& host : hosts)
            h += (h.empty() ? "" : ",") + host;
        m->qr = "unifiedslicer://signin?v=1&h=" + h + "&p=" + std::to_string(port) + "&i=" + m->id + "&k=" + base64url(m->key);

        m->state = State::Waiting;
        Impl* impl = m.get();
        m->start_expiry();
        m->accept();
        m->thread = std::thread([impl] {
            try {
                impl->io.run();
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "PhoneSignIn: server stopped: " << e.what();
                impl->state = State::Failed;
            }
        });
        BOOST_LOG_TRIVIAL(info) << "PhoneSignIn: offering sign-ins on port " << port;
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        m.reset();
        return false;
    }
}

void Server::stop()
{
    if (!m)
        return;
    Impl* impl = m.get();
    impl->io.stop();
    if (impl->thread.joinable())
        impl->thread.join();
    for (std::string* secret : {&impl->body, &impl->key, &impl->received})
        Impl::wipe(*secret);
    m.reset();
}

Server::State Server::state() const { return m ? m->state.load() : State::Idle; }

std::string Server::qr_text() const { return m ? m->qr : std::string(); }

std::string Server::delivered_to() const
{
    if (!m)
        return {};
    std::lock_guard<std::mutex> lock(m->peer_mutex);
    return m->delivered_to;
}

std::string Server::take_received()
{
    if (!m)
        return {};
    std::lock_guard<std::mutex> lock(m->peer_mutex);
    return std::exchange(m->received, {});
}

}} // namespace Slic3r::PhoneSignIn
