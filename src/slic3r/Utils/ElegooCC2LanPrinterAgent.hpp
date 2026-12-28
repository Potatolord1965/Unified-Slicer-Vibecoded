#pragma once

#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <map>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r {

class ICloudServiceAgent;

// An Elegoo Centauri Carbon 2 on the local network, the way Elegoo's open-source elegoo-link SDK
// talks to it:
//
//   HTTP GET  http://<ip>/system/info?X-Token=<access code>  -> serial number
//   MQTT      tcp://<ip>:1883, user "elegoo", password = access code (default 123456)
//               register  elegoo/<sn>/api_register {client_id, request_id}
//                         reply on elegoo/<sn>/<request_id>/register_response {"error": "ok"}
//               requests  elegoo/<sn>/<client_id>/api_request {id, method, params}
//               replies   elegoo/<sn>/<client_id>/api_response
//               pushes    elegoo/<sn>/api_status (method 6000 = status delta)
//   HTTP PUT  http://<ip>/upload in 1 MB chunks (Content-Range, X-File-Name, X-File-MD5, X-Token)
//
// The printer's status is merged and translated into the Bambu-shaped push_status the Device tab
// reads. The host and access code are the selected printer preset's print_host and
// printhost_apikey; one printer is listed, under the id "cc2-<host>".
class ElegooCC2LanPrinterAgent : public IPrinterAgent
{
public:
    static constexpr const char* AGENT_ID = "elegoo_cc2";

    explicit ElegooCC2LanPrinterAgent(std::string log_dir);
    ~ElegooCC2LanPrinterAgent() override;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent>) override {}

    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    int connect_printer(const PrinterConnectionParams& params) override;
    int disconnect_printer() override;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;

    int command_go_home(std::string dev_id, bool is_printing, bool supports_mqtt_homing, int sequence_id, bool lan_mode) override;
    int command_set_bed(std::string dev_id, int temp, bool supports_mqtt_bed_ctrl, int sequence_id, bool lan_mode) override;
    int command_set_nozzle(std::string dev_id, int temp, int sequence_id, bool lan_mode) override;

    bool start_discovery(bool start, bool sending) override;
    int  bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect) override;
    int  set_server_callback(OnServerErrFn fn) override;

    std::string get_user_selected_machine() override;
    int         set_user_selected_machine(std::string dev_id) override;

    int start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn) override;
    int start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;
    int start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn) override;

    int set_on_ssdp_msg_fn(OnMsgArrivedFn fn) override;
    int set_on_printer_connected_fn(OnPrinterConnectedFn fn) override;
    int set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) override;
    int set_on_message_fn(OnMessageFn fn) override;
    int set_on_user_message_fn(OnMessageFn fn) override;
    int set_on_local_connect_fn(OnLocalConnectedFn fn) override;
    int set_on_local_message_fn(OnMessageFn fn) override;
    int set_queue_on_main_fn(QueueOnMainFn fn) override;

    // The Device tab's "print" JSON for a CC2 status object (exposed for tests).
    static std::string    gcode_state(const nlohmann::json& status);
    static nlohmann::json status_payload(const nlohmann::json& status);

    // The serial number of the CC2 at `host` (a print_host value), asked over the LAN and
    // remembered per host, so a printer set up by address can be matched with the same printer on
    // an Elegoo account. A printer that does not answer keeps its last known serial; empty when none
    // is known or another device answers there. Blocks on a cache miss; an unanswered ask is not
    // repeated for a minute. Any thread.
    static std::string lan_serial(const std::string& host, const std::string& access_code);
    // The remembered serial only; never blocks.
    static std::string cached_lan_serial(const std::string& host);
    // Every known serial by host, and putting back those saved in an earlier session. A serial put
    // back is asked again at the next lan_serial(). Any thread.
    static std::map<std::string, std::string> known_lan_serials();
    static void                               restore_lan_serials(const std::map<std::string, std::string>& serials);

    struct StartOptions
    {
        bool timelapse{false};
        bool bed_leveling{false};
        char plate_side{'A'}; // 'A' or 'B'
    };
    // Starts printing a file already uploaded to the CC2 at `host` (a print_host value), over a
    // connection of its own. False with `error` when the printer is busy, unreachable or refuses.
    // Blocking.
    static bool start_uploaded_file(const std::string& host, const std::string& access_code, const std::string& filename,
                                    const StartOptions& options, std::string& error);
    // The start request's parameters.
    static nlohmann::json start_params(const std::string& filename, const StartOptions& options);

    // The address of the printer a preset is set up for; empty when that is not an Elegoo FDM printer.
    static std::string host_of_preset(const DynamicPrintConfig& config);

    // The host in this agent's printer id ("cc2-<host>"); empty for any other id.
    static std::string host_of_dev_id(const std::string& dev_id);
    static std::string dev_id_of_host(const std::string& host);

    // Shared with the worker threads, which may outlive the agent.
    struct State;

private:
    int upload_and_print(const PrintParams& params, bool start, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);

    std::shared_ptr<State> m_state;
};

} // namespace Slic3r
