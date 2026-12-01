#include "MarkforgedEigerPrinterAgent.hpp"

#include "IPrinterAgent.hpp"
#include "MarkforgedEiger.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/Format/STL.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>

namespace Slic3r {

using nlohmann::json;

namespace {

constexpr const char* AGENT_VERSION = "1.0.0";
constexpr auto        POLL_INTERVAL = std::chrono::seconds(10);

std::string str_of(const json& obj, const char* key)
{
    if (!obj.is_object() || !obj.contains(key) || obj[key].is_null())
        return {};
    return obj[key].is_string() ? obj[key].get<std::string>() : obj[key].dump();
}

double num_of(const json& obj, const char* key)
{
    return obj.is_object() && obj.contains(key) && obj[key].is_number() ? obj[key].get<double>() : 0;
}

const json& child(const json& obj, const char* key)
{
    static const json empty = json::object();
    return obj.is_object() && obj.contains(key) && obj[key].is_object() ? obj[key] : empty;
}

// "mf-<Eiger device id>" in the Device tab.
std::string device_id(const std::string& dev_id) { return boost::starts_with(dev_id, "mf-") ? dev_id.substr(3) : dev_id; }

bool is_online(const std::string& state) { return !(state.empty() || state == "Offline" || state == "Disabled" || state == "Unknown"); }

// The selected printer preset's keys, else the saved ones. UI thread only.
EigerKeys current_keys()
{
    const PresetBundle* bundle = GUI::wxGetApp().preset_bundle;
    return Eiger::keys_for(bundle ? &bundle->printers.get_edited_preset().config : nullptr);
}

} // namespace

bool write_plate_stl(const boost::filesystem::path& stl, int plate_index, wxString& error)
{
    GUI::Plater* plater = GUI::wxGetApp().plater();
    if (plater == nullptr) {
        error = _L("The plate has nothing to print.");
        return false;
    }
    GUI::PartPlateList& plates = plater->get_partplate_list();
    GUI::PartPlate*     plate  = plate_index >= 0 ? plates.get_plate(plate_index) : plates.get_curr_plate();
    Model&              model  = plater->model();
    TriangleMesh        all;
    for (size_t oi = 0; oi < model.objects.size(); ++oi) {
        const ModelObject* o   = model.objects[oi];
        const TriangleMesh raw = o->raw_mesh();
        for (size_t ii = 0; ii < o->instances.size(); ++ii) {
            if (!o->instances[ii]->printable || plate == nullptr || !plate->contain_instance(int(oi), int(ii)))
                continue;
            TriangleMesh m = raw;
            m.transform(o->instances[ii]->get_matrix());
            all.merge(m);
        }
    }
    if (all.empty()) {
        error = _L("The plate has nothing to print.");
        return false;
    }
    if (!store_stl(stl.string().c_str(), &all, true)) {
        error = _L("Could not write the plate for Eiger.");
        return false;
    }
    return true;
}

// --- Shared state -------------------------------------------------------------------------------

struct MarkforgedEigerPrinterAgent::State
{
    std::recursive_mutex mutex;
    EigerKeys            keys;
    std::string          selected;
    std::string          dev_id;
    uint64_t             poll_generation = 0;
    std::map<std::string, json> devices; // last listed, by Device tab id

    OnMsgArrivedFn        on_ssdp;
    OnPrinterConnectedFn  on_printer_connected;
    GetSubscribeFailureFn on_subscribe_failure;
    OnMessageFn           on_message;
    OnMessageFn           on_user_message;
    OnLocalConnectedFn    on_local_connect;
    OnMessageFn           on_local_message;
    QueueOnMainFn         queue_on_main;
    OnServerErrFn         on_server_err;

    // Wakes a sleeping poller when it is stopped.
    std::mutex              wait_mutex;
    std::condition_variable wait_cv;

    EigerKeys current_keys_copy()
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        return keys;
    }

    void post(std::function<void()> fn)
    {
        QueueOnMainFn queue;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            queue = queue_on_main;
        }
        if (queue)
            queue(std::move(fn));
        else
            fn();
    }

    void dispatch(const std::string& dev, const json& payload)
    {
        OnMessageFn fn;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            fn = on_local_message ? on_local_message : on_message;
        }
        if (fn)
            post([fn, dev, text = payload.dump()] { fn(dev, text); });
    }

    void local_connect(int status, const std::string& dev, const std::string& msg)
    {
        OnLocalConnectedFn fn;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            fn = on_local_connect;
        }
        if (fn)
            post([fn, status, dev, msg] { fn(status, dev, msg); });
    }

    bool stale(uint64_t generation)
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        return poll_generation != generation;
    }
};

// --- Agent ---------------------------------------------------------------------------------------

MarkforgedEigerPrinterAgent::MarkforgedEigerPrinterAgent(std::string /*log_dir*/) : m_state(std::make_shared<State>()) {}

MarkforgedEigerPrinterAgent::~MarkforgedEigerPrinterAgent() { disconnect_printer(); }

AgentInfo MarkforgedEigerPrinterAgent::get_agent_info_static()
{
    return AgentInfo{AGENT_ID, "Markforged (Eiger cloud)", AGENT_VERSION, "Markforged printers through the Eiger cloud API (status, queue, send)"};
}

#define SET_CALLBACK(name, member)                                                                                                         \
    {                                                                                                                                      \
        std::lock_guard<std::recursive_mutex> lock(m_state->mutex);                                                                        \
        m_state->member = std::move(name);                                                                                                 \
        return BAMBU_NETWORK_SUCCESS;                                                                                                      \
    }
int MarkforgedEigerPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn) SET_CALLBACK(fn, on_ssdp)
int MarkforgedEigerPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn) SET_CALLBACK(fn, on_printer_connected)
int MarkforgedEigerPrinterAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) SET_CALLBACK(fn, on_subscribe_failure)
int MarkforgedEigerPrinterAgent::set_on_message_fn(OnMessageFn fn) SET_CALLBACK(fn, on_message)
int MarkforgedEigerPrinterAgent::set_on_user_message_fn(OnMessageFn fn) SET_CALLBACK(fn, on_user_message)
int MarkforgedEigerPrinterAgent::set_on_local_connect_fn(OnLocalConnectedFn fn) SET_CALLBACK(fn, on_local_connect)
int MarkforgedEigerPrinterAgent::set_on_local_message_fn(OnMessageFn fn) SET_CALLBACK(fn, on_local_message)
int MarkforgedEigerPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn) SET_CALLBACK(fn, queue_on_main)
int MarkforgedEigerPrinterAgent::set_server_callback(OnServerErrFn fn) SET_CALLBACK(fn, on_server_err)
#undef SET_CALLBACK

std::string MarkforgedEigerPrinterAgent::get_user_selected_machine()
{
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    return m_state->selected;
}

int MarkforgedEigerPrinterAgent::set_user_selected_machine(std::string dev_id)
{
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    m_state->selected = std::move(dev_id);
    return BAMBU_NETWORK_SUCCESS;
}

// --- Discovery: every printer of the Eiger organization -------------------------------------------

bool MarkforgedEigerPrinterAgent::start_discovery(bool start, bool /*sending*/)
{
    if (!start)
        return true;
    const EigerKeys keys = current_keys();
    {
        std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
        m_state->keys = keys;
    }
    if (keys.empty())
        return true;
    std::shared_ptr<State> state = m_state;
    std::thread([state, keys] {
        std::vector<json> devices;
        try {
            devices = Eiger(keys).devices();
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "Markforged: device list failed: " << e.what();
            return;
        }
        OnMsgArrivedFn ssdp;
        {
            std::lock_guard<std::recursive_mutex> lock(state->mutex);
            ssdp = state->on_ssdp;
            for (const json& d : devices) {
                const std::string dev = "mf-" + str_of(d, "id");
                state->devices[dev]   = d;
                if (state->selected.empty())
                    state->selected = dev;
            }
        }
        if (!ssdp)
            return;
        for (const json& d : devices) {
            const std::string state_text = str_of(d, "state");
            const std::string name       = !str_of(d, "name").empty() ? str_of(d, "name") : !str_of(d, "device_type").empty() ? str_of(d, "device_type") : "Markforged";
            const json        info{{"dev_name", name},
                                   {"dev_id", "mf-" + str_of(d, "id")},
                                   {"dev_ip", ""},
                                   {"dev_type", str_of(d, "device_type")},
                                   {"dev_signal", "0"},
                                   {"connect_type", "cloud"},
                                   {"bind_state", "occupied"},
                                   {"sec_link", "secure"},
                                   {"ssdp_version", "v1"},
                                   {"online", is_online(state_text)},
                                   {"status", state_text},
                                   {"progress", int(num_of(child(d, "active_job"), "progress"))}};
            state->post([ssdp, text = info.dump()] { ssdp(text); });
        }
    }).detach();
    return true;
}

int MarkforgedEigerPrinterAgent::bind_detect(std::string, std::string, detectResult& detect)
{
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    const auto it       = m_state->devices.find(m_state->selected);
    const json d        = it == m_state->devices.end() ? json::object() : it->second;
    detect.dev_id       = m_state->selected;
    detect.model_id     = str_of(d, "device_type");
    detect.dev_name     = str_of(d, "name");
    detect.connect_type = "cloud";
    detect.bind_state   = "occupied";
    return BAMBU_NETWORK_SUCCESS;
}

// --- Connection = polling the printer -------------------------------------------------------------

int MarkforgedEigerPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    disconnect_printer();
    std::shared_ptr<State> state = m_state;
    std::string            dev;
    uint64_t               generation;
    {
        std::lock_guard<std::recursive_mutex> lock(state->mutex);
        if (!params.username.empty() && !params.password.empty())
            state->keys = {params.username, params.password};
        else if (state->keys.empty())
            state->keys = current_keys();
        dev = params.dev_id.empty() ? state->selected : params.dev_id;
        if (dev.empty() || state->keys.empty())
            return BAMBU_NETWORK_ERR_INVALID_HANDLE;
        state->dev_id = dev;
        generation    = ++state->poll_generation;
    }
    std::thread([state, dev, generation] {
        bool first = true;
        while (!state->stale(generation)) {
            try {
                const json d = Eiger(state->current_keys_copy()).device(device_id(dev));
                if (state->stale(generation))
                    break;
                if (first) {
                    first = false;
                    state->local_connect(ConnectStatusOk, dev, "0");
                    OnPrinterConnectedFn connected;
                    {
                        std::lock_guard<std::recursive_mutex> lock(state->mutex);
                        connected = state->on_printer_connected;
                    }
                    if (connected)
                        state->post([connected, dev] { connected(dev); });
                }
                state->dispatch(dev, status_payload(d));
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "Markforged: polling " << dev << " failed: " << e.what();
                if (state->stale(generation))
                    break;
                state->local_connect(first ? ConnectStatusFailed : ConnectStatusLost, dev, e.what());
                if (first)
                    return;
            }
            std::unique_lock<std::mutex> lock(state->wait_mutex);
            state->wait_cv.wait_for(lock, POLL_INTERVAL, [&] { return state->stale(generation); });
        }
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

int MarkforgedEigerPrinterAgent::disconnect_printer()
{
    {
        std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
        ++m_state->poll_generation;
    }
    std::lock_guard<std::mutex> lock(m_state->wait_mutex);
    m_state->wait_cv.notify_all();
    return BAMBU_NETWORK_SUCCESS;
}

// --- Commands from the Device tab ---------------------------------------------------------------

int MarkforgedEigerPrinterAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    return send_message_to_printer(std::move(dev_id), std::move(json_str), qos, flag);
}

int MarkforgedEigerPrinterAgent::send_message_to_printer(std::string dev_id, std::string json_str, int, int)
{
    const json msg = json::parse(json_str, nullptr, false);
    if (!msg.is_object())
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    if (str_of(child(msg, "info"), "command") == "get_version") {
        m_state->dispatch(dev_id, {{"info", {{"command", "get_version"}, {"result", "success"}, {"module", json::array()}}}});
        return BAMBU_NETWORK_SUCCESS;
    }
    const std::string cmd = str_of(child(msg, "print"), "command");
    if (cmd == "pushall") {
        std::shared_ptr<State> state = m_state;
        const EigerKeys        keys  = state->current_keys_copy();
        std::thread([state, keys, dev_id] {
            try {
                state->dispatch(dev_id, status_payload(Eiger(keys).device(device_id(dev_id))));
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "Markforged: refresh failed: " << e.what();
            }
        }).detach();
        return BAMBU_NETWORK_SUCCESS;
    }
    // Eiger's API has no pause, resume, stop, temperature or G-code commands.
    BOOST_LOG_TRIVIAL(info) << "Markforged: command '" << cmd << "' is not available through Eiger";
    return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
}

// --- Printing: plate -> STL -> Eiger part -> sliced -> build -> printer ---------------------------

int MarkforgedEigerPrinterAgent::send(const PrintParams& params, bool start, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    namespace fs = boost::filesystem;
    auto update  = [&](int stage, int code, const std::string& msg) {
        if (update_fn)
            update_fn(stage, code, msg);
    };
    std::shared_ptr<State> state = m_state;
    const EigerKeys        keys  = state->current_keys_copy();
    if (keys.empty()) {
        update(PrintingStageERROR, 0, _u8L("Enter your Eiger API keys first."));
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    std::string device = params.dev_id;
    if (device.empty()) {
        std::lock_guard<std::recursive_mutex> lock(state->mutex);
        device = state->dev_id;
    }

    // The plate's model, as an STL written on the UI thread (PrintParams counts plates from 1).
    boost::system::error_code ec;
    const fs::path stl = fs::temp_directory_path(ec) / fs::unique_path("eiger-%%%%%%%%.stl", ec);
    struct Cleanup
    {
        fs::path path;
        ~Cleanup()
        {
            boost::system::error_code e;
            fs::remove(path, e);
        }
    } cleanup{stl};
    update(PrintingStageCreate, 5, _u8L("Converting the plate for Eiger…"));
    auto     done = std::make_shared<std::pair<std::mutex, std::condition_variable>>();
    auto     result = std::make_shared<std::pair<int, wxString>>(-1, wxString());
    const int plate = params.plate_index - 1;
    state->post([done, result, stl, plate] {
        wxString error;
        const bool ok = write_plate_stl(stl, plate, error);
        std::lock_guard<std::mutex> lock(done->first);
        *result = {ok ? 1 : 0, error};
        done->second.notify_all();
    });
    {
        std::unique_lock<std::mutex> lock(done->first);
        if (!done->second.wait_for(lock, std::chrono::seconds(120), [&] { return result->first >= 0; }) || result->first == 0) {
            const std::string error = result->first < 0 ? _u8L("Could not write the plate for Eiger.") : result->second.utf8_string();
            update(PrintingStageERROR, 0, error);
            return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
        }
    }

    std::string title = !params.project_name.empty() ? params.project_name : !params.task_name.empty() ? params.task_name : "Unified Slicer part";
    std::replace(title.begin(), title.end(), '/', '_');
    std::replace(title.begin(), title.end(), '\\', '_');
    for (const char* ext : {".3mf", ".gcode"})
        if (boost::iends_with(title, ext))
            title.erase(title.size() - std::string(ext).size());

    try {
        const std::string outcome = Eiger(keys).run_job(stl, title, device_id(device), start ? "now" : "slice", Eiger::saved_settings_preset(),
                                                        [&](int percent, const std::string& status) {
                                                            if (cancel_fn && cancel_fn())
                                                                return false;
                                                            if (!status.empty())
                                                                update(percent < 90 ? PrintingStageUpload : PrintingStageSending, percent, status);
                                                            return true;
                                                        });
        update(PrintingStageFinished, 100, outcome);
        return BAMBU_NETWORK_SUCCESS;
    } catch (const std::exception& e) {
        if (cancel_fn && cancel_fn())
            return BAMBU_NETWORK_ERR_CANCELED;
        BOOST_LOG_TRIVIAL(error) << "Markforged: send failed: " << e.what();
        update(PrintingStageERROR, 0, e.what());
        return BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED;
    }
}

int MarkforgedEigerPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn)
{
    return send(params, true, std::move(update_fn), std::move(cancel_fn));
}

int MarkforgedEigerPrinterAgent::start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn)
{
    return send(params, true, std::move(update_fn), std::move(cancel_fn));
}

int MarkforgedEigerPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    return send(params, true, std::move(update_fn), std::move(cancel_fn));
}

int MarkforgedEigerPrinterAgent::start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn)
{
    // Send without printing: sliced and left in the Eiger library.
    return send(params, false, std::move(update_fn), std::move(cancel_fn));
}

int MarkforgedEigerPrinterAgent::start_sdcard_print(PrintParams, OnUpdateStatusFn, WasCancelledFn) { return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED; }

// --- Status translation -------------------------------------------------------------------------

std::string MarkforgedEigerPrinterAgent::gcode_state(const json& device)
{
    std::string state = str_of(device, "state");
    std::transform(state.begin(), state.end(), state.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (state == "printing") {
        std::string printing = str_of(child(device, "active_job"), "printing_state");
        std::transform(printing.begin(), printing.end(), printing.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return printing == "heating" || printing == "scanning" || printing == "calibrating" ? "PREPARE" : "RUNNING";
    }
    if (state == "print paused")
        return "PAUSE";
    if (state == "print finished")
        return "FINISH";
    if (state == "material jam" || state == "fiber jam" || state == "out of material" || state == "user action required")
        return "FAILED";
    return "IDLE";
}

json MarkforgedEigerPrinterAgent::status_payload(const json& device)
{
    json p{{"command", "push_status"}, {"msg", 0},          {"support_mqtt_alive", true}, {"mc_print_error_code", 0},
           {"print_error", 0},         {"sdcard", false},   {"home_flag", 0},             {"support_send_to_sd", true}};
    const std::string state = gcode_state(device);
    p["gcode_state"]        = state;
    p["mc_print_stage"]     = state == "RUNNING" ? 1 : state == "PAUSE" ? 2 : state == "FINISH" ? 3 : state == "FAILED" ? 4 : 0;
    const json& job         = child(device, "active_job");
    if (!job.empty()) {
        p["mc_percent"]        = int(num_of(job, "progress"));
        p["mc_remaining_time"] = int(num_of(job, "estimated_seconds_remaining") / 60);
        p["layer_num"]         = int(num_of(job, "current_layer"));
        p["total_layer_num"]   = int(num_of(job, "layer_count"));
        if (const std::string title = str_of(child(job, "build"), "title"); !title.empty()) {
            p["subtask_name"] = title;
            p["gcode_file"]   = title;
        }
    }
    // Eiger reports no temperatures; the loaded material shows where the AMS tray would.
    json eiger = json::object();
    for (const char* key : {"state", "device_type", "loaded_primary_material", "loaded_secondary_material", "ccs_primary_remaining", "queue_length",
                            "queue_estimated_time_seconds"})
        eiger[key] = device.is_object() && device.contains(key) ? device[key] : json();
    p["eiger"] = eiger;
    return {{"print", p},
            {"t_utc", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()}};
}

} // namespace Slic3r
