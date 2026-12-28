#include "ElegooCC2LanPrinterAgent.hpp"

#include "Http.hpp"
#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "SnapmakerMqtt.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <ios>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>

namespace Slic3r {

using nlohmann::json;
namespace net  = boost::asio;
namespace Mqtt = SnapmakerMqtt;
using tcp      = boost::asio::ip::tcp;

namespace {

constexpr const char* AGENT_VERSION       = "1.0.0";
constexpr const char* DEFAULT_ACCESS_CODE = "123456";
constexpr const char* MODEL_NAME          = "Centauri Carbon 2";
constexpr int         MQTT_PORT           = 1883;
constexpr int         KEEP_ALIVE_S        = 30;
constexpr size_t      UPLOAD_CHUNK        = 1 << 20;

// Printer API methods (elegoo-link).
enum Method : int {
    M_ATTRIBUTES  = 1001,
    M_STATUS      = 1002,
    M_START       = 1020,
    M_PAUSE       = 1021,
    M_STOP        = 1022,
    M_RESUME      = 1023,
    M_HOME        = 1026,
    M_TEMPERATURE = 1028,
    M_STATUS_PUSH = 6000,
    M_ATTR_PUSH   = 6008,
};

void deep_merge(json& dst, const json& src)
{
    for (auto it = src.begin(); it != src.end(); ++it) {
        if (it.value().is_object() && dst.contains(it.key()) && dst[it.key()].is_object())
            deep_merge(dst[it.key()], it.value());
        else
            dst[it.key()] = it.value();
    }
}

// "http://192.168.1.5:80/x" -> "192.168.1.5"
std::string host_only(std::string host)
{
    boost::algorithm::trim(host);
    if (const auto scheme = host.find("://"); scheme != std::string::npos)
        host.erase(0, scheme + 3);
    if (const auto slash = host.find('/'); slash != std::string::npos)
        host.erase(slash);
    if (const auto colon = host.find(':'); colon != std::string::npos)
        host.erase(colon);
    return host;
}

constexpr const char* DEV_ID_PREFIX = "cc2-";

std::string dev_id_for(const std::string& host) { return DEV_ID_PREFIX + host_only(host); }

std::string trim_quotes(std::string s)
{
    while (!s.empty() && (s.front() == '"' || s.front() == ' '))
        s.erase(s.begin());
    while (!s.empty() && (s.back() == '"' || s.back() == ' '))
        s.pop_back();
    return s;
}

double num(const json& obj, const char* key)
{
    if (!obj.is_object() || !obj.contains(key))
        return 0;
    const json& v = obj[key];
    return v.is_number() ? v.get<double>() : 0;
}

const json& child(const json& obj, const char* key)
{
    static const json empty = json::object();
    return obj.is_object() && obj.contains(key) && obj[key].is_object() ? obj[key] : empty;
}

struct PresetHost
{
    std::string host;
    std::string code;
    std::string model;
};

// The selected printer preset's host, access code and model. UI thread only.
PresetHost read_preset_host()
{
    PresetHost out;
    out.model = MODEL_NAME;
    if (!GUI::wxGetApp().preset_bundle)
        return out;
    const DynamicPrintConfig& cfg = GUI::wxGetApp().preset_bundle->printers.get_edited_preset().config;
    auto str = [&cfg](const char* key) { return cfg.has(key) ? trim_quotes(cfg.opt_string(key)) : std::string(); };
    // Only an Elegoo FDM printer's address: any other print host is not this agent's.
    out.host = ElegooCC2LanPrinterAgent::host_of_preset(cfg);
    out.code = str("printhost_apikey");
    if (std::string model = str("printer_model"); !model.empty())
        out.model = model;
    return out;
}

// --- MQTT over plain TCP ------------------------------------------------------------------------

// A QoS 0 MQTT 3.1.1 session over plain TCP, all I/O on one io_context thread. The packet encoding
// is SnapmakerMqtt's.
class MqttSession
{
public:
    using OnMessage = std::function<void(const std::string& topic, const std::string& payload)>;
    using OnLost    = std::function<void()>;

    MqttSession(OnMessage on_message, OnLost on_lost)
        : m_on_message(std::move(on_message)), m_on_lost(std::move(on_lost)), m_socket(m_io), m_ping(m_io), m_idle(m_io)
    {}
    ~MqttSession() { close(); }

    // Connects and waits for the CONNACK. Blocking, on the calling thread.
    bool connect(const std::string& host, int port, const std::string& client_id, const std::string& user, const std::string& password,
                 std::chrono::milliseconds timeout, std::string& error)
    {
        boost::system::error_code ec;
        tcp::resolver             resolver(m_io);
        bool                      done = false;
        resolver.async_resolve(host, std::to_string(port), [&](const boost::system::error_code& e, tcp::resolver::results_type results) {
            if (e) {
                ec   = e;
                done = true;
                return;
            }
            net::async_connect(m_socket, results, [&](const boost::system::error_code& e2, const tcp::endpoint&) {
                ec   = e2;
                done = true;
            });
        });
        if (!run_until(done, timeout) || ec) {
            error = ec ? ec.message() : _u8L("The printer did not answer.");
            return false;
        }
        const std::string connect = Mqtt::encode_connect(client_id, KEEP_ALIVE_S, user, password);
        net::write(m_socket, net::buffer(connect), ec);
        if (ec) {
            error = ec.message();
            return false;
        }
        // Read until the CONNACK is complete.
        Mqtt::Packet packet;
        bool         got = false;
        std::function<void()> read_more = [&]() {
            m_socket.async_read_some(net::buffer(m_chunk), [&](const boost::system::error_code& e, size_t n) {
                if (e) {
                    ec  = e;
                    got = true;
                    return;
                }
                m_rx.append(m_chunk.data(), n);
                const int r = Mqtt::take_packet(m_rx, packet);
                if (r == 0)
                    read_more();
                else
                    got = true;
            });
        };
        read_more();
        if (!run_until(got, timeout) || ec) {
            error = ec ? ec.message() : _u8L("The printer did not answer.");
            return false;
        }
        if (packet.type != 2 || packet.body.size() < 2 || packet.body[1] != 0) {
            error = _u8L("The printer refused the connection. Check the access code.");
            return false;
        }
        // From here on the session runs on its own thread.
        m_io.restart();
        m_work.emplace(net::make_work_guard(m_io));
        m_alive = true;
        read_loop();
        ping_loop();
        reset_idle();
        m_thread = std::thread([this] { m_io.run(); });
        return true;
    }

    void subscribe(const std::vector<std::string>& topics)
    {
        for (const std::string& topic : topics) {
            m_packet_id = uint16_t(m_packet_id % 65535 + 1);
            send(Mqtt::encode_subscribe(m_packet_id, topic, 0));
        }
    }

    bool publish(const std::string& topic, const std::string& payload)
    {
        if (!m_alive)
            return false;
        send(Mqtt::encode_publish(topic, payload, 0, 0));
        return true;
    }

    // Ends the session without reporting it lost. Not from the session's own thread.
    void close()
    {
        const bool was_alive = m_alive.exchange(false);
        if (m_thread.joinable()) {
            net::post(m_io, [this, was_alive] {
                boost::system::error_code ec;
                if (was_alive && m_socket.is_open())
                    net::write(m_socket, net::buffer(std::string("\xe0\x00", 2)), ec); // DISCONNECT
                shutdown();
            });
            m_work.reset();
            if (m_thread.get_id() != std::this_thread::get_id())
                m_thread.join();
            else
                m_thread.detach();
        } else {
            shutdown();
        }
    }

private:
    // Runs the io_context until `flag` is set or the timeout passes. Before the session thread starts.
    bool run_until(bool& flag, std::chrono::milliseconds timeout)
    {
        m_io.restart();
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!flag && std::chrono::steady_clock::now() < deadline) {
            m_io.run_for(std::chrono::milliseconds(50));
            if (m_io.stopped())
                m_io.restart();
        }
        if (!flag) {
            boost::system::error_code ec;
            m_socket.close(ec);
            m_io.restart();
            m_io.poll(); // completes the cancelled handlers, which still reference the caller's locals
        }
        return flag;
    }

    void shutdown()
    {
        boost::system::error_code ec;
        m_ping.cancel();
        m_idle.cancel();
        m_socket.close(ec);
    }

    void lost()
    {
        if (m_alive.exchange(false)) {
            shutdown();
            if (m_on_lost)
                m_on_lost();
        }
    }

    void send(std::string packet)
    {
        net::post(m_io, [this, packet = std::move(packet)]() mutable {
            m_tx.push_back(std::move(packet));
            if (m_tx.size() == 1)
                write_next();
        });
    }

    void write_next()
    {
        if (m_tx.empty() || !m_socket.is_open())
            return;
        net::async_write(m_socket, net::buffer(m_tx.front()), [this](const boost::system::error_code& ec, size_t) {
            if (ec) {
                m_tx.clear();
                lost();
                return;
            }
            m_tx.pop_front();
            write_next();
        });
    }

    void read_loop()
    {
        // Whatever arrived after the CONNACK is handled first.
        handle_buffer();
        m_socket.async_read_some(net::buffer(m_chunk), [this](const boost::system::error_code& ec, size_t n) {
            if (ec) {
                if (ec != net::error::operation_aborted)
                    BOOST_LOG_TRIVIAL(info) << "Elegoo CC2: MQTT connection ended: " << ec.message();
                lost();
                return;
            }
            m_rx.append(m_chunk.data(), n);
            reset_idle();
            read_loop();
        });
    }

    void handle_buffer()
    {
        Mqtt::Packet packet;
        int          r;
        while ((r = Mqtt::take_packet(m_rx, packet)) == 1) {
            if (packet.type != 3 || packet.body.size() < 2) // PUBLISH
                continue;
            const size_t tlen = (uint8_t(packet.body[0]) << 8) | uint8_t(packet.body[1]);
            if (packet.body.size() < 2 + tlen)
                continue;
            size_t pos = 2 + tlen;
            if ((packet.flags >> 1) & 0x03)
                pos += 2; // packet id for QoS > 0
            if (pos > packet.body.size())
                continue;
            if (m_on_message)
                m_on_message(packet.body.substr(2, tlen), packet.body.substr(pos));
        }
        if (r < 0) {
            BOOST_LOG_TRIVIAL(warning) << "Elegoo CC2: malformed MQTT data";
            m_rx.clear();
            net::post(m_io, [this] { lost(); });
        }
    }

    void ping_loop()
    {
        m_ping.expires_after(std::chrono::seconds(KEEP_ALIVE_S / 2));
        m_ping.async_wait([this](const boost::system::error_code& ec) {
            if (ec || !m_alive)
                return;
            m_tx.push_back(std::string("\xc0\x00", 2)); // PINGREQ
            if (m_tx.size() == 1)
                write_next();
            ping_loop();
        });
    }

    // The broker answers every ping, so a silence twice the keep-alive means the printer is gone.
    void reset_idle()
    {
        m_idle.expires_after(std::chrono::seconds(KEEP_ALIVE_S * 2));
        m_idle.async_wait([this](const boost::system::error_code& ec) {
            if (!ec)
                lost();
        });
    }

    OnMessage m_on_message;
    OnLost    m_on_lost;

    net::io_context                                                       m_io;
    std::optional<net::executor_work_guard<net::io_context::executor_type>> m_work;
    tcp::socket                                                           m_socket;
    net::steady_timer                                                     m_ping;
    net::steady_timer                                                     m_idle;
    std::thread                                                           m_thread;
    std::array<char, 4096>                                                m_chunk{};
    std::string                                                           m_rx;
    std::deque<std::string>                                               m_tx;
    std::atomic<bool>                                                     m_alive{false};
    uint16_t                                                              m_packet_id{0};
};

// --- One printer session -------------------------------------------------------------------------

class Cc2Session
{
public:
    using OnStatus = std::function<void(const json& status, const json& attributes)>;

    Cc2Session(std::string host, std::string code, OnStatus on_status, std::function<void()> on_lost)
        : m_host(host_only(host)), m_code(code.empty() ? DEFAULT_ACCESS_CODE : std::move(code)), m_on_status(std::move(on_status)), m_on_lost(std::move(on_lost))
    {
        std::random_device rd;
        m_client_id  = "1_PC_" + std::to_string(1000 + rd() % 9000);
        m_request_id = m_client_id + "_req";
    }
    ~Cc2Session() { close(); }

    const std::string& host() const { return m_host; }
    const std::string& code() const { return m_code; }
    const std::string& serial() const { return m_sn; }
    // Whether anything answered the last fetch_serial(), and whether it refused the access code.
    bool               answered() const { return m_http_status != 0; }
    bool               refused() const { return m_http_status == 401; }

    json attributes() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_attributes;
    }
    json status() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_status;
    }

    bool fetch_serial(std::string& error)
    {
        std::string body;
        unsigned    status = 0;
        Http::get("http://" + m_host + "/system/info?X-Token=" + Http::url_encode(m_code))
            .header("X-Token", m_code)
            .header("Accept", "application/json")
            .timeout_connect(6)
            .timeout_max(10)
            .on_complete([&](std::string b, unsigned s) {
                body   = std::move(b);
                status = s;
            })
            .on_error([&](std::string b, std::string err, unsigned s) {
                body   = std::move(b);
                status = s;
                error  = err;
            })
            .perform_sync();
        m_http_status = status;
        if (status == 401) {
            error = _u8L("The printer rejected the access code.");
            return false;
        }
        const json data = json::parse(body, nullptr, false);
        if (!data.is_object()) {
            if (error.empty())
                error = _u8L("The printer did not answer.");
            return false;
        }
        if (data.contains("error_code") && data["error_code"].is_number() && data["error_code"].get<int>() != 0) {
            error = "Printer error " + data["error_code"].dump();
            return false;
        }
        m_sn = child(data, "system_info").value("sn", "");
        if (m_sn.empty()) {
            error = _u8L("The printer did not report a serial number.");
            return false;
        }
        error.clear();
        return true;
    }

    bool connect(std::string& error)
    {
        if (m_sn.empty() && !fetch_serial(error))
            return false;
        m_mqtt = std::make_unique<MqttSession>([this](const std::string& t, const std::string& p) { on_message(t, p); },
                                               [this] {
                                                   if (m_on_lost)
                                                       m_on_lost();
                                               });
        if (!m_mqtt->connect(m_host, MQTT_PORT, m_client_id, "elegoo", m_code, std::chrono::seconds(8), error))
            return false;
        const std::string base = "elegoo/" + m_sn + "/";
        m_mqtt->subscribe({base + m_client_id + "/api_response", base + "api_status", base + m_request_id + "/register_response"});
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_registered = false;
            m_register_error.clear();
        }
        m_mqtt->publish(base + "api_register", json{{"client_id", m_client_id}, {"request_id", m_request_id}}.dump());
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (!m_cv.wait_for(lock, std::chrono::seconds(8), [this] { return m_registered || !m_register_error.empty(); }) || !m_registered) {
                error = m_register_error.empty() ? _u8L("The printer did not answer the registration.") : m_register_error;
                lock.unlock();
                close();
                return false;
            }
        }
        request(M_ATTRIBUTES, json::object(), std::chrono::seconds(5));
        const std::optional<json> full = request(M_STATUS, json::object(), std::chrono::seconds(5));
        if (full && full->is_object()) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_status = *full;
            }
            if (m_on_status)
                m_on_status(status(), attributes());
        }
        return true;
    }

    void close()
    {
        if (m_mqtt)
            m_mqtt->close();
    }

    // Sends a request. With a wait, returns the reply's result (or the whole reply) once it arrives;
    // without one, returns an empty object once sent.
    std::optional<json> request(int method, const json& params, std::chrono::milliseconds wait = std::chrono::milliseconds(0))
    {
        if (!m_mqtt)
            return std::nullopt;
        int id;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            id = m_next_id++;
            if (wait.count() > 0)
                m_pending[id] = std::nullopt;
        }
        const std::string topic = "elegoo/" + m_sn + "/" + m_client_id + "/api_request";
        if (!m_mqtt->publish(topic, json{{"id", id}, {"method", method}, {"params", params}}.dump())) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pending.erase(id);
            return std::nullopt;
        }
        if (wait.count() <= 0)
            return json::object();
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait_for(lock, wait, [this, id] { return m_pending[id].has_value(); });
        std::optional<json> result = m_pending[id];
        m_pending.erase(id);
        return result;
    }

    // Replaces the status with a full one (pushall).
    void set_status(const json& status)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status = status;
    }

private:
    void on_message(const std::string& topic, const std::string& payload)
    {
        const json msg = json::parse(payload, nullptr, false);
        if (!msg.is_object())
            return;
        if (boost::ends_with(topic, "/register_response")) {
            std::lock_guard<std::mutex> lock(m_mutex);
            const std::string err = msg.contains("error") && msg["error"].is_string() ? msg["error"].get<std::string>() : "unknown";
            if (msg.value("client_id", "") == m_client_id && err == "ok")
                m_registered = true;
            else if (err.find("too many") != std::string::npos)
                m_register_error = _u8L("The printer already has too many clients connected.");
            else
                m_register_error = _u8L("The printer refused the connection.") + " (" + err + ")";
            m_cv.notify_all();
            return;
        }
        const int   method = msg.contains("method") && msg["method"].is_number_integer() ? msg["method"].get<int>() : 0;
        const json& result = msg.contains("result") ? msg["result"] : json();
        if (method == M_STATUS_PUSH && result.is_object()) {
            json status, attributes;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                deep_merge(m_status, result);
                status     = m_status;
                attributes = m_attributes;
            }
            if (m_on_status)
                m_on_status(status, attributes);
            return;
        }
        if (method == M_ATTR_PUSH && result.is_object()) {
            std::lock_guard<std::mutex> lock(m_mutex);
            deep_merge(m_attributes, result);
            return;
        }
        if (msg.contains("id") && msg["id"].is_number_integer()) {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (method == M_ATTRIBUTES && result.is_object())
                m_attributes = result;
            auto it = m_pending.find(msg["id"].get<int>());
            if (it != m_pending.end()) {
                it->second = result.is_null() ? msg : result;
                m_cv.notify_all();
            }
        }
    }

    std::string           m_host;
    std::string           m_code;
    OnStatus              m_on_status;
    std::function<void()> m_on_lost;
    std::string           m_client_id;
    std::string           m_request_id;
    std::string           m_sn;
    unsigned              m_http_status{0}; // of the last fetch_serial()

    mutable std::mutex                     m_mutex;
    std::condition_variable                m_cv;
    json                                   m_status     = json::object();
    json                                   m_attributes = json::object();
    int                                    m_next_id    = 1;
    std::map<int, std::optional<json>>     m_pending;
    bool                                   m_registered = false;
    std::string                            m_register_error;
    std::unique_ptr<MqttSession>           m_mqtt;
};

std::string md5_of_file(std::string path)
{
    std::string md5;
    bbl_calc_md5(path, md5);
    boost::algorithm::to_lower(md5);
    return md5;
}

} // namespace

// --- Shared state -------------------------------------------------------------------------------

struct ElegooCC2LanPrinterAgent::State : std::enable_shared_from_this<ElegooCC2LanPrinterAgent::State>
{
    std::recursive_mutex        mutex;
    std::shared_ptr<Cc2Session> session;
    uint64_t                    generation = 0;
    std::string                 dev_id;
    std::string                 selected;
    std::string                 version;
    std::string                 last_state;
    std::chrono::steady_clock::time_point last_emit;

    OnMsgArrivedFn        on_ssdp;
    OnPrinterConnectedFn  on_printer_connected;
    GetSubscribeFailureFn on_subscribe_failure;
    OnMessageFn           on_message;
    OnMessageFn           on_user_message;
    OnLocalConnectedFn    on_local_connect;
    OnMessageFn           on_local_message;
    QueueOnMainFn         queue_on_main;
    OnServerErrFn         on_server_err;

    std::shared_ptr<Cc2Session> current()
    {
        std::lock_guard<std::recursive_mutex> lock(mutex);
        return session;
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

    void dispatch(const json& payload)
    {
        OnMessageFn fn;
        std::string dev;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            fn  = on_local_message ? on_local_message : on_message;
            dev = dev_id;
        }
        if (fn)
            post([fn, dev, text = payload.dump()] { fn(dev, text); });
    }

    void local_connect(int state, const std::string& msg)
    {
        OnLocalConnectedFn fn;
        std::string        dev;
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            fn  = on_local_connect;
            dev = dev_id;
        }
        if (fn)
            post([fn, state, dev, msg] { fn(state, dev, msg); });
    }

    void on_status(const json& status)
    {
        const json        payload = status_payload(status);
        const std::string state   = payload["print"].value("gcode_state", "");
        const auto        now     = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::recursive_mutex> lock(mutex);
            if (state == last_state && now - last_emit < std::chrono::seconds(1))
                return;
            last_state = state;
            last_emit  = now;
        }
        dispatch(payload);
    }
};

// --- Agent ---------------------------------------------------------------------------------------

ElegooCC2LanPrinterAgent::ElegooCC2LanPrinterAgent(std::string /*log_dir*/) : m_state(std::make_shared<State>()) {}

ElegooCC2LanPrinterAgent::~ElegooCC2LanPrinterAgent() { disconnect_printer(); }

AgentInfo ElegooCC2LanPrinterAgent::get_agent_info_static()
{
    return AgentInfo{AGENT_ID, "Elegoo CC2 (LAN)", AGENT_VERSION, "Elegoo Centauri Carbon 2 over the local network (MQTT + HTTP)"};
}

#define SET_CALLBACK(name, member)                                                                                                         \
    {                                                                                                                                      \
        std::lock_guard<std::recursive_mutex> lock(m_state->mutex);                                                                        \
        m_state->member = std::move(name);                                                                                                 \
        return BAMBU_NETWORK_SUCCESS;                                                                                                      \
    }
int ElegooCC2LanPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn) SET_CALLBACK(fn, on_ssdp)
int ElegooCC2LanPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn) SET_CALLBACK(fn, on_printer_connected)
int ElegooCC2LanPrinterAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn) SET_CALLBACK(fn, on_subscribe_failure)
int ElegooCC2LanPrinterAgent::set_on_message_fn(OnMessageFn fn) SET_CALLBACK(fn, on_message)
int ElegooCC2LanPrinterAgent::set_on_user_message_fn(OnMessageFn fn) SET_CALLBACK(fn, on_user_message)
int ElegooCC2LanPrinterAgent::set_on_local_connect_fn(OnLocalConnectedFn fn) SET_CALLBACK(fn, on_local_connect)
int ElegooCC2LanPrinterAgent::set_on_local_message_fn(OnMessageFn fn) SET_CALLBACK(fn, on_local_message)
int ElegooCC2LanPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn) SET_CALLBACK(fn, queue_on_main)
int ElegooCC2LanPrinterAgent::set_server_callback(OnServerErrFn fn) SET_CALLBACK(fn, on_server_err)
#undef SET_CALLBACK

std::string ElegooCC2LanPrinterAgent::get_user_selected_machine()
{
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    return m_state->selected;
}

int ElegooCC2LanPrinterAgent::set_user_selected_machine(std::string dev_id)
{
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    m_state->selected = std::move(dev_id);
    return BAMBU_NETWORK_SUCCESS;
}

// --- Discovery: the printer set in the selected preset --------------------------------------------

bool ElegooCC2LanPrinterAgent::start_discovery(bool start, bool /*sending*/)
{
    if (!start)
        return true;
    const PresetHost preset = read_preset_host();
    OnMsgArrivedFn   ssdp;
    {
        std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
        ssdp = m_state->on_ssdp;
    }
    if (preset.host.empty())
        return true;
    const std::string dev = dev_id_for(preset.host);
    if (ssdp) {
        const json info{{"dev_name", preset.model}, {"dev_id", dev},           {"dev_ip", host_only(preset.host)},
                        {"dev_type", preset.model}, {"dev_signal", "0"},       {"connect_type", "lan"},
                        {"bind_state", "free"},     {"sec_link", "secure"},    {"ssdp_version", "v1"}};
        ssdp(info.dump());
    }
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    if (m_state->selected.empty())
        m_state->selected = dev;
    return true;
}

// --- Serial lookup by address ------------------------------------------------------------------

namespace {

struct LanSerial
{
    std::string                           serial;
    std::chrono::steady_clock::time_point ask_again; // the serial holds without asking until then
};

std::mutex                       s_lan_serials_mutex;
std::map<std::string, LanSerial> s_lan_serials; // host -> last answer, guarded by s_lan_serials_mutex

} // namespace

std::string ElegooCC2LanPrinterAgent::cached_lan_serial(const std::string& host)
{
    std::lock_guard<std::mutex> lock(s_lan_serials_mutex);
    auto                        it = s_lan_serials.find(host_only(host));
    return it == s_lan_serials.end() ? std::string() : it->second.serial;
}

std::string ElegooCC2LanPrinterAgent::lan_serial(const std::string& host, const std::string& access_code)
{
    const std::string key = host_only(host);
    if (key.empty())
        return {};
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(s_lan_serials_mutex);
        auto                        it = s_lan_serials.find(key);
        if (it != s_lan_serials.end() && now < it->second.ask_again)
            return it->second.serial;
    }
    Cc2Session  session(key, trim_quotes(access_code), nullptr, nullptr);
    std::string error;
    const bool  found = session.fetch_serial(error);

    std::lock_guard<std::mutex> lock(s_lan_serials_mutex);
    LanSerial&                  known = s_lan_serials[key];
    if (found)
        known.serial = session.serial();
    else if (session.answered() && !session.refused())
        known.serial.clear(); // another device has the address now
    // A known serial is asked again now and then: the address may go to another device.
    known.ask_again = now + (found ? std::chrono::minutes(10) : std::chrono::minutes(1));
    return known.serial;
}

std::map<std::string, std::string> ElegooCC2LanPrinterAgent::known_lan_serials()
{
    std::lock_guard<std::mutex>        lock(s_lan_serials_mutex);
    std::map<std::string, std::string> out;
    for (const auto& [host, known] : s_lan_serials)
        if (!known.serial.empty())
            out.emplace(host, known.serial);
    return out;
}

void ElegooCC2LanPrinterAgent::restore_lan_serials(const std::map<std::string, std::string>& serials)
{
    const auto                  now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(s_lan_serials_mutex);
    for (const auto& [host, serial] : serials)
        if (!host.empty() && !serial.empty())
            s_lan_serials.emplace(host, LanSerial{serial, now});
}

std::string ElegooCC2LanPrinterAgent::host_of_preset(const DynamicPrintConfig& config)
{
    const auto  str       = [&config](const char* key) { return config.has(key) ? config.opt_string(key) : std::string(); };
    const auto* host_type = config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    if (str("printer_agent") != AGENT_ID &&
        (host_type == nullptr || host_type->value != htElegooLink || Preset::printer_technology(config) != ptFFF))
        return {};
    return host_only(str("print_host"));
}

std::string ElegooCC2LanPrinterAgent::dev_id_of_host(const std::string& host) { return dev_id_for(host); }

std::string ElegooCC2LanPrinterAgent::host_of_dev_id(const std::string& dev_id)
{
    return boost::starts_with(dev_id, DEV_ID_PREFIX) ? dev_id.substr(std::char_traits<char>::length(DEV_ID_PREFIX)) : std::string();
}

int ElegooCC2LanPrinterAgent::bind_detect(std::string dev_ip, std::string /*sec_link*/, detectResult& detect)
{
    std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
    detect.dev_id       = m_state->dev_id.empty() ? dev_id_for(dev_ip) : m_state->dev_id;
    detect.model_id     = MODEL_NAME;
    detect.dev_name     = MODEL_NAME;
    detect.version      = m_state->version;
    detect.connect_type = "lan";
    detect.bind_state   = "free";
    return BAMBU_NETWORK_SUCCESS;
}

// --- Connection ---------------------------------------------------------------------------------

int ElegooCC2LanPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    std::string host = params.host;
    std::string code = params.password;
    if (host.empty()) {
        const PresetHost preset = read_preset_host();
        host                    = preset.host;
        if (code.empty())
            code = preset.code;
    }
    if (host.empty())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    disconnect_printer();

    std::shared_ptr<State> state = m_state;
    uint64_t               generation;
    {
        std::lock_guard<std::recursive_mutex> lock(state->mutex);
        generation    = ++state->generation;
        state->dev_id = params.dev_id.empty() ? dev_id_for(host) : params.dev_id;
        state->last_state.clear();
    }
    std::weak_ptr<State> weak = state;
    auto session = std::make_shared<Cc2Session>(
        host, code,
        [weak, generation](const json& status, const json&) {
            if (auto s = weak.lock(); s && s->generation == generation)
                s->on_status(status);
        },
        [weak, generation] {
            if (auto s = weak.lock(); s && s->generation == generation)
                s->local_connect(ConnectStatusLost, "lost");
        });

    // Connecting takes a few seconds; the worker keeps the state alive and drops the session when
    // the agent disconnects or goes away in the meantime.
    std::thread([state, session, generation] {
        std::string error;
        if (!session->connect(error)) {
            BOOST_LOG_TRIVIAL(warning) << "Elegoo CC2: connecting to " << session->host() << " failed: " << error;
            session->close();
            bool current;
            {
                std::lock_guard<std::recursive_mutex> lock(state->mutex);
                current = state->generation == generation;
            }
            if (current)
                state->local_connect(ConnectStatusFailed, error);
            return;
        }
        OnPrinterConnectedFn connected;
        std::string          dev;
        {
            std::lock_guard<std::recursive_mutex> lock(state->mutex);
            if (state->generation != generation) {
                session->close();
                return;
            }
            state->session = session;
            const json attributes = session->attributes();
            const json& software  = child(attributes, "software_version");
            state->version        = software.contains("ota_version") ? (software["ota_version"].is_string() ? software["ota_version"].get<std::string>() : software["ota_version"].dump()) : "";
            connected             = state->on_printer_connected;
            dev                   = state->dev_id;
        }
        BOOST_LOG_TRIVIAL(info) << "Elegoo CC2: connected to " << session->host();
        state->local_connect(ConnectStatusOk, "0");
        if (connected)
            state->post([connected, dev] { connected(dev); });
        // The first status may have been dropped while the session was not yet current.
        state->on_status(session->status());
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

int ElegooCC2LanPrinterAgent::disconnect_printer()
{
    std::shared_ptr<Cc2Session> session;
    {
        std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
        ++m_state->generation;
        session.swap(m_state->session);
    }
    if (session)
        session->close();
    return BAMBU_NETWORK_SUCCESS;
}

// --- Commands from the Device tab ---------------------------------------------------------------

int ElegooCC2LanPrinterAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    return send_message_to_printer(std::move(dev_id), std::move(json_str), qos, flag);
}

int ElegooCC2LanPrinterAgent::send_message_to_printer(std::string /*dev_id*/, std::string json_str, int /*qos*/, int /*flag*/)
{
    const json msg = json::parse(json_str, nullptr, false);
    if (!msg.is_object())
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    std::shared_ptr<Cc2Session> s = m_state->current();

    if (child(msg, "info").value("command", "") == "get_version") {
        std::string version;
        {
            std::lock_guard<std::recursive_mutex> lock(m_state->mutex);
            version = m_state->version;
        }
        m_state->dispatch({{"info",
                            {{"command", "get_version"},
                             {"result", "success"},
                             {"module", json::array({{{"name", "ota"}, {"sw_ver", version}, {"product_name", MODEL_NAME}}})}}}});
        return BAMBU_NETWORK_SUCCESS;
    }
    if (child(msg, "system").value("command", "") == "get_access_code") {
        m_state->dispatch({{"system", {{"command", "get_access_code"}, {"access_code", s ? s->code() : std::string()}}}});
        return BAMBU_NETWORK_SUCCESS;
    }
    const json&       pr  = child(msg, "print");
    const std::string cmd = pr.value("command", "");
    if (!s)
        return BAMBU_NETWORK_ERR_CONNECT_FAILED;
    if (cmd == "pause")
        s->request(M_PAUSE, json::object());
    else if (cmd == "resume")
        s->request(M_RESUME, json::object());
    else if (cmd == "stop")
        s->request(M_STOP, json::object());
    else if (cmd == "set_bed_temp" && pr.contains("temp") && pr["temp"].is_number())
        s->request(M_TEMPERATURE, {{"heater_bed", pr["temp"]}});
    else if (cmd == "set_nozzle_temp" && pr.contains("target_temp") && pr["target_temp"].is_number())
        s->request(M_TEMPERATURE, {{"extruder", pr["target_temp"]}});
    else if (cmd == "home")
        s->request(M_HOME, {{"homed_axes", "xyz"}});
    else if (cmd == "pushall") {
        // Waits for the reply off the UI thread.
        std::shared_ptr<State> state = m_state;
        std::thread([state, s] {
            const std::optional<json> full = s->request(M_STATUS, json::object(), std::chrono::seconds(5));
            if (full && full->is_object()) {
                s->set_status(*full);
                state->dispatch(status_payload(*full));
            }
        }).detach();
    } else if (cmd == "gcode_line") {
        // The CC2 LAN API has no raw G-code command.
        m_state->dispatch({{"print",
                            {{"command", "gcode_line"},
                             {"param", pr.value("param", "")},
                             {"result", "failed"},
                             {"sequence_id", pr.contains("sequence_id") ? pr["sequence_id"] : json("")}}}});
    }
    return BAMBU_NETWORK_SUCCESS;
}

int ElegooCC2LanPrinterAgent::command_go_home(std::string, bool, bool, int, bool)
{
    std::shared_ptr<Cc2Session> s = m_state->current();
    return s && s->request(M_HOME, {{"homed_axes", "xyz"}}) ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
}

int ElegooCC2LanPrinterAgent::command_set_bed(std::string, int temp, bool, int, bool)
{
    std::shared_ptr<Cc2Session> s = m_state->current();
    return s && s->request(M_TEMPERATURE, {{"heater_bed", temp}}) ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
}

int ElegooCC2LanPrinterAgent::command_set_nozzle(std::string, int temp, int, bool)
{
    std::shared_ptr<Cc2Session> s = m_state->current();
    return s && s->request(M_TEMPERATURE, {{"extruder", temp}}) ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
}

// --- Printing -----------------------------------------------------------------------------------

json ElegooCC2LanPrinterAgent::start_params(const std::string& filename, const StartOptions& options)
{
    return {{"storage_media", "local"},
            {"filename", filename},
            {"config",
             {{"delay_video", options.timelapse},
              {"printer_check", options.bed_leveling},
              {"print_layout", options.plate_side == 'B' ? "B" : "A"},
              {"bedlevel_force", false},
              {"slot_map", json::array()}}}};
}

// Asks the printer to start an uploaded file: its error code, 0 once started, -1 without an answer.
static int request_start(Cc2Session& session, const std::string& filename, const ElegooCC2LanPrinterAgent::StartOptions& options)
{
    constexpr int NO_BED_MESH = 1026; // none saved yet: level first, when the user asked for leveling
    json          params      = ElegooCC2LanPrinterAgent::start_params(filename, options);
    const auto    send        = [&session, &params]() {
        const std::optional<json> res = session.request(M_START, params, std::chrono::seconds(10));
        const int code = !res ? -1 : res->is_object() && res->contains("error_code") && (*res)["error_code"].is_number() ? (*res)["error_code"].get<int>() : 0;
        if (code != 0)
            BOOST_LOG_TRIVIAL(error) << "Elegoo CC2: start print refused: " << (res ? res->dump() : std::string("no reply"));
        return code;
    };
    int code = send();
    if (code == NO_BED_MESH && options.bed_leveling) {
        params["config"]["bedlevel_force"] = true;
        code                               = send();
    }
    return code;
}

bool ElegooCC2LanPrinterAgent::start_uploaded_file(const std::string& host, const std::string& access_code, const std::string& filename,
                                                   const StartOptions& options, std::string& error)
{
    Cc2Session session(host, trim_quotes(access_code), nullptr, nullptr);
    if (!session.connect(error))
        return false;
    const json  status = session.status();
    const json& ms     = child(status, "machine_status");
    if (ms.contains("status") && ms["status"].is_number_integer() && ms["status"].get<int>() == 2) {
        error = _u8L("The printer reports it is printing.");
        return false;
    }
    const int code = request_start(session, filename, options);
    if (code == 0)
        return true;
    // TRN %1% is an error number from the printer.
    error = code < 0 ? _u8L("The printer did not answer.") : (boost::format(_u8L("The printer refused to start the print (error %1%).")) % code).str();
    return false;
}

int ElegooCC2LanPrinterAgent::upload_and_print(const PrintParams& params, bool start, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    auto update = [&](int stage, int code, const std::string& msg) {
        if (update_fn)
            update_fn(stage, code, msg);
    };
    std::shared_ptr<Cc2Session> s = m_state->current();
    if (!s)
        return BAMBU_NETWORK_ERR_CONNECT_FAILED;

    // params.filename may be the .gcode.3mf bundle; dst_file, when set, is the plate's plain G-code.
    namespace fs           = boost::filesystem;
    std::string gcode_path = !params.dst_file.empty() ? params.dst_file : params.filename;
    fs::path    extracted;
    if (boost::iends_with(gcode_path, ".3mf")) {
        boost::system::error_code ec;
        extracted = fs::temp_directory_path(ec) / fs::unique_path("cc2-plate-%%%%-%%%%.gcode", ec);
        if (ec || !MoonrakerPrinterAgent::extract_plate_gcode(gcode_path, params.plate_index, extracted))
            return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
        gcode_path = extracted.string();
    }
    struct Cleanup
    {
        fs::path path;
        ~Cleanup()
        {
            boost::system::error_code ec;
            if (!path.empty())
                fs::remove(path, ec);
        }
    } cleanup{extracted};
    boost::system::error_code ec;
    if (!fs::exists(gcode_path, ec))
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;

    std::string name = !params.project_name.empty() ? params.project_name : fs::path(params.filename).stem().string();
    std::replace(name.begin(), name.end(), '/', '_');
    std::replace(name.begin(), name.end(), '\\', '_');
    for (const char* ext : {".3mf", ".gcode"})
        if (boost::iends_with(name, ext))
            name.erase(name.size() - std::string(ext).size());
    if (name.empty())
        name = "print";
    name += ".gcode";

    // Upload in 1 MB chunks.
    const std::string md5  = md5_of_file(gcode_path);
    const uintmax_t   size = fs::file_size(gcode_path, ec);
    if (ec || size == 0 || md5.empty())
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    boost::nowide::ifstream in(gcode_path, std::ios::binary);
    if (!in)
        return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    update(PrintingStageUpload, 0, _u8L("Uploading G-code..."));
    for (uintmax_t offset = 0; offset < size;) {
        if (cancel_fn && cancel_fn())
            return BAMBU_NETWORK_ERR_CANCELED;
        std::string chunk(size_t(std::min<uintmax_t>(UPLOAD_CHUNK, size - offset)), '\0');
        in.read(chunk.data(), std::streamsize(chunk.size()));
        if (size_t(in.gcount()) != chunk.size())
            return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
        const uintmax_t end = offset + chunk.size() - 1;
        bool            ok  = false;
        std::string     error;
        Http::put2("http://" + s->host() + "/upload")
            .timeout_connect(30)
            .timeout_max(180)
            .header("Content-Type", "application/octet-stream")
            .header("Content-Length", std::to_string(chunk.size()))
            .header("Content-Range", "bytes " + std::to_string(offset) + "-" + std::to_string(end) + "/" + std::to_string(size))
            .header("X-File-Name", name)
            .header("X-File-MD5", md5)
            .header("X-Token", s->code())
            .set_post_body(chunk)
            .on_complete([&](std::string body, unsigned) {
                const json reply = json::parse(body.empty() ? "{}" : body, nullptr, false);
                const int  code  = reply.is_object() && reply.contains("error_code") && reply["error_code"].is_number() ? reply["error_code"].get<int>() : 0;
                ok               = code == 0;
                if (!ok)
                    error = "Upload refused by printer (error " + std::to_string(code) + ")";
            })
            .on_error([&](std::string, std::string err, unsigned status) { error = err + " (HTTP " + std::to_string(status) + ")"; })
            .perform_sync();
        if (!ok) {
            BOOST_LOG_TRIVIAL(error) << "Elegoo CC2: upload failed: " << error;
            update(PrintingStageERROR, 0, error);
            return BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED;
        }
        offset = end + 1;
        update(PrintingStageUpload, int(offset * 100 / size), _u8L("Uploading G-code..."));
    }
    if (!start) {
        update(PrintingStageFinished, 100, _u8L("File uploaded"));
        return BAMBU_NETWORK_SUCCESS;
    }

    update(PrintingStageSending, 0, _u8L("Starting print..."));
    StartOptions options;
    options.timelapse    = params.task_record_timelapse;
    options.bed_leveling = params.task_bed_leveling;
    options.plate_side   = params.task_bed_type.find('B') != std::string::npos ? 'B' : 'A';
    if (request_start(*s, name, options) != 0)
        return BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
    update(PrintingStageFinished, 100, _u8L("Print started"));
    return BAMBU_NETWORK_SUCCESS;
}

int ElegooCC2LanPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn)
{
    return upload_and_print(params, true, std::move(update_fn), std::move(cancel_fn));
}

int ElegooCC2LanPrinterAgent::start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn)
{
    return upload_and_print(params, true, std::move(update_fn), std::move(cancel_fn));
}

int ElegooCC2LanPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    return upload_and_print(params, true, std::move(update_fn), std::move(cancel_fn));
}

int ElegooCC2LanPrinterAgent::start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn)
{
    return upload_and_print(params, false, std::move(update_fn), std::move(cancel_fn));
}

int ElegooCC2LanPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn, WasCancelledFn)
{
    std::shared_ptr<Cc2Session> s = m_state->current();
    if (!s)
        return BAMBU_NETWORK_ERR_CONNECT_FAILED;
    const std::string name = boost::filesystem::path(!params.filename.empty() ? params.filename : params.dst_file).filename().string();
    const std::optional<json> res =
        s->request(M_START, {{"storage_media", "local"}, {"filename", name}, {"config", {{"slot_map", json::array()}}}}, std::chrono::seconds(10));
    return res ? BAMBU_NETWORK_SUCCESS : BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED;
}

// --- Status translation -------------------------------------------------------------------------

std::string ElegooCC2LanPrinterAgent::gcode_state(const json& status)
{
    const json& ms  = child(status, "machine_status");
    const int   st  = ms.contains("status") && ms["status"].is_number_integer() ? ms["status"].get<int>() : -1;
    const int   sub = ms.contains("sub_status") && ms["sub_status"].is_number_integer() ? ms["sub_status"].get<int>() : 0;
    if (st == 2) {
        if (sub == 2501 || sub == 2502 || sub == 2505)
            return "PAUSE";
        if (sub == 2077)
            return "FINISH";
        if (sub == 2504)
            return "FAILED";
        for (int prepare : {1045, 1096, 1405, 1906, 1041, 2801, 2802, 2901, 2902})
            if (sub == prepare)
                return "PREPARE";
        return "RUNNING"; // 2503 "Stopping" still moves, so it stays printing until 2504 "Stopped"
    }
    if (st == 1)
        return sub == 2077 ? "FINISH" : "IDLE";
    if (st == 14)
        return "FAILED";
    // 0 is starting up. Any other code is a job we don't know (homing, levelling, an update...): the
    // Device tab has no "busy" state, and idle would offer moves and new prints, so it shows as preparing.
    return "PREPARE";
}

json ElegooCC2LanPrinterAgent::status_payload(const json& status)
{
    json p{{"command", "push_status"},  {"msg", 0},          {"support_mqtt_alive", true},  {"mc_print_error_code", 0},
           {"print_error", 0},          {"sdcard", true},    {"support_send_to_sd", true},  {"support_bed_leveling", 1},
           {"nozzle_temp_range", {100, 350}}, {"bed_temp_range", {0, 110}}};
    int home_flag     = 1 << 8;
    const std::string state = gcode_state(status);
    p["gcode_state"]  = state;
    p["mc_print_stage"] = state == "RUNNING" ? 1 : state == "PAUSE" ? 2 : state == "FINISH" ? 3 : state == "FAILED" ? 4 : 0;
    const json& ms = child(status, "machine_status");
    const json& ps = child(status, "print_status");
    if (state == "RUNNING" || state == "PAUSE" || state == "PREPARE" || state == "FINISH") {
        p["mc_percent"]        = int(num(ms, "progress"));
        p["mc_remaining_time"] = int(num(ps, "remaining_time_sec") / 60);
        p["layer_num"]         = int(num(ps, "current_layer"));
        p["total_layer_num"]   = int(num(ps, "total_layer"));
        if (ps.contains("filename") && ps["filename"].is_string() && !ps["filename"].get<std::string>().empty()) {
            p["subtask_name"] = ps["filename"];
            p["gcode_file"]   = ps["filename"];
        }
    }
    const json& ext = child(status, "extruder");
    const json& bed = child(status, "heater_bed");
    p["nozzle_temper"]        = num(ext, "temperature");
    p["nozzle_target_temper"] = num(ext, "target");
    p["bed_temper"]           = num(bed, "temperature");
    p["bed_target_temper"]    = num(bed, "target");
    if (const json& chamber = child(status, "ztemperature_sensor"); chamber.contains("temperature"))
        p["chamber_temper"] = num(chamber, "temperature");
    if (const json& fan = child(child(status, "fans"), "fan"); fan.contains("speed")) {
        const double speed = num(fan, "speed");
        p["fan_gear"]      = std::clamp(speed <= 100 ? int(speed * 255 / 100 + 0.5) : int(speed), 0, 255);
    }
    const json& toolhead = child(status, "toolhead");
    std::string homed    = toolhead.contains("homed_axes") && toolhead["homed_axes"].is_string() ? toolhead["homed_axes"].get<std::string>() : "";
    boost::algorithm::to_lower(homed);
    home_flag |= (homed.find('x') != std::string::npos ? 1 : 0) | (homed.find('y') != std::string::npos ? 2 : 0) |
                 (homed.find('z') != std::string::npos ? 4 : 0);
    p["home_flag"] = home_flag;
    if (const json& led = child(status, "led"); led.contains("status")) {
        const bool on        = led["status"].is_boolean() ? led["status"].get<bool>() : num(led, "status") != 0;
        p["lights_report"]   = json::array({{{"node", "chamber_light"}, {"mode", on ? "on" : "off"}}});
    }
    return {{"print", p},
            {"t_utc", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()}};
}

} // namespace Slic3r
