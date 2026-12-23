#include "SdcpStatus.hpp"
#include "SdcpV1.hpp"

#include <algorithm>
#include <boost/beast/core/stream_traits.hpp>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
#include <string>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/log/trivial.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

namespace Slic3r {

namespace {

// SDCP status codes: the machine's CurrentStatus list and the print job's PrintInfo.Status.
constexpr int MACHINE_PRINTING = 1;
constexpr int PRINT_PAUSING    = 5;
constexpr int PRINT_PAUSED     = 6;
constexpr int PRINT_STOPPED    = 8;
constexpr int PRINT_COMPLETE   = 9;

} // namespace

int SdcpStatus::progress() const
{
    if (!printing || total_layers <= 0)
        return -1;
    return std::min(100, std::max(0, current_layer * 100 / total_layers));
}

bool sdcp_parse_status(const std::string& message, SdcpStatus& out)
{
    namespace pt = boost::property_tree;
    try {
        pt::ptree          root;
        std::istringstream is(message);
        pt::read_json(is, root);
        const auto status = root.get_child_optional("Status");
        if (!status)
            return false;
        SdcpStatus s;
        bool       machine_printing = false;
        if (const auto current = status->get_child_optional("CurrentStatus"))
            for (const auto& item : *current) {
                const int code = item.second.get_value<int>(0);
                machine_printing |= code == MACHINE_PRINTING;
                s.busy |= code > MACHINE_PRINTING;
            }
        if (const auto info = status->get_child_optional("PrintInfo")) {
            const int print_status = info->get<int>("Status", 0);
            s.printing      = machine_printing && print_status != PRINT_STOPPED && print_status != PRINT_COMPLETE;
            s.paused        = s.printing && (print_status == PRINT_PAUSING || print_status == PRINT_PAUSED);
            s.current_layer = info->get<int>("CurrentLayer", 0);
            s.total_layers  = info->get<int>("TotalLayer", 0);
            s.filename      = info->get<std::string>("Filename", "");
        } else {
            s.printing = machine_printing;
        }
        out = s;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

namespace {

// Sends request over the printer's SDCP websocket and reads messages until accept() takes one.
bool sdcp_exchange(const std::string& host, const std::string& request, const std::function<bool(const std::string&)>& accept,
                   std::chrono::milliseconds timeout)
{
    namespace beast     = boost::beast;
    namespace websocket = beast::websocket;
    using boost::asio::ip::tcp;

    boost::asio::io_context              io;
    tcp::resolver                        resolver(io);
    websocket::stream<beast::tcp_stream> ws(io);
    beast::flat_buffer                   buffer;
    bool                                 done = false;

    std::function<void()> read_next = [&]() {
        ws.async_read(buffer, [&](beast::error_code ec, std::size_t) {
            if (ec)
                return;
            const std::string message = beast::buffers_to_string(buffer.data());
            buffer.consume(buffer.size());
            if (accept(message))
                done = true;
            else
                read_next();
        });
    };

    resolver.async_resolve(host, "3030", [&](beast::error_code ec, tcp::resolver::results_type results) {
        if (ec)
            return;
        beast::get_lowest_layer(ws).async_connect(results, [&](beast::error_code ec, const tcp::endpoint&) {
            if (ec)
                return;
            ws.async_handshake(host, "/websocket", [&](beast::error_code ec) {
                if (ec)
                    return;
                ws.async_write(boost::asio::buffer(request), [&](beast::error_code ec, std::size_t) {
                    if (!ec)
                        read_next();
                });
            });
        });
    });

    io.run_for(timeout);
    return done;
}

std::string sdcp_request(int cmd)
{
    return R"({"Id":"","Data":{"Cmd":)" + std::to_string(cmd) + R"(,"Data":{},"RequestID":"","MainboardID":"","TimeStamp":0,"From":1}})";
}

// The protocol each host last answered with, so that status polls of an SDCP 3.0 printer skip the
// V1 discovery wait. Shared by the threads that poll printers; those are detached and can outlive
// static destruction at exit, so the map and its mutex are created on first use and never freed.
struct KnownProtocols
{
    std::mutex                          mutex;
    std::map<std::string, SdcpProtocol> by_host;
};

KnownProtocols& known_protocols()
{
    static KnownProtocols* protocols = new KnownProtocols;
    return *protocols;
}

SdcpProtocol known_protocol(const std::string& host)
{
    KnownProtocols&             protocols = known_protocols();
    std::lock_guard<std::mutex> lock(protocols.mutex);
    const auto                  it = protocols.by_host.find(host);
    return it == protocols.by_host.end() ? SdcpProtocol::Unknown : it->second;
}

void remember_protocol(const std::string& host, SdcpProtocol protocol)
{
    KnownProtocols&             protocols = known_protocols();
    std::lock_guard<std::mutex> lock(protocols.mutex);
    protocols.by_host[host] = protocol;
}

} // namespace

// How long to wait for an SDCP V1 printer's discovery reply before trying SDCP 3.0.
constexpr std::chrono::milliseconds V1_DISCOVERY_TIMEOUT{1000};

bool sdcp_query_status(const std::string& host, SdcpStatus& out, std::chrono::milliseconds timeout)
{
    // An SDCP 3.0 printer answers the request, then pushes its status.
    const auto query_v3 = [&]() {
        const bool ok = sdcp_exchange(host, sdcp_request(0), [&out](const std::string& message) { return sdcp_parse_status(message, out); },
                                      timeout);
        if (ok)
            remember_protocol(host, SdcpProtocol::V3);
        return ok;
    };
    // A host that last answered over SDCP 3.0 is asked that way first, without the V1 discovery wait.
    const bool known_v3 = known_protocol(host) == SdcpProtocol::V3;
    if (known_v3 && query_v3())
        return true;
    // An SDCP V1 printer (Saturn 3 Ultra and older) puts its status in its discovery reply.
    if (SdcpV1Printer printer; sdcp_discover(host, printer, std::min(timeout, V1_DISCOVERY_TIMEOUT)) == SdcpProtocol::V1) {
        remember_protocol(host, SdcpProtocol::V1);
        out = printer.status;
        return true;
    }
    const bool ok = !known_v3 && query_v3();
    if (!ok)
        BOOST_LOG_TRIVIAL(debug) << "SDCP: no status from " << host;
    return ok;
}

bool sdcp_send_command(const std::string& host, SdcpCommand command, std::chrono::milliseconds timeout)
{
    // An SDCP V1 printer takes commands through a broker of ours, which takes it a few seconds to join.
    if (SdcpV1Printer printer; sdcp_discover(host, printer, std::min(timeout, V1_DISCOVERY_TIMEOUT)) == SdcpProtocol::V1) {
        SdcpV1Session session(host, printer);
        const bool    ok = session.connect() && session.command(command);
        BOOST_LOG_TRIVIAL(info) << "SDCP V1: command " << int(command) << " to " << host << (ok ? " accepted" : " not accepted");
        return ok;
    }
    namespace pt  = boost::property_tree;
    const int cmd = int(command);
    bool      ack = false;
    sdcp_exchange(host, sdcp_request(cmd),
                  [cmd, &ack](const std::string& message) {
                      try {
                          pt::ptree          root;
                          std::istringstream is(message);
                          pt::read_json(is, root);
                          if (root.get<int>("Data.Cmd", -1) != cmd)
                              return false;
                          ack = root.get<int>("Data.Data.Ack", -1) == 0;
                          return true;
                      } catch (const std::exception&) {
                          return false;
                      }
                  },
                  timeout);
    BOOST_LOG_TRIVIAL(info) << "SDCP: command " << cmd << " to " << host << (ack ? " accepted" : " not accepted");
    return ack;
}

} // namespace Slic3r
