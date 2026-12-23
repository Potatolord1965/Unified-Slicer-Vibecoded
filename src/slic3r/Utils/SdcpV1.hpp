#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "SdcpStatus.hpp"

namespace Slic3r {

// Elegoo resin printers from before SDCP 3.0 (Saturn 3 Ultra, Mars 4 Ultra and other ChiTu boards) speak SDCP V1.
// They answer "M99999" on UDP port 3000 with their attributes and status. To control one, the slicer runs a small
// MQTT broker and tells the printer to connect to it with "M66666 <port>"; the printer then subscribes to
// /sdcp/request/<MainboardID> and publishes on /sdcp/status/, /sdcp/response/ and /sdcp/attributes/. A print file is
// not pushed: the printer downloads it over HTTP from a URL the slicer serves.
// Protocol as documented by cassini (github.com/vvuk/cassini) and mslicer's remote_print (github.com/connorslade/mslicer).
// cassini: Copyright (c) 2023 Vladimir Vukicevic, MIT License. mslicer: GPL-3.0.

constexpr unsigned short SDCP_DISCOVERY_PORT = 3000;

// What an SDCP V1 printer says about itself in its discovery reply.
struct SdcpV1Printer
{
    std::string id; // "Id", repeated in every request
    std::string mainboard_id;
    std::string machine_name;
    std::string protocol_version;
    SdcpStatus  status;
};

// FileTransferInfo of an SDCP V1 status message.
struct SdcpV1Transfer
{
    enum Status { Downloading = 0, Checking = 1, Complete = 2, Error = 3, IncorrectHash = 4, Cancelled = 5 };
    bool        active{false}; // the printer's CurrentStatus is "file transfer"
    int         status{Downloading};
    std::size_t offset{0};
    std::size_t total{0};
    std::string filename;
};

enum class SdcpProtocol { Unknown, V1, V3 };

// Reads a reply to "M99999": V1 (and fills printer) for an SDCP V1 printer, V3 for an SDCP 3.0 printer.
SdcpProtocol sdcp_parse_discovery(const std::string& reply, SdcpV1Printer& printer);

// Reads a message an SDCP V1 printer publishes on /sdcp/status/; false when it is not one.
bool sdcp_v1_parse_status(const std::string& message, SdcpStatus& status, SdcpV1Transfer* transfer = nullptr);

// Sends "M99999" to host and reads the reply. Unknown when nothing answers within the timeout.
SdcpProtocol sdcp_discover(const std::string&        host,
                           SdcpV1Printer&            printer,
                           std::chrono::milliseconds timeout,
                           unsigned short            port = SDCP_DISCOVERY_PORT);

// The MQTT 3.1.1 packets the broker needs, kept apart for the tests.
struct MqttPacket
{
    std::uint8_t type{0};
    std::uint8_t flags{0};
    std::string  body;
};
// Takes the first whole packet off the front of buffer. False when buffer holds no whole packet yet;
// throws std::runtime_error when the packet's length is malformed.
bool        mqtt_take_packet(std::string& buffer, MqttPacket& packet);
std::string mqtt_encode(std::uint8_t type, std::uint8_t flags, const std::string& body);
// A QoS 1 PUBLISH, as the printer's own software sends requests.
std::string mqtt_encode_publish(const std::string& topic, const std::string& payload, std::uint16_t packet_id);
// Splits a PUBLISH body into topic and payload; false when it is malformed.
bool mqtt_parse_publish(const MqttPacket& packet, std::string& topic, std::string& payload, std::uint16_t& packet_id);

enum class SdcpV1Error {
    None,
    Network,          // could not open the local ports or reach the printer
    NoConnection,     // the printer did not connect to the broker (often a firewall)
    NoAnswer,         // the printer stopped answering requests
    Refused,          // the printer answered a request with a non-zero Ack (see ack())
    TransferFailed,   // the printer reported a failed download
    ChecksumFailed,   // the printer's MD5 of the file did not match
    TransferStalled,  // the download stopped making progress
    Cancelled,        // the user cancelled
};

// One connection to an SDCP V1 printer through a broker and file server of its own. Blocking; use from a worker thread.
class SdcpV1Session
{
public:
    // printer is what sdcp_discover() returned for host.
    SdcpV1Session(std::string host, SdcpV1Printer printer, unsigned short discovery_port = SDCP_DISCOVERY_PORT);
    // Asks the printer to disconnect from the broker.
    ~SdcpV1Session();
    SdcpV1Session(const SdcpV1Session&)            = delete;
    SdcpV1Session& operator=(const SdcpV1Session&) = delete;

    // Opens the broker and file server and has the printer connect to them.
    bool connect(std::chrono::milliseconds timeout = std::chrono::seconds(15));

    // Has the printer download the file at path as filename. progress gets bytes sent and the total; returning true cancels.
    using ProgressFn = std::function<bool(std::size_t sent, std::size_t total)>;
    bool upload(const std::string& path, const std::string& filename, const std::string& md5, const ProgressFn& progress);

    // Starts printing filename from the printer's storage.
    bool start_print(const std::string& filename);
    // Pause, Resume or Stop the running print.
    bool command(SdcpCommand command);

    SdcpV1Error error() const;
    // The printer's Ack code when error() is Refused.
    int ack() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Slic3r
