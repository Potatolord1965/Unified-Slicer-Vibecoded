#include "SdcpV1.hpp"
#include "SdcpStatus.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <ios>
#include <istream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/system/error_code.hpp>

namespace Slic3r {

namespace pt = boost::property_tree;
using boost::asio::ip::tcp;
using boost::asio::ip::udp;
using Clock = std::chrono::steady_clock;

namespace {

// SDCP V1 machine states (CurrentStatus) and print states (PrintInfo.Status).
constexpr int MACHINE_FILE_TRANSFER = 2;
constexpr int PRINT_STARTING        = 1;
constexpr int PRINT_MANUAL_PAUSING  = 5;
constexpr int PRINT_REMOTE_PAUSED   = 8;

// Request commands besides the print job ones in SdcpCommand.
constexpr int CMD_HANDSHAKE_0   = 0;
constexpr int CMD_HANDSHAKE_1   = 1;
constexpr int CMD_DISCONNECT    = 64;
constexpr int CMD_START_PRINT   = 128;
constexpr int CMD_UPLOAD_FILE   = 256;
constexpr int CMD_STATUS_PERIOD = 512;

// MQTT packet types.
constexpr std::uint8_t MQTT_CONNECT     = 1;
constexpr std::uint8_t MQTT_CONNACK     = 2;
constexpr std::uint8_t MQTT_PUBLISH     = 3;
constexpr std::uint8_t MQTT_PUBACK      = 4;
constexpr std::uint8_t MQTT_PUBREC      = 5;
constexpr std::uint8_t MQTT_PUBREL      = 6;
constexpr std::uint8_t MQTT_PUBCOMP     = 7;
constexpr std::uint8_t MQTT_SUBSCRIBE   = 8;
constexpr std::uint8_t MQTT_SUBACK      = 9;
constexpr std::uint8_t MQTT_UNSUBSCRIBE = 10;
constexpr std::uint8_t MQTT_UNSUBACK    = 11;
constexpr std::uint8_t MQTT_PINGREQ     = 12;
constexpr std::uint8_t MQTT_PINGRESP    = 13;
constexpr std::uint8_t MQTT_DISCONNECT  = 14;

// The printer only sends small JSON messages; anything bigger is not from it.
constexpr std::size_t MQTT_MAX_PACKET = 1024 * 1024;

constexpr std::chrono::seconds REQUEST_TIMEOUT{10};
constexpr std::chrono::seconds TRANSFER_STALL_TIMEOUT{60};

const std::string REQUEST_TOPIC  = "/sdcp/request/";
const std::string RESPONSE_TOPIC = "/sdcp/response/";
const std::string STATUS_TOPIC   = "/sdcp/status/";

bool read_json(const std::string& text, pt::ptree& root)
{
    try {
        std::istringstream is(text);
        pt::read_json(is, root);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void read_status(const pt::ptree& tree, SdcpStatus& status, SdcpV1Transfer* transfer)
{
    SdcpStatus s;
    const int  machine = tree.get<int>("CurrentStatus", 0);
    if (const auto info = tree.get_child_optional("PrintInfo")) {
        const int print = info->get<int>("Status", 0);
        s.printing      = print >= PRINT_STARTING && print <= PRINT_REMOTE_PAUSED;
        s.paused        = print >= PRINT_MANUAL_PAUSING && print <= PRINT_REMOTE_PAUSED;
        s.current_layer = info->get<int>("CurrentLayer", 0);
        s.total_layers  = info->get<int>("TotalLayer", 0);
        s.filename      = info->get<std::string>("Filename", "");
    }
    s.busy = machine != 0 && !s.printing;
    status = s;
    if (transfer != nullptr) {
        SdcpV1Transfer t;
        t.active = machine == MACHINE_FILE_TRANSFER;
        if (const auto info = tree.get_child_optional("FileTransferInfo")) {
            t.status   = info->get<int>("Status", SdcpV1Transfer::Downloading);
            t.offset   = info->get<std::size_t>("DownloadOffset", 0);
            t.total    = info->get<std::size_t>("FileTotalSize", 0);
            t.filename = info->get<std::string>("Filename", "");
        }
        *transfer = t;
    }
}

std::string random_hex()
{
    std::random_device                       rd;
    std::uniform_int_distribution<unsigned>  digit(0, 15);
    std::string                              out(32, '0');
    for (char& c : out)
        c = "0123456789abcdef"[digit(rd)];
    return out;
}

std::string json_string(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += buf;
            } else
                out += c;
        }
    }
    return out + "\"";
}

std::string u16(std::uint16_t v) { return {static_cast<char>(v >> 8), static_cast<char>(v & 0xff)}; }

std::uint16_t read_u16(const std::string& s, std::size_t pos)
{
    return static_cast<std::uint16_t>((static_cast<unsigned char>(s[pos]) << 8) | static_cast<unsigned char>(s[pos + 1]));
}

std::chrono::milliseconds ms_since_epoch()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch());
}

} // namespace

SdcpProtocol sdcp_parse_discovery(const std::string& reply, SdcpV1Printer& printer)
{
    pt::ptree root;
    if (!read_json(reply, root))
        return SdcpProtocol::Unknown;
    const auto data = root.get_child_optional("Data");
    if (!data)
        return SdcpProtocol::Unknown;
    const auto attributes = data->get_child_optional("Attributes");
    if (!attributes)
        return data->get_child_optional("ProtocolVersion") ? SdcpProtocol::V3 : SdcpProtocol::Unknown;
    const std::string version = attributes->get<std::string>("ProtocolVersion", "");
    if (boost::algorithm::istarts_with(version, "V3"))
        return SdcpProtocol::V3;
    SdcpV1Printer p;
    p.id               = root.get<std::string>("Id", "");
    p.mainboard_id     = attributes->get<std::string>("MainboardID", "");
    p.machine_name     = attributes->get<std::string>("MachineName", "");
    p.protocol_version = version;
    if (p.mainboard_id.empty())
        return SdcpProtocol::Unknown;
    if (const auto status = data->get_child_optional("Status"))
        read_status(*status, p.status, nullptr);
    printer = std::move(p);
    return SdcpProtocol::V1;
}

bool sdcp_v1_parse_status(const std::string& message, SdcpStatus& status, SdcpV1Transfer* transfer)
{
    pt::ptree root;
    if (!read_json(message, root))
        return false;
    const auto tree = root.get_child_optional("Data.Status");
    if (!tree)
        return false;
    read_status(*tree, status, transfer);
    return true;
}

SdcpProtocol sdcp_discover(const std::string& host, SdcpV1Printer& printer, std::chrono::milliseconds timeout, unsigned short port)
{
    boost::asio::io_context   io;
    boost::system::error_code ec;
    udp::resolver             resolver(io);
    const auto                results = resolver.resolve(udp::v4(), host, std::to_string(port), ec);
    if (ec || results.empty())
        return SdcpProtocol::Unknown;
    const udp::endpoint target = results.begin()->endpoint();

    udp::socket socket(io);
    socket.open(udp::v4(), ec);
    if (ec)
        return SdcpProtocol::Unknown;
    socket.send_to(boost::asio::buffer(std::string("M99999")), target, 0, ec);
    if (ec)
        return SdcpProtocol::Unknown;

    SdcpProtocol          result = SdcpProtocol::Unknown;
    std::array<char, 8192> buf{};
    udp::endpoint         sender;
    std::function<void()> receive = [&]() {
        socket.async_receive_from(boost::asio::buffer(buf), sender, [&](const boost::system::error_code& rec, std::size_t n) {
            if (rec)
                return;
            if (sender.address() == target.address())
                result = sdcp_parse_discovery(std::string(buf.data(), n), printer);
            if (result == SdcpProtocol::Unknown)
                receive();
        });
    };
    receive();
    io.run_for(timeout);
    return result;
}

bool mqtt_take_packet(std::string& buffer, MqttPacket& packet)
{
    if (buffer.size() < 2)
        return false;
    std::size_t remaining = 0;
    std::size_t pos       = 1;
    for (int shift = 0;; shift += 7, ++pos) {
        if (pos > 4)
            throw std::runtime_error("MQTT: malformed remaining length");
        if (pos >= buffer.size())
            return false;
        const auto byte = static_cast<unsigned char>(buffer[pos]);
        remaining |= std::size_t(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0)
            break;
    }
    ++pos;
    if (remaining > MQTT_MAX_PACKET)
        throw std::runtime_error("MQTT: packet too large");
    if (buffer.size() < pos + remaining)
        return false;
    const auto first = static_cast<unsigned char>(buffer[0]);
    packet.type      = static_cast<std::uint8_t>(first >> 4);
    packet.flags     = static_cast<std::uint8_t>(first & 0x0f);
    packet.body      = buffer.substr(pos, remaining);
    buffer.erase(0, pos + remaining);
    return true;
}

std::string mqtt_encode(std::uint8_t type, std::uint8_t flags, const std::string& body)
{
    std::string out(1, static_cast<char>((type << 4) | (flags & 0x0f)));
    std::size_t length = body.size();
    do {
        auto digit = static_cast<unsigned char>(length % 128);
        length /= 128;
        if (length > 0)
            digit |= 0x80;
        out += static_cast<char>(digit);
    } while (length > 0);
    return out + body;
}

std::string mqtt_encode_publish(const std::string& topic, const std::string& payload, std::uint16_t packet_id)
{
    // QoS 1 (flags 0b0010): the packet identifier follows the topic.
    return mqtt_encode(MQTT_PUBLISH, 0x2, u16(static_cast<std::uint16_t>(topic.size())) + topic + u16(packet_id) + payload);
}

bool mqtt_parse_publish(const MqttPacket& packet, std::string& topic, std::string& payload, std::uint16_t& packet_id)
{
    const std::string& body = packet.body;
    if (packet.type != MQTT_PUBLISH || body.size() < 2)
        return false;
    std::size_t pos = 2 + read_u16(body, 0);
    if (body.size() < pos)
        return false;
    topic     = body.substr(2, pos - 2);
    packet_id = 0;
    if (((packet.flags >> 1) & 0x3) != 0) {
        if (body.size() < pos + 2)
            return false;
        packet_id = read_u16(body, pos);
        pos += 2;
    }
    payload = body.substr(pos);
    return true;
}

struct SdcpV1Session::Impl
{
    // One HTTP request from the printer for the print file.
    struct HttpConnection
    {
        explicit HttpConnection(tcp::socket s) : socket(std::move(s)) {}
        tcp::socket             socket;
        boost::asio::streambuf  request;
        boost::nowide::ifstream file;
        std::vector<char>       chunk = std::vector<char>(64 * 1024);
        std::size_t             sent{0};
    };

    Impl(std::string host, SdcpV1Printer printer, unsigned short port)
        : host(std::move(host)), printer(std::move(printer)), discovery_port(port), mqtt_acceptor(io), http_acceptor(io)
    {}

    // Runs the event loop until done() or the deadline.
    template<class Pred> bool run_until(Pred done, Clock::time_point deadline)
    {
        while (!done()) {
            const auto now = Clock::now();
            if (now >= deadline)
                return false;
            if (io.stopped())
                io.restart();
            io.run_one_for(deadline - now);
        }
        return true;
    }

    bool open_acceptor(tcp::acceptor& acceptor)
    {
        boost::system::error_code ec;
        acceptor.open(tcp::v4(), ec);
        if (!ec)
            acceptor.bind(tcp::endpoint(tcp::v4(), 0), ec);
        if (!ec)
            acceptor.listen(boost::asio::socket_base::max_listen_connections, ec);
        return !ec;
    }

    bool from_printer(const tcp::socket& socket) const
    {
        boost::system::error_code ec;
        const tcp::endpoint       remote = socket.remote_endpoint(ec);
        return !ec && remote.address() == printer_address;
    }

    void accept_mqtt()
    {
        mqtt_acceptor.async_accept([this](const boost::system::error_code& ec, tcp::socket socket) {
            if (ec)
                return;
            if (from_printer(socket)) {
                mqtt = std::make_unique<tcp::socket>(std::move(socket));
                ++mqtt_generation;
                inbox.clear();
                closed = false;
                read_mqtt();
            } else
                BOOST_LOG_TRIVIAL(warning) << "SDCP V1: ignored a broker connection that is not from " << host;
            accept_mqtt();
        });
    }

    void read_mqtt()
    {
        mqtt->async_read_some(boost::asio::buffer(read_buf), [this, generation = mqtt_generation](const boost::system::error_code& ec, std::size_t n) {
            if (generation != mqtt_generation)
                return;
            if (ec) {
                closed = true;
                return;
            }
            inbox.append(read_buf.data(), n);
            try {
                MqttPacket packet;
                while (!closed && mqtt_take_packet(inbox, packet))
                    on_packet(packet);
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(error) << "SDCP V1: " << e.what();
                closed = true;
            }
            if (closed) {
                boost::system::error_code ignored;
                mqtt->close(ignored);
            } else
                read_mqtt();
        });
    }

    void send(const std::string& data)
    {
        boost::system::error_code ec;
        boost::asio::write(*mqtt, boost::asio::buffer(data), ec);
        if (ec)
            closed = true;
    }

    void on_packet(const MqttPacket& packet)
    {
        switch (packet.type) {
        case MQTT_CONNECT: send(mqtt_encode(MQTT_CONNACK, 0, std::string(2, '\0'))); break;
        case MQTT_SUBSCRIBE: {
            const std::string& body = packet.body;
            if (body.size() < 2)
                throw std::runtime_error("MQTT: malformed SUBSCRIBE");
            std::string ack = body.substr(0, 2);
            for (std::size_t pos = 2; pos + 2 <= body.size();) {
                const std::size_t end = pos + 2 + read_u16(body, pos);
                if (end + 1 > body.size())
                    throw std::runtime_error("MQTT: malformed SUBSCRIBE");
                const std::string topic = body.substr(pos + 2, end - pos - 2);
                // Grant QoS 0 or 1; requests are sent with QoS 1.
                ack += static_cast<char>(std::min<unsigned char>(static_cast<unsigned char>(body[end]) & 0x3, 1));
                if (boost::algorithm::starts_with(topic, REQUEST_TOPIC)) {
                    request_topic = topic;
                    if (topic != REQUEST_TOPIC + printer.mainboard_id)
                        BOOST_LOG_TRIVIAL(warning) << "SDCP V1: printer subscribed to " << topic << ", expected mainboard " << printer.mainboard_id;
                }
                pos = end + 1;
            }
            send(mqtt_encode(MQTT_SUBACK, 0, ack));
            break;
        }
        case MQTT_PUBLISH: {
            std::string   topic, payload;
            std::uint16_t id = 0;
            if (!mqtt_parse_publish(packet, topic, payload, id))
                throw std::runtime_error("MQTT: malformed PUBLISH");
            const int qos = (packet.flags >> 1) & 0x3;
            if (qos == 1)
                send(mqtt_encode(MQTT_PUBACK, 0, u16(id)));
            else if (qos == 2)
                send(mqtt_encode(MQTT_PUBREC, 0, u16(id)));
            on_message(topic, payload);
            break;
        }
        case MQTT_PUBREL:
            if (packet.body.size() >= 2)
                send(mqtt_encode(MQTT_PUBCOMP, 0, packet.body.substr(0, 2)));
            break;
        case MQTT_UNSUBSCRIBE:
            if (packet.body.size() >= 2)
                send(mqtt_encode(MQTT_UNSUBACK, 0, packet.body.substr(0, 2)));
            break;
        case MQTT_PINGREQ: send(mqtt_encode(MQTT_PINGRESP, 0, {})); break;
        case MQTT_DISCONNECT: closed = true; break;
        default: break; // PUBACK and the like for our own messages
        }
    }

    void on_message(const std::string& topic, const std::string& payload)
    {
        if (boost::algorithm::starts_with(topic, RESPONSE_TOPIC)) {
            pt::ptree root;
            if (!read_json(payload, root))
                return;
            const std::string id = root.get<std::string>("Data.RequestID", "");
            if (!id.empty())
                // A response without an Ack still answers the request.
                acks[id] = root.get<int>("Data.Data.Ack", 0);
        } else if (boost::algorithm::starts_with(topic, STATUS_TOPIC)) {
            const SdcpV1Transfer previous = transfer;
            if (sdcp_v1_parse_status(payload, status, &transfer)) {
                ++status_count;
                // Only a change in the transfer counts: the printer sends a status every few seconds
                // whether or not the download moves, and the stall timeout must still fire. The printer's
                // check of a downloaded file does not move the offset, so a status while it checks counts too.
                if (transfer.offset != previous.offset || transfer.status != previous.status || transfer.active != previous.active ||
                    (transfer.active && transfer.status == SdcpV1Transfer::Checking))
                    last_activity = Clock::now();
                saw_transfer |= transfer.active;
            }
        }
    }

    bool request(int cmd, const std::string& data, std::chrono::milliseconds timeout = REQUEST_TIMEOUT)
    {
        if (mqtt == nullptr || closed || request_topic.empty()) {
            error = SdcpV1Error::NoAnswer;
            return false;
        }
        const std::string id      = random_hex();
        const std::string payload = R"({"Data":{"Cmd":)" + std::to_string(cmd) + R"(,"Data":)" + data + R"(,"From":0,"MainboardID":)" +
                                    json_string(printer.mainboard_id) + R"(,"RequestID":")" + id + R"(","TimeStamp":)" +
                                    std::to_string(ms_since_epoch().count()) + R"(},"Id":)" + json_string(printer.id) + "}";
        if (++packet_id == 0)
            packet_id = 1;
        send(mqtt_encode_publish(request_topic, payload, packet_id));
        if (!run_until([&]() { return closed || acks.count(id) > 0; }, Clock::now() + timeout) || acks.count(id) == 0) {
            BOOST_LOG_TRIVIAL(error) << "SDCP V1: no answer to command " << cmd << " from " << host;
            error = SdcpV1Error::NoAnswer;
            return false;
        }
        ack = acks[id];
        if (ack != 0) {
            BOOST_LOG_TRIVIAL(error) << "SDCP V1: command " << cmd << " refused by " << host << " with Ack " << ack;
            error = SdcpV1Error::Refused;
            return false;
        }
        return true;
    }

    void accept_http()
    {
        http_acceptor.async_accept([this](const boost::system::error_code& ec, tcp::socket socket) {
            if (ec)
                return;
            if (from_printer(socket)) {
                auto connection = std::make_shared<HttpConnection>(std::move(socket));
                connections.push_back(connection);
                serve(connection);
            }
            accept_http();
        });
    }

    void reply_and_close(const std::shared_ptr<HttpConnection>& c, std::string text)
    {
        auto data = std::make_shared<std::string>(std::move(text));
        boost::asio::async_write(c->socket, boost::asio::buffer(*data), [c, data](const boost::system::error_code&, std::size_t) {
            boost::system::error_code ignored;
            c->socket.shutdown(tcp::socket::shutdown_both, ignored);
            c->socket.close(ignored);
        });
    }

    void serve(const std::shared_ptr<HttpConnection>& c)
    {
        boost::asio::async_read_until(c->socket, c->request, "\r\n\r\n", [this, c](const boost::system::error_code& ec, std::size_t) {
            if (ec)
                return;
            std::istream is(&c->request);
            std::string  method, target;
            is >> method >> target;
            BOOST_LOG_TRIVIAL(info) << "SDCP V1: printer asked for " << method << " " << target;
            if (route.empty() || target != route) {
                reply_and_close(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                return;
            }
            if (method != "GET" && method != "HEAD") {
                reply_and_close(c, "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                return;
            }
            const std::string header = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: " +
                                       std::to_string(file_size) + "\r\nEtag: " + file_md5 + "\r\nConnection: close\r\n\r\n";
            if (method == "HEAD") {
                reply_and_close(c, header);
                return;
            }
            c->file.open(file_path, std::ios::binary);
            if (!c->file.is_open()) {
                reply_and_close(c, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                return;
            }
            auto data = std::make_shared<std::string>(header);
            boost::asio::async_write(c->socket, boost::asio::buffer(*data), [this, c, data](const boost::system::error_code& ec, std::size_t) {
                if (!ec)
                    send_chunk(c);
            });
        });
    }

    void send_chunk(const std::shared_ptr<HttpConnection>& c)
    {
        c->file.read(c->chunk.data(), static_cast<std::streamsize>(c->chunk.size()));
        const auto n = static_cast<std::size_t>(c->file.gcount());
        if (n == 0) {
            boost::system::error_code ignored;
            c->socket.shutdown(tcp::socket::shutdown_send, ignored);
            return;
        }
        boost::asio::async_write(c->socket, boost::asio::buffer(c->chunk.data(), n), [this, c](const boost::system::error_code& ec, std::size_t written) {
            if (ec)
                return;
            c->sent += written;
            http_sent = c->sent;
            send_chunk(c);
        });
    }

    void stop_serving()
    {
        route.clear();
        boost::system::error_code ignored;
        http_acceptor.close(ignored);
        for (const std::weak_ptr<HttpConnection>& weak : connections)
            if (auto c = weak.lock())
                c->socket.close(ignored);
    }

    std::string    host;
    SdcpV1Printer  printer;
    unsigned short discovery_port;

    // Declared before the sockets so that it outlives them and the handlers they hold.
    boost::asio::io_context      io;
    tcp::acceptor                mqtt_acceptor;
    tcp::acceptor                http_acceptor;
    boost::asio::ip::address     printer_address;
    std::unique_ptr<tcp::socket> mqtt;
    int                          mqtt_generation{0};
    std::array<char, 4096>       read_buf{};
    std::string                  inbox;
    bool                         closed{false};
    std::string                  request_topic;
    std::uint16_t                packet_id{0};
    std::map<std::string, int>   acks;

    SdcpStatus        status;
    SdcpV1Transfer    transfer;
    int               status_count{0};
    bool              saw_transfer{false};
    Clock::time_point last_activity;

    std::string                                route;
    std::string                                file_path;
    std::string                                file_md5;
    std::size_t                                file_size{0};
    std::size_t                                http_sent{0};
    std::vector<std::weak_ptr<HttpConnection>> connections;

    SdcpV1Error error{SdcpV1Error::None};
    int         ack{0};
};

SdcpV1Session::SdcpV1Session(std::string host, SdcpV1Printer printer, unsigned short discovery_port)
    : m_impl(std::make_unique<Impl>(std::move(host), std::move(printer), discovery_port))
{}

SdcpV1Session::~SdcpV1Session()
{
    Impl& d = *m_impl;
    try {
        if (d.mqtt != nullptr && !d.closed && !d.request_topic.empty())
            d.request(CMD_DISCONNECT, "null", std::chrono::seconds(2));
    } catch (const std::exception&) {
    }
}

bool SdcpV1Session::connect(std::chrono::milliseconds timeout)
{
    Impl&                     d = *m_impl;
    boost::system::error_code ec;
    udp::resolver             resolver(d.io);
    const auto                results = resolver.resolve(udp::v4(), d.host, std::to_string(d.discovery_port), ec);
    if (ec || results.empty() || !d.open_acceptor(d.mqtt_acceptor) || !d.open_acceptor(d.http_acceptor)) {
        d.error = SdcpV1Error::Network;
        return false;
    }
    const udp::endpoint target = results.begin()->endpoint();
    d.printer_address          = target.address();
    d.accept_mqtt();
    d.accept_http();

    // The printer connects to the broker at the address this command comes from.
    udp::socket socket(d.io);
    socket.open(udp::v4(), ec);
    if (!ec)
        socket.send_to(boost::asio::buffer("M66666 " + std::to_string(d.mqtt_acceptor.local_endpoint().port())), target, 0, ec);
    if (ec) {
        d.error = SdcpV1Error::Network;
        return false;
    }
    if (!d.run_until([&d]() { return !d.request_topic.empty(); }, Clock::now() + timeout)) {
        BOOST_LOG_TRIVIAL(error) << "SDCP V1: " << d.host << " did not connect to the broker";
        d.error = SdcpV1Error::NoConnection;
        return false;
    }
    // The exchange the printer's own software starts with: two handshakes, then the status period in ms.
    return d.request(CMD_HANDSHAKE_0, "null") && d.request(CMD_HANDSHAKE_1, "null") &&
           d.request(CMD_STATUS_PERIOD, R"({"TimePeriod":5000})");
}

bool SdcpV1Session::upload(const std::string& path, const std::string& filename, const std::string& md5, const ProgressFn& progress)
{
    Impl& d = *m_impl;
    {
        boost::nowide::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            d.error = SdcpV1Error::Network;
            return false;
        }
        d.file_size = static_cast<std::size_t>(file.tellg());
    }
    std::string ext = filename.substr(std::min(filename.size(), filename.find_last_of('.')));
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    d.file_path    = path;
    d.file_md5     = md5;
    d.route        = "/" + random_hex() + ext;
    d.http_sent    = 0;
    d.saw_transfer = false;

    // The printer puts its own address in place of ${ipaddr}.
    const std::string data = R"({"Check":0,"CleanCache":1,"Compress":0,"FileSize":)" + std::to_string(d.file_size) +
                             R"(,"Filename":)" + json_string(filename) + R"(,"MD5":)" + json_string(md5) +
                             R"(,"URL":"http://${ipaddr}:)" + std::to_string(d.http_acceptor.local_endpoint().port()) + d.route + "\"}";
    // The transfer state as it stood before this request, to tell a fresh failure from a stale one.
    const SdcpV1Transfer before      = d.transfer;
    const bool           knew_before = d.status_count > 0;
    if (!d.request(CMD_UPLOAD_FILE, data))
        return false;

    d.last_activity           = Clock::now();
    std::size_t reported      = 0;
    const int   status_before = d.status_count;
    for (;;) {
        if (d.closed) {
            d.error = SdcpV1Error::NoAnswer;
            return false;
        }
        if (d.http_sent != reported) {
            reported        = d.http_sent;
            d.last_activity = Clock::now();
        }
        // Asked on every pass, not only on progress, so Cancel works while nothing moves.
        if (progress && progress(reported, d.file_size)) {
            d.stop_serving();
            d.error = SdcpV1Error::Cancelled;
            return false;
        }
        // A finished transfer from before this one can still be in the status until the printer starts downloading.
        // A failure for this file that the printer reports before it ever starts counts once the status has changed.
        const bool failed_early = knew_before && d.transfer.filename == filename && !d.transfer.active &&
                                  (d.transfer.status != before.status || d.transfer.filename != before.filename) &&
                                  (d.transfer.status == SdcpV1Transfer::Error || d.transfer.status == SdcpV1Transfer::Cancelled ||
                                   d.transfer.status == SdcpV1Transfer::IncorrectHash);
        const bool started = d.saw_transfer || d.http_sent > 0 || failed_early;
        if (started && d.status_count > status_before && !d.transfer.active) {
            switch (d.transfer.status) {
            case SdcpV1Transfer::Complete:
                if (d.http_sent >= d.file_size)
                    return true;
                break;
            case SdcpV1Transfer::IncorrectHash: d.error = SdcpV1Error::ChecksumFailed; return false;
            case SdcpV1Transfer::Error:
            case SdcpV1Transfer::Cancelled: d.error = SdcpV1Error::TransferFailed; return false;
            default: break;
            }
        }
        if (Clock::now() - d.last_activity > TRANSFER_STALL_TIMEOUT) {
            d.error = SdcpV1Error::TransferStalled;
            return false;
        }
        if (d.io.stopped())
            d.io.restart();
        d.io.run_one_for(std::chrono::milliseconds(250));
    }
}

bool SdcpV1Session::start_print(const std::string& filename)
{
    return m_impl->request(CMD_START_PRINT, R"({"Filename":)" + json_string(filename) + R"(,"StartLayer":0})");
}

bool SdcpV1Session::command(SdcpCommand command) { return m_impl->request(int(command), "null"); }

SdcpV1Error SdcpV1Session::error() const { return m_impl->error; }

int SdcpV1Session::ack() const { return m_impl->ack; }

} // namespace Slic3r
