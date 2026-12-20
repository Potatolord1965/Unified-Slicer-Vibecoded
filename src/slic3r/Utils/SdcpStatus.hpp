#pragma once

#include <chrono>
#include <string>

namespace Slic3r {

// What a printer speaking Elegoo's SDCP protocol (Saturn and Mars resin printers) reports about itself.
// The protocol versions number their states differently; both are read into this.
struct SdcpStatus
{
    bool        printing{false};
    bool        paused{false};
    bool        busy{false};          // transferring or checking a file, or running a test
    int         current_layer{0};
    int         total_layers{0};
    std::string filename;

    // 0..100 while a print runs, -1 otherwise.
    int progress() const;
};

// Asks the printer at host for its status: over UDP for an SDCP V1 printer (see SdcpV1.hpp), else over the
// SDCP 3.0 websocket on port 3030. False when it does not answer within the timeout.
bool sdcp_query_status(const std::string& host, SdcpStatus& out, std::chrono::milliseconds timeout);

// The print job commands of SDCP.
enum class SdcpCommand { Pause = 129, Stop = 130, Resume = 131 };

// Sends a print job command to the printer at host; true when the printer accepts it within the timeout.
// An SDCP V1 printer has to connect to a broker first, which has timeouts of its own.
bool sdcp_send_command(const std::string& host, SdcpCommand command, std::chrono::milliseconds timeout);

// Reads a status message pushed by the printer; false when the message is not one.
bool sdcp_parse_status(const std::string& message, SdcpStatus& out);

} // namespace Slic3r
