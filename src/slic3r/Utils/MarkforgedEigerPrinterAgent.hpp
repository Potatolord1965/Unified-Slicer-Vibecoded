#pragma once

#include "IPrinterAgent.hpp"
#include "bambu_networking.hpp"

#include <memory>
#include <string>

#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

namespace Slic3r {

class ICloudServiceAgent;

// Markforged printers through the Eiger cloud API (see MarkforgedEiger.hpp).
//
// Discovery lists every printer of the Eiger organization whose keys the selected printer preset
// holds, else the saved ones. Connecting polls the chosen printer and translates its state, job,
// progress and layers into the Bambu-shaped push_status the Device tab reads. Eiger has no
// temperatures and no pause, resume, stop or G-code commands, so those are refused. Printing sends
// the plate as an STL to Eiger, which slices it and starts or queues the build on the printer.
class MarkforgedEigerPrinterAgent : public IPrinterAgent
{
public:
    static constexpr const char* AGENT_ID = "markforged_eiger";

    explicit MarkforgedEigerPrinterAgent(std::string log_dir);
    ~MarkforgedEigerPrinterAgent() override;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent>) override {}

    int send_message(std::string dev_id, std::string json_str, int qos, int flag) override;
    int connect_printer(const PrinterConnectionParams& params) override;
    int disconnect_printer() override;
    int send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag) override;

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

    // The Device tab's "print" JSON for an Eiger device (exposed for tests).
    static std::string    gcode_state(const nlohmann::json& device);
    static nlohmann::json status_payload(const nlohmann::json& device);

    // Shared with the worker threads, which may outlive the agent.
    struct State;

private:
    int send(const PrintParams& params, bool start, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn);

    std::shared_ptr<State> m_state;
};

// Writes the printable instances of a plate (0-based; -1 for the current one), placed as on the
// plate, to one binary STL: Eiger slices itself and takes STL only. UI thread only.
bool write_plate_stl(const boost::filesystem::path& stl, int plate_index, wxString& error);

} // namespace Slic3r
