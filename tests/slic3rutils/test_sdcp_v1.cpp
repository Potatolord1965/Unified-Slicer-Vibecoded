#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>

#include "slic3r/Utils/SdcpStatus.hpp"
#include "slic3r/Utils/SdcpV1.hpp"

using namespace Slic3r;

namespace {

// A Saturn 3 Ultra's reply to M99999, as cassini documents it.
const std::string V1_DISCOVERY = R"({"Id":"0a69ee780fbd40d7bfb95b312250bf46","Data":{"Attributes":{"Name":"Saturn3Ultra",
"MachineName":"ELEGOO Saturn 3 Ultra","ProtocolVersion":"V1.0.0","FirmwareVersion":"V1.4.2","Resolution":"11520x5120",
"MainboardIP":"192.168.7.128","MainboardID":"ABCD1234ABCD1234","SDCPStatus":0,"LocalSDCPAddress":"tcp://LASTHOST:33288",
"SDCPAddress":"","Capabilities":["FILE_TRANSFER","PRINT_CONTROL"]},"Status":{"CurrentStatus":1,"PreviousStatus":0,
"PrintInfo":{"Status":3,"CurrentLayer":19,"TotalLayer":130,"CurrentTicks":0,"TotalTicks":0,"ErrorNumber":0,"Filename":"part.goo"},
"FileTransferInfo":{"Status":0,"DownloadOffset":0,"CheckOffset":0,"FileTotalSize":0,"Filename":""}}}})";

std::string status_message(int machine, int print, int transfer)
{
    return R"({"Id":"x","Data":{"Status":{"CurrentStatus":)" + std::to_string(machine) +
           R"(,"PrintInfo":{"Status":)" + std::to_string(print) +
           R"(,"CurrentLayer":5,"TotalLayer":10,"Filename":"a.goo"},"FileTransferInfo":{"Status":)" + std::to_string(transfer) +
           R"(,"DownloadOffset":100,"CheckOffset":0,"FileTotalSize":200,"Filename":"b.goo"}},"MainboardID":"M","TimeStamp":1}})";
}

} // namespace

TEST_CASE("SDCP discovery replies tell V1 from 3.0", "[SdcpV1]")
{
    SdcpV1Printer printer;
    REQUIRE(sdcp_parse_discovery(V1_DISCOVERY, printer) == SdcpProtocol::V1);
    CHECK(printer.id == "0a69ee780fbd40d7bfb95b312250bf46");
    CHECK(printer.mainboard_id == "ABCD1234ABCD1234");
    CHECK(printer.machine_name == "ELEGOO Saturn 3 Ultra");
    CHECK(printer.status.printing);
    CHECK_FALSE(printer.status.paused);
    CHECK(printer.status.progress() == 14);
    CHECK(printer.status.filename == "part.goo");

    SdcpV1Printer other;
    CHECK(sdcp_parse_discovery(R"({"Id":"x","Data":{"Name":"Saturn 4 Ultra","MainboardID":"M","ProtocolVersion":"V3.0.0"}})", other) ==
          SdcpProtocol::V3);
    CHECK(sdcp_parse_discovery("not json", other) == SdcpProtocol::Unknown);
    CHECK(sdcp_parse_discovery(R"({"Id":"x","Data":{"Attributes":{"Name":"no id"}}})", other) == SdcpProtocol::Unknown);
}

TEST_CASE("SDCP V1 status messages", "[SdcpV1]")
{
    SdcpStatus     status;
    SdcpV1Transfer transfer;
    REQUIRE(sdcp_v1_parse_status(status_message(1, 7, 2), status, &transfer));
    CHECK(status.printing);
    CHECK(status.paused);
    CHECK_FALSE(transfer.active);
    CHECK(transfer.status == SdcpV1Transfer::Complete);

    REQUIRE(sdcp_v1_parse_status(status_message(2, 0, 0), status, &transfer));
    CHECK_FALSE(status.printing);
    CHECK(status.busy);
    CHECK(transfer.active);
    CHECK(transfer.offset == 100);
    CHECK(transfer.total == 200);
    CHECK(transfer.filename == "b.goo");

    // Finished prints are not printing, whatever the machine state.
    REQUIRE(sdcp_v1_parse_status(status_message(0, 16, 0), status));
    CHECK_FALSE(status.printing);
    CHECK_FALSE(status.busy);
    REQUIRE(sdcp_v1_parse_status(status_message(1, 14, 0), status));
    CHECK_FALSE(status.printing);
    CHECK(status.busy);

    CHECK_FALSE(sdcp_v1_parse_status(R"({"Id":"x","Data":{"Cmd":1}})", status));
}

TEST_CASE("MQTT packets the SDCP V1 broker reads and writes", "[SdcpV1]")
{
    // A publish longer than 127 bytes needs two length bytes.
    const std::string payload(300, 'x');
    std::string       wire = mqtt_encode_publish("/sdcp/request/M", payload, 0x1234);
    CHECK(static_cast<unsigned char>(wire[0]) == 0x32);
    CHECK(static_cast<unsigned char>(wire[1]) == ((2 + 15 + 2 + 300) % 128 | 0x80));

    std::string buffer = wire.substr(0, 10);
    MqttPacket  packet;
    CHECK_FALSE(mqtt_take_packet(buffer, packet));
    buffer = wire + mqtt_encode(12, 0, {});
    REQUIRE(mqtt_take_packet(buffer, packet));
    std::string   topic, body;
    std::uint16_t id = 0;
    REQUIRE(mqtt_parse_publish(packet, topic, body, id));
    CHECK(topic == "/sdcp/request/M");
    CHECK(body == payload);
    CHECK(id == 0x1234);
    REQUIRE(mqtt_take_packet(buffer, packet));
    CHECK(packet.type == 12);
    CHECK(packet.body.empty());
    CHECK(buffer.empty());

    // QoS 0 has no packet identifier.
    std::string qos0 = mqtt_encode(3, 0, std::string("\0\x03/a/{}", 7));
    REQUIRE(mqtt_take_packet(qos0, packet));
    REQUIRE(mqtt_parse_publish(packet, topic, body, id));
    CHECK(topic == "/a/");
    CHECK(body == "{}");
    CHECK(id == 0);

    std::string bad("\x30\xff\xff\xff\xff\x01", 6);
    CHECK_THROWS_AS(mqtt_take_packet(bad, packet), std::runtime_error);
}
