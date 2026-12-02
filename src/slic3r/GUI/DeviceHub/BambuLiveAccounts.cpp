#include "BambuLiveAccounts.hpp"

#include <cstddef>
#include <exception>
#include <ios>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <wx/defs.h>
#include <wx/string.h>

#include "CloudAccounts.hpp"
#include "CloudPrinterProvider.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "slic3r/GUI/BusyWork.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/UnifiedUpdater.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/UpdateSignature.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI { namespace BambuLiveAccounts {

namespace {

constexpr const char* SET_EXPORT     = "obn_multi_account_set";
constexpr const char* RELEASE_TAG    = "bambu-network-latest";
constexpr const char* VERSION_SUFFIX = "_allaccounts";
constexpr size_t      MAX_SMALL_FILE = 64 * 1024;
constexpr size_t      MAX_LIBRARY    = 64 * 1024 * 1024;

// The series this build calls the plug-in through (02.08.04).
std::string series() { return network_plugin_series(get_latest_network_version()); }

// The plug-in version the library is installed and selected under: a custom name of that series,
// so the app loads it through the same ABI and never mixes it up with Bambu's build.
std::string live_version() { return series() + VERSION_SUFFIX; }

// The release file for this computer (see .github/workflows/bambu_network.yml); empty where none is built.
std::string asset_name()
{
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    return "bambu_networking_" + series() + "-win_x64.dll";
#elif defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
    return "libbambu_networking_" + series() + "-macos_arm64.dylib";
#elif defined(__linux__) && defined(__x86_64__)
    return "libbambu_networking_" + series() + "-linux_x64.so";
#else
    return {};
#endif
}

std::string release_url(const std::string& file)
{
    return std::string("https://github.com/") + UNIFIED_UPDATE_REPO + "/releases/download/" + RELEASE_TAG + "/" + file;
}

std::shared_ptr<CloudAccountSet> bambu_accounts()
{
    CloudPrinterProviders::register_builtin();
    CloudPrinterProviderPtr provider = CloudPrinterProviders::get(BBL_CLOUD_PROVIDER);
    return provider ? provider->account_set() : nullptr;
}

// Blocking GET. Throws with a message for the user when the file can't be had.
void download(const std::string& url, size_t limit, std::string* body, const fs::path* file)
{
    std::string error;
    Http        http = Http::get(url);
    http.tls_verify(true).size_limit(limit).timeout_connect(15);
    if (file != nullptr)
        http.body_to_file(*file);
    http.on_complete([body](std::string b, unsigned) {
            if (body != nullptr)
                *body = std::move(b);
        })
        .on_error([&error](std::string, std::string e, unsigned status) { error = e.empty() ? "HTTP " + std::to_string(status) : e; })
        .perform_sync();
    if (!error.empty())
        throw std::runtime_error(format(_u8L("Could not download %1%: %2%"), url, error));
}

// Downloads the library to `target` once its signed checksum checks out. Throws with a message for the user.
void download_library(const std::string& asset, const fs::path& target)
{
    std::string checksum, signature;
    download(release_url(asset + ".sha256"), MAX_SMALL_FILE, &checksum, nullptr);
    download(release_url(asset + ".sha256.sig"), MAX_SMALL_FILE, &signature, nullptr);
    std::string digest, name;
    if (!UpdateSignature::verify(checksum, signature) || !UpdateSignature::parse_checksum(checksum, digest, name) ||
        !boost::iequals(name, asset))
        throw std::runtime_error(_u8L("The download is not signed with the Unified Slicer release key, so it was not installed."));

    const fs::path partial = target.string() + ".part";
    fs::create_directories(target.parent_path());
    download(release_url(asset), MAX_LIBRARY, nullptr, &partial);
    if (UpdateSignature::sha256_of_file(partial.string()) != digest) {
        boost::system::error_code ec;
        fs::remove(partial, ec);
        throw std::runtime_error(_u8L("The download does not match its signed checksum, so it was not installed."));
    }
    fs::rename(partial, target);
}

// Sets keys in the library's settings file, <data dir>/obn.conf, keeping every other line.
void set_library_settings(const std::map<std::string, std::string>& values)
{
    const fs::path           path = fs::path(data_dir()) / "obn.conf";
    std::vector<std::string> lines;
    {
        boost::nowide::ifstream in(path.string());
        for (std::string line; std::getline(in, line);)
            lines.push_back(line);
    }
    // Every line with the key: the library reads the file top to bottom and keeps the last.
    std::set<std::string> found;
    for (std::string& line : lines) {
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos)
            continue;
        const auto it = values.find(boost::trim_copy(line.substr(0, eq)));
        if (it == values.end())
            continue;
        line = it->first + " = " + it->second;
        found.insert(it->first);
    }
    for (const auto& [key, value] : values)
        if (!found.count(key))
            lines.push_back(key + " = " + value);

    const fs::path partial = path.string() + ".tmp";
    {
        boost::nowide::ofstream out(partial.string(), std::ios::binary | std::ios::trunc);
        for (const std::string& line : lines)
            out << line << '\n';
        if (!out)
            throw std::runtime_error(format(_u8L("Could not write %1%."), path.string()));
    }
    fs::rename(partial, path);
}

// Loads the plug-in `version` in place of the one loaded now, then signs the Bambu account that was
// active in to it: each library keeps its own sign-in. False when `version` did not load.
bool switch_library(wxWindow* parent, const std::string& version)
{
    AppConfig*                       config = wxGetApp().app_config;
    std::shared_ptr<CloudAccountSet> set    = bambu_accounts();
    std::string                      active;
    if (set) {
        set->accounts(); // saves the active account's sign-in
        active = set->active_key();
    }
    config->set_network_plugin_version(version);
    config->save();
    const bool ok = wxGetApp().hot_reload_network_plugin() && network_plugin_series(NetworkAgent::get_version()) == network_plugin_series(version);
    if (ok && !active.empty() && !wxGetApp().is_user_login(BBL_CLOUD_PROVIDER)) {
        CloudPrinterProviderPtr provider = CloudPrinterProviders::get(BBL_CLOUD_PROVIDER);
        if (!provider || !provider->switch_account(active))
            MessageDialog(parent, _L("Sign in to your Bambu Lab account again on the Accounts tab."), "Bambu Lab", wxOK | wxICON_INFORMATION)
                .ShowModal();
    }
    sync();
    // Rebuilt once the button that started this has returned: account rows say what the library allows.
    wxGetApp().CallAfter([] { CloudPrinterProviders::notify_changed({}); });
    return ok;
}

} // namespace

bool loaded() { return NetworkAgent::get_network_function(SET_EXPORT) != nullptr; }

bool available() { return !asset_name().empty(); }

void sync()
{
    using SetAccounts = int (*)(const char*);
    const auto set_accounts = reinterpret_cast<SetAccounts>(NetworkAgent::get_network_function(SET_EXPORT));
    if (set_accounts == nullptr)
        return;
    nlohmann::json list = nlohmann::json::array();
    if (std::shared_ptr<CloudAccountSet> set = bambu_accounts())
        for (const SavedCloudAccount& a : set->saved()) {
            const std::string token = a.data.is_object() ? a.data.value("access_token", std::string()) : std::string();
            if (a.enabled && !token.empty())
                list.push_back({{"user_id", a.key}, {"access_token", token}, {"label", a.display_name()}});
        }
    const int kept = set_accounts(nlohmann::json{{"accounts", list}}.dump().c_str());
    BOOST_LOG_TRIVIAL(info) << "Bambu live accounts: " << kept << " account(s) besides the signed-in one";

    // The printer list comes from the library, which now lists the other accounts' printers too.
    static int s_kept = 0;
    if (kept > 0 || kept != s_kept) {
        DeviceManager* dev = wxGetApp().getDeviceManager();
        if (dev != nullptr && wxGetApp().get_printer_cloud_provider() == BBL_CLOUD_PROVIDER && wxGetApp().is_user_login(BBL_CLOUD_PROVIDER))
            std::thread([dev] { dev->update_user_machine_list_info(BBL_CLOUD_PROVIDER); }).detach();
        CloudPrinterProviders::notify_changed(BBL_CLOUD_PROVIDER);
    }
    s_kept = kept;
}

void sync_later()
{
    wxGetApp().CallAfter([] { sync(); });
}

void install(wxWindow* parent)
{
    const wxString title = _L("Keep every Bambu Lab account live");
    const std::string asset = asset_name();
    if (asset.empty())
        return;
    MessageDialog ask(parent,
                      _L("Bambu Lab's network plug-in connects one account at a time. Open Bambu Networking, an open-source "
                         "replacement that Unified Slicer builds, keeps every saved Bambu Lab account connected, so all their "
                         "printers show live on the Printer page and in the print dialog.\n\n"
                         "Prints over the internet still open in Bambu Connect, and the camera works only on your own network. "
                         "You can switch back to Bambu Lab's plug-in on the Accounts tab at any time."),
                      title, wxYES_NO | wxICON_QUESTION);
    ask.SetButtonLabel(wxID_YES, _L("Install"), true);
    ask.SetButtonLabel(wxID_NO, _L("Cancel"));
    if (ask.ShowModal() != wxID_YES)
        return;

    const std::string version = live_version();
    const std::string before  = wxGetApp().app_config->get_network_plugin_version();
    try {
        const fs::path target = NetworkAgent::get_versioned_library_path(version);
        run_busy(parent, title, _L("Downloading Open Bambu Networking..."), [&] { download_library(asset, target); });
        // The library's cloud connection is off until its settings say otherwise. It names itself
        // to Bambu Lab's servers as what it is.
        set_library_settings({{"block_cloud", "0"}, {"client_name", "UnifiedSlicer"}});
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Bambu live accounts: install failed: " << e.what();
        MessageDialog(parent, from_u8(e.what()), title, wxOK | wxICON_WARNING).ShowModal();
        return;
    }

    if (switch_library(parent, version) && loaded()) {
        MessageDialog(parent, _L("Every saved Bambu Lab account is now connected."), title, wxOK | wxICON_INFORMATION).ShowModal();
        return;
    }
    const NetworkLibraryLoadError error = NetworkAgent::get_load_error();
    BOOST_LOG_TRIVIAL(error) << "Bambu live accounts: the library did not load: " << error.message << " " << error.technical_details;
    switch_library(parent, before.empty() ? std::string(get_latest_network_version()) : before);
    MessageDialog(parent, _L("Open Bambu Networking did not load, so Bambu Lab's plug-in is in use again."), title, wxOK | wxICON_WARNING)
        .ShowModal();
}

void restore(wxWindow* parent)
{
    const std::string latest = get_latest_network_version();
    if (!NetworkAgent::versioned_library_exists(latest)) {
        // Bambu's plug-in is no longer on disk: its own installer fetches it.
        wxGetApp().app_config->set_network_plugin_version(latest);
        wxGetApp().app_config->save();
        wxGetApp().ShowDownNetPluginDlg();
        return;
    }
    if (!switch_library(parent, latest))
        MessageDialog(parent, _L("Failed to load network plug-in. Please restart the application."), _L("Restart Required"), wxOK | wxICON_WARNING)
            .ShowModal();
}

}}} // namespace Slic3r::GUI::BambuLiveAccounts
