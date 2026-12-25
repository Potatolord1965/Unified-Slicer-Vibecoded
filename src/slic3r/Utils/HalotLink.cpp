#include "HalotLink.hpp"

#include <algorithm>
#include <array>
#include <ios>
#include <istream>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/format.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

// Single DES is only in OpenSSL's low-level API (OpenSSL 3 deprecates it and keeps it out of the default
// EVP provider); the printer's token needs one block of it.
#define OPENSSL_SUPPRESS_DEPRECATED
#include <openssl/des.h>
#include <openssl/evp.h>

#include "Http.hpp"
#include "PrintHost.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

namespace Slic3r {

namespace {

using tcp       = boost::asio::ip::tcp;
using WebSocket = boost::beast::websocket::stream<tcp::socket>;
using Clock     = std::chrono::steady_clock;
using namespace std::chrono_literals;

// Thrown when the user cancels the upload.
struct UploadCanceled
{};

// A blocking websocket client whose every step gives up after a timeout: beast's own timeouts only apply
// to asynchronous operations, so each step runs one and drives the io_context for at most that long.
class HalotSocket
{
public:
    void connect(const std::string &host, std::chrono::seconds timeout)
    {
        tcp::resolver resolver(m_ioc);
        const auto    endpoints = resolver.resolve(host, HalotLink::PORT);
        run([&](auto done) { boost::asio::async_connect(m_ws.next_layer(), endpoints, [done](auto ec, const auto &) { done(ec); }); },
            timeout);
        run([&](auto done) { m_ws.async_handshake(host + ":" + HalotLink::PORT, "/", done); }, timeout);
    }

    void send_text(const std::string &text, std::chrono::seconds timeout)
    {
        m_ws.text(true);
        run([&](auto done) { m_ws.async_write(boost::asio::buffer(text), [done](auto ec, std::size_t) { done(ec); }); }, timeout);
    }

    // One binary message of size bytes read from in, written in parts so that the caller can report
    // progress or cancel without the whole file in memory.
    void send_binary(std::istream &in, std::size_t size, const std::function<bool(std::size_t)> &on_part, std::chrono::seconds timeout)
    {
        constexpr std::size_t part = 64 * 1024;
        std::vector<char>     buffer(std::min(part, size));
        m_ws.binary(true);
        std::size_t sent = 0;
        do {
            const std::size_t n    = std::min(part, size - sent);
            const bool        last = sent + n == size;
            if (!in.read(buffer.data(), std::streamsize(n)))
                throw std::runtime_error(_u8L("Could not read the print file."));
            run([&](auto done) {
                m_ws.async_write_some(last, boost::asio::buffer(buffer.data(), n), [done](auto ec, std::size_t) { done(ec); });
            }, timeout);
            sent += n;
            if (!on_part(sent))
                throw UploadCanceled{};
        } while (sent < size);
    }

    // The next JSON message before deadline, skipping binary ones.
    nlohmann::json read_json(Clock::time_point deadline)
    {
        for (;;) {
            const Clock::duration left = deadline - Clock::now();
            if (left <= Clock::duration::zero())
                throw std::runtime_error(_u8L("The printer did not answer in time."));
            boost::beast::flat_buffer buffer;
            run([&](auto done) { m_ws.async_read(buffer, [done](auto ec, std::size_t) { done(ec); }); }, left);
            if (m_ws.got_text())
                return nlohmann::json::parse(boost::beast::buffers_to_string(buffer.data()));
        }
    }

    // The reply to the command within timeout, skipping status messages and replies to other commands.
    nlohmann::json read_reply(const std::string &cmd, std::chrono::seconds timeout)
    {
        const Clock::time_point deadline = Clock::now() + timeout;
        for (;;) {
            nlohmann::json msg = read_json(deadline);
            if (msg.is_object() && msg.value("cmd", std::string()) == cmd)
                return msg;
        }
    }

    ~HalotSocket()
    {
        boost::beast::error_code ec;
        m_ws.next_layer().close(ec);
    }

private:
    template<class Start> void run(Start &&start, Clock::duration timeout)
    {
        std::optional<boost::beast::error_code> result;
        start([&result](boost::beast::error_code ec) { result = ec; });
        m_ioc.restart();
        m_ioc.run_for(timeout);
        if (!result) {
            // Cancel the operation and let its handler run before the stream goes away.
            boost::beast::error_code ec;
            m_ws.next_layer().close(ec);
            m_ioc.restart();
            m_ioc.run();
            throw std::runtime_error(_u8L("The printer did not answer in time."));
        }
        if (*result)
            throw boost::beast::system_error(*result);
    }

    boost::asio::io_context m_ioc;
    WebSocket               m_ws{m_ioc};
};

// A JSON field that the printer sends as a string or a number.
std::string field(const nlohmann::json &msg, const char *key)
{
    const auto it = msg.find(key);
    if (it == msg.end())
        return {};
    return it->is_string() ? it->get<std::string>() : it->dump();
}

// The host without a scheme, a path or a port.
std::string bare_host(std::string host)
{
    if (const size_t scheme = host.find("://"); scheme != std::string::npos)
        host.erase(0, scheme + 3);
    if (const size_t path = host.find('/'); path != std::string::npos)
        host.erase(path);
    if (const size_t port = host.find(':'); port != std::string::npos)
        host.erase(port);
    return host;
}

} // namespace

HalotLink::HalotLink(DynamicPrintConfig *config)
    : m_host(bare_host(config->opt_string("print_host"))), m_password(config->opt_string("printhost_password"))
{}

std::string HalotLink::token(const std::string &password)
{
    if (password.empty() || password.size() > 8)
        return {};
    static constexpr std::array<unsigned char, 8> key       = {0x61, 0x38, 0x35, 0x65, 0x39, 0x64, 0x36, 0x38};
    static constexpr std::array<unsigned char, 8> lower_key = {0xAC, 0x47, 0xB0, 0x02, 0x88, 0x15, 0x6E, 0x5C};

    // The first CBC block with a zero IV is the ECB block of the PKCS#7-padded password.
    DES_cblock block;
    for (size_t i = 0; i < 8; ++i)
        block[i] = i < password.size() ? static_cast<unsigned char>(password[i]) : static_cast<unsigned char>(8 - password.size());
    DES_cblock des_key;
    std::copy(key.begin(), key.end(), des_key);
    DES_key_schedule schedule;
    DES_set_key_unchecked(&des_key, &schedule);
    DES_cblock encrypted;
    DES_ecb_encrypt(&block, &encrypted, &schedule, DES_ENCRYPT);

    std::vector<unsigned char> raw(encrypted, encrypted + 8);
    if (password.size() > 4)
        raw.insert(raw.end(), lower_key.begin(), lower_key.end());
    std::string out(4 * ((raw.size() + 2) / 3) + 1, '\0');
    const int   n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), raw.data(), int(raw.size()));
    out.resize(size_t(n));
    return out;
}

bool HalotLink::test(wxString &msg) const
{
    const std::string tok = token(m_password);
    if (tok.empty()) {
        msg = _L("Enter the printer's HALOT BOX password (1 to 8 characters), set on the printer under Settings > Print Settings > HALOT BOX.");
        return false;
    }
    try {
        HalotSocket socket;
        socket.connect(m_host, 10s);
        socket.send_text(nlohmann::json{{"cmd", "GET_PRINT_STATUS"}, {"token", tok}}.dump(), 10s);
        const nlohmann::json reply = socket.read_reply("GET_PRINT_STATUS", 10s);
        if (field(reply, "printStatus") == "TOKEN_ERROR") {
            msg = _L("The printer refused the password.");
            return false;
        }
        return true;
    } catch (const std::exception &e) {
        msg = GUI::from_u8(e.what());
        return false;
    }
}

wxString HalotLink::get_test_ok_msg() const { return _L("Connection to the Halot printer works correctly."); }

wxString HalotLink::get_test_failed_msg(wxString &msg) const
{
    return GUI::format_wxstr("%s: %s", _L("Could not connect to the Halot printer"), msg);
}

bool HalotLink::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const
{
    const std::string tok = token(m_password);
    if (tok.empty()) {
        error_fn(_L("Enter the printer's HALOT BOX password (1 to 8 characters), set on the printer under Settings > Print Settings > HALOT BOX."));
        return false;
    }
    const std::string filename = upload_data.upload_path.filename().string();
    try {
        boost::system::error_code ec;
        const std::size_t         size = std::size_t(boost::filesystem::file_size(upload_data.source_path, ec));
        boost::nowide::ifstream   in(upload_data.source_path.string(), std::ios::binary);
        if (ec || size == 0 || !in)
            throw std::runtime_error(_u8L("Could not read the print file."));

        HalotSocket socket;
        socket.connect(m_host, 10s);
        // The key only tells this transfer's replies apart.
        const std::string key = (boost::format("%08x") % uint32_t(std::hash<std::string>{}(filename) ^ uint32_t(size))).str();
        socket.send_text(nlohmann::json{{"cmd", "START_FILE"},
                                        {"filename", filename},
                                        {"key", key},
                                        {"offset", "0"},
                                        {"size", std::to_string(size)}}.dump(),
                         10s);
        bool canceled = false;
        socket.send_binary(in, size, [&](std::size_t sent) {
            progress_fn(Http::Progress(0, 0, size, sent, std::string()), canceled);
            return !canceled;
        }, 60s);

        // The printer acknowledges the file, then checks it. Its other messages don't extend the wait.
        const Clock::time_point check_deadline = Clock::now() + 10min;
        for (;;) {
            progress_fn(Http::Progress(0, 0, size, size, std::string()), canceled);
            if (canceled)
                return false;
            const nlohmann::json msg = socket.read_json(std::min(check_deadline, Clock::now() + 120s));
            const std::string    cmd = field(msg, "cmd");
            if ((cmd == "START_FILE" || cmd == "START_DATA") && field(msg, "errorcode") != "0" && !field(msg, "errorcode").empty())
                throw std::runtime_error(GUI::format(_u8L("The printer refused the file (error %1%)."), field(msg, "errorcode")));
            if (cmd == "CHECK_DATA") {
                BOOST_LOG_TRIVIAL(info) << "Halot CHECK_DATA reply: " << msg.dump();
                // checkstate 0 is a file the printer accepted.
                if (const std::string state = field(msg, "checkstate"); state != "0")
                    throw std::runtime_error(GUI::format(_u8L("The printer rejected the file after checking it (state %1%)."),
                                                         state.empty() ? std::string("?") : state));
                break;
            }
        }

        if (upload_data.post_action == PrintHostPostUploadAction::StartPrint) {
            socket.send_text(nlohmann::json{{"cmd", "START_PRINT"}, {"filename", filename}, {"token", tok}}.dump(), 10s);
            const nlohmann::json reply = socket.read_reply("START_PRINT", 30s);
            BOOST_LOG_TRIVIAL(info) << "Halot START_PRINT reply: " << reply.dump();
            // STARTED when printing, otherwise a reason such as CHECK_FALSE or TOKEN_ERROR.
            const std::string status = field(reply, "status");
            if (status == "TOKEN_ERROR")
                throw std::runtime_error(_u8L("The printer refused the password."));
            if (status != "STARTED")
                throw std::runtime_error(GUI::format(_u8L("The file was sent, but the printer did not start it (%1%)."),
                                                     status.empty() ? std::string("?") : status));
        }
        return true;
    } catch (const UploadCanceled &) {
        return false;
    } catch (const std::exception &e) {
        error_fn(GUI::from_u8(e.what()));
        return false;
    }
}

} // namespace Slic3r
