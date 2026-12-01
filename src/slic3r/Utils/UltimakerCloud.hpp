#pragma once

// Clients for UltiMaker printers, the way UltiMaker Cura talks to them:
//
//  * LAN (S-series, Factor 4, UM3 on firmware 4+): plain HTTP to the printer, port 80.
//      GET  /api/v1/system                         printer name, variant, firmware
//      GET  /cluster-api/v1/printers               printers of the group the printer hosts
//      GET  /cluster-api/v1/print_jobs             queue and current jobs
//      POST /cluster-api/v1/print_jobs/            multipart "owner" + "file": queues a print (no sign-in)
//      PUT  /cluster-api/v1/print_jobs/<uuid>/action {"action": "pause" | "print" | "abort"}
//      Camera: MJPEG at http://<ip>:8080/?action=stream, one frame at ?action=snapshot.
//    Printers announce themselves over mDNS as "_ultimaker._tcp".
//
//  * Digital Factory (UltiMaker's cloud, https://api.ultimaker.com), signed in with an API token made
//    in Digital Factory (Settings > API tokens), sent as "Authorization: Bearer <token>":
//      GET  /connect/v1/clusters                                  the workspace's printers
//      GET  /connect/v1/clusters/<id>/status                      printers and jobs of one
//      PUT  /cura/v1/jobs/upload {"data":{job_name,file_size,content_type}} -> job_id, upload_url
//      PUT  <upload_url>                                          the file itself
//      POST /connect/v1/clusters/<id>/print/<job_id>              queues it on that printer
//      POST /connect/v1/clusters/<id>/print_jobs/<job>/action/<pause|resume|abort>
//      POST /connect/v1/clusters/<id>/printers/<printer>/action/get_webcam_snapshot -> action_id,
//           then GET /connect/v1/clusters/<id>/action_status/<action_id> until status_details.value.image_url
//
// Parsing is kept in free functions so it can be unit tested; the clients wrap them with HTTP.

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace Ultimaker {

constexpr int CODE_OK           = 0;
constexpr int CODE_UNAUTHORIZED = 401;
constexpr int CODE_FORBIDDEN    = 403;
constexpr int CODE_NETWORK      = -1;
constexpr int CODE_PARSE        = -2;
constexpr int CODE_CANCELLED    = -3;
constexpr int CODE_NO_LOGIN     = -4;
constexpr int CODE_FILE         = -5;
constexpr int CODE_TIMEOUT      = -6;

using ProgressFn  = std::function<void(int percent)>;
using CancelledFn = std::function<bool()>;

// What the printer says about itself (/api/v1/system).
struct SystemInfo
{
    std::string name;     // the name set on the printer
    std::string variant;  // "Ultimaker S5", "UltiMaker Factor 4", ...
    std::string firmware;
    std::string guid;
};

struct Material
{
    std::string type;  // "PLA"
    std::string brand;
    std::string color; // a name such as "Blue", or a #RRGGBB value
    std::string guid;
};

struct Core
{
    int         extruder{0};
    std::string print_core; // "AA 0.4"
    Material    material;
};

struct Printer
{
    std::string       uuid;
    std::string       name;      // friendly_name, or unique_name
    std::string       unique_name;
    std::string       variant;   // machine_variant
    std::string       status;    // "idle", "printing", "pre_print", "error", "maintenance", "booting", "unreachable"
    std::string       ip;
    std::string       firmware;
    bool              enabled{true};
    std::vector<Core> cores;
};

struct Job
{
    std::string uuid;
    std::string name;
    std::string status;       // "queued", "printing", "pausing", "paused", "resuming", "wait_cleanup", "finished", ...
    std::string printer_uuid; // printer running it, once started
    std::string assigned_to;  // printer it is queued for
    std::string owner;
    int         time_elapsed{0};
    int         time_total{0};

    // 0..100 while it runs, -1 when it has not started.
    int  progress() const;
    bool active() const; // printing, paused or about to print
};

// A printer bound to Digital Factory.
struct Cluster
{
    std::string id;           // cluster_id
    std::string name;         // friendly_name, or host_name
    std::string printer_type; // "ultimaker_s5", "ultimaker_methodx", ...
    std::string host_ip;      // host_internal_ip
    std::string host_guid;
    std::string host_printer; // host_printer.uuid, for webcam snapshots
    std::string firmware;     // host_version
    std::string status;       // display_status / status
    bool        online{false};
    int         printer_count{1};
};

struct ClusterStatus
{
    std::vector<Printer> printers;
    std::vector<Job>     jobs;
};

// Translated label for a printer or job status ("idle" -> "Idle").
std::string status_label(const std::string& status);
// Whether a printer in this status can take a print now (otherwise it is queued).
bool        printer_ready(const std::string& status);
// Printer model name for an UltiMaker variant or Digital Factory printer type, e.g.
// "Ultimaker S5" / "ultimaker_s5" -> "UltiMaker S5", "ultimaker_methodx" -> "UltiMaker Method X".
std::string model_name(const std::string& variant_or_type);
// MIME type Digital Factory expects for a file: .ufp, .makerbot or G-code.
std::string content_type_for(const std::string& file_name);

// --- Parsing (unit tested) ----------------------------------------------------------------------
bool parse_system(const std::string& body, SystemInfo& out);
bool parse_printers(const std::string& body, std::vector<Printer>& out);
bool parse_jobs(const std::string& body, std::vector<Job>& out);
bool parse_clusters(const std::string& body, std::vector<Cluster>& out);
bool parse_cluster_status(const std::string& body, ClusterStatus& out);
// Error message from a Digital Factory error reply ({"errors":[{"title","detail"}]}); empty if none.
std::string parse_cloud_error(const std::string& body);

// --- LAN ----------------------------------------------------------------------------------------

class LanClient
{
public:
    // host: IP address or host name, with an optional "http://" and port.
    explicit LanClient(std::string host);

    const std::string& base_url() const { return m_base; }
    std::string        camera_stream_url() const;
    std::string        camera_snapshot_url() const;
    std::string        web_ui_url() const;

    int system(SystemInfo& out, std::string& error) const;
    int printers(std::vector<Printer>& out, std::string& error) const;
    int jobs(std::vector<Job>& out, std::string& error) const;
    // Queues a print. require_printer: unique_name of the group printer that must print it, or empty for any.
    int upload(const std::string& path, const std::string& file_name, const std::string& owner, const std::string& require_printer,
               const ProgressFn& progress, const CancelledFn& cancelled, std::string& error) const;
    // action: "pause", "resume" or "abort".
    int job_action(const std::string& job_uuid, const std::string& action, std::string& error) const;
    // One JPEG frame from the printer's camera.
    int snapshot(std::string& jpeg, std::string& error) const;

private:
    std::string m_host; // without scheme
    std::string m_base; // http://host
};

// A printer that answered the mDNS query for "_ultimaker._tcp".
struct Discovered
{
    std::string name;     // the name set on the printer
    std::string host;     // IP address
    std::string machine;  // BOM number (TXT "machine")
    std::string firmware;
};
// Asks the local network for UltiMaker printers and waits up to timeout_s seconds for answers. Blocking.
std::vector<Discovered> discover_lan(unsigned timeout_s = 3);

// --- Digital Factory ----------------------------------------------------------------------------

struct Session
{
    std::string token;  // Digital Factory API token ("umapi-...")
    std::string label;  // shown in the app: the name the user gave, or "Digital Factory"

    bool valid() const { return !token.empty(); }
};

// The Digital Factory sign-in, kept encrypted in <data_dir>/ultimaker_cloud.json between runs.
class SessionStore
{
public:
    static Session get();
    static void    set(const Session& session);
    static void    clear();
    // Defaults to <data_dir>/ultimaker_cloud.json; tests point it elsewhere.
    static void    set_file(const std::string& path);
};

std::string api_root();             // https://api.ultimaker.com
std::string digital_factory_url();  // https://digitalfactory.ultimaker.com/app/printers
std::string api_token_page_url();   // where users make an API token

class CloudClient
{
public:
    explicit CloudClient(Session session) : m_session(std::move(session)) {}

    int clusters(std::vector<Cluster>& out, std::string& error) const;
    int cluster_status(const std::string& cluster_id, ClusterStatus& out, std::string& error) const;
    // Uploads the file and queues it on the cluster. Returns the cloud job id in job_id.
    int print(const std::string& cluster_id, const std::string& path, const std::string& job_name, const ProgressFn& progress,
              const CancelledFn& cancelled, std::string& job_id, std::string& error) const;
    // action: "pause", "resume" or "abort".
    int job_action(const std::string& cluster_id, const std::string& job_uuid, const std::string& action, std::string& error) const;
    // Asks the printer for a camera frame and waits (up to ~20 s) for its URL.
    int webcam_snapshot_url(const std::string& cluster_id, const std::string& printer_uuid, std::string& image_url, std::string& error) const;
    // Downloads a URL Digital Factory handed out (a snapshot), without the token.
    static int download(const std::string& url, std::string& body, std::string& error);

private:
    int request(const std::string& method, const std::string& path, const std::string& body, std::string& reply, std::string& error) const;

    Session m_session;
};

}} // namespace Slic3r::Ultimaker
