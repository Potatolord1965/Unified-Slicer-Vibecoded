#include "UnifiedUpdater.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <ios>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/optional/optional.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/ossl_typ.h> // IWYU pragma: keep
#include <wx/app.h>
#include <wx/stdpaths.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r_version.h"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/PartialUpdate.hpp"
#include "slic3r/Utils/UpdateChannel.hpp"
#include "slic3r/Utils/UpdateSignature.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* AUTO_INSTALL_KEY    = "auto_install_updates";
constexpr const char* INSTALL_LOG_NAME    = "apply_update.log";
constexpr size_t      MAX_PACKAGE_SIZE    = size_t(2) * 1024 * 1024 * 1024 - 1;
constexpr size_t      MAX_SMALL_ASSET     = 64 * 1024;
constexpr size_t      MAX_FILE_LIST       = 16 * 1024 * 1024;
// More requests than this for the changed files, or more than this part of the package, and the
// full package is downloaded instead.
constexpr size_t      MAX_RANGES          = 64;
constexpr double      MAX_PARTIAL_SHARE   = 0.8;

// True for "UnifiedSlicer-<version>-win64.zip" when <version> is newer than this build.
bool package_newer_than_this_build(const std::string& package)
{
    const std::string prefix = "UnifiedSlicer-", suffix = "-win64.zip";
    if (package.size() <= prefix.size() + suffix.size() || !boost::istarts_with(package, prefix) || !boost::iends_with(package, suffix))
        return false;
    const auto version = UpdateChannel::parse_tag(package.substr(prefix.size(), package.size() - prefix.size() - suffix.size()));
    const auto mine    = Semver::parse(UNIFIED_VERSION);
    return version && mine && *mine < *version;
}

std::string network_error(const std::string& error, unsigned status) { return error.empty() ? "HTTP " + std::to_string(status) : error; }

// Downloads `url` on the calling thread. Empty when that failed.
std::string fetch_now(const std::string& url, size_t limit)
{
    std::string result;
    Http::get(url)
        .tls_verify(true)
        .size_limit(limit)
        .timeout_connect(10)
        .timeout_max(120)
        .on_error([](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "Updater: could not download the file list: " << network_error(error, status);
        })
        .on_complete([&result](std::string body, unsigned) { result = std::move(body); })
        .perform_sync();
    return result;
}

#ifdef _WIN32
// A PowerShell single-quoted string literal. PowerShell also treats the typographic single quotes
// as quotes, so they are doubled too.
std::wstring ps_literal(const std::wstring& s)
{
    std::wstring out = L"'";
    for (wchar_t c : s) {
        if (c == L'\'' || c == 0x2018 || c == 0x2019 || c == 0x201A || c == 0x201B)
            out += c;
        out += c;
    }
    return out + L"'";
}

// powershell.exe -EncodedCommand takes base64 of the script in UTF-16LE.
std::wstring encode_command(const std::wstring& script)
{
    std::string bytes;
    bytes.reserve(script.size() * 2);
    for (wchar_t c : script) {
        bytes.push_back(char(c & 0xff));
        bytes.push_back(char((c >> 8) & 0xff));
    }
    std::string b64(4 * ((bytes.size() + 2) / 3) + 1, '\0');
    const int   len = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(&b64[0]), reinterpret_cast<const unsigned char*>(bytes.data()),
                                      int(bytes.size()));
    b64.resize(size_t(std::max(len, 0)));
    return std::wstring(b64.begin(), b64.end());
}

// The install helper. It runs without administrator rights, so the app it restarts doesn't get them
// either, and it is passed on the command line, so there is no script file to swap. It waits for the
// app to exit, runs apply_update.ps1 from the install folder (through UAC when `elevate`), records the
// outcome in the user's update log, deletes the installed package and restarts the app when asked.
// While it works it shows a small window with `title` and `message`, so the app doesn't just vanish.
std::wstring install_helper(DWORD pid, const fs::path& script, const fs::path& zip, const std::string& digest, const fs::path& dest,
                            const fs::path& exe, const fs::path& log, const std::string& zip_name, bool partial, bool elevate,
                            bool restart, const std::wstring& title, const std::wstring& message)
{
    std::wstring dest_arg = dest.wstring();
    // A quoted argument may not end in a backslash ("C:\" would escape its closing quote).
    if (!dest_arg.empty() && dest_arg.back() == L'\\')
        dest_arg += L'.';
    // Paths on Windows can't contain double quotes, so quoting each one is enough.
    const std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\" -Zip \"" + zip.wstring() +
                              L"\" -Hash " + std::wstring(digest.begin(), digest.end()) + L" -Dest \"" + dest_arg + L"\" -Exe \"" +
                              exe.filename().wstring() + (partial ? L"\" -Partial" : L"\"");
    const std::wstring flag_elevate = elevate ? L"$true" : L"$false";
    const std::wstring flag_restart = restart ? L"$true" : L"$false";
    std::wstring s;
    s += L"$ErrorActionPreference = 'Stop'\n";
    s += L"$log = " + ps_literal(log.wstring()) + L"\n";
    s += L"function Log($m) { Add-Content -LiteralPath $log -Value ((Get-Date -Format s) + ' ' + $m) }\n";
    // One helper at a time: with two copies of the app open, each starts a helper on exit, and two
    // installs copying over each other fail half-done. The mutex is released when this helper exits.
    s += L"$mutex = New-Object System.Threading.Mutex($false, 'Local\\UnifiedSlicerUpdate')\n";
    s += L"try { $owned = $mutex.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $owned = $true }\n";
    s += L"if (-not $owned) { exit }\n";
    // The progress window. Optional: the update goes ahead without it. The waits below keep it
    // painted, so they poll instead of blocking.
    s += L"$form = $null\n";
    s += L"try {\n";
    s += L"    Add-Type -AssemblyName System.Windows.Forms, System.Drawing\n";
    s += L"    [System.Windows.Forms.Application]::EnableVisualStyles()\n";
    s += L"    $form = New-Object System.Windows.Forms.Form\n";
    s += L"    $form.Text = " + ps_literal(title) + L"\n";
    s += L"    $form.FormBorderStyle = 'FixedDialog'; $form.ControlBox = $false; $form.StartPosition = 'CenterScreen'\n";
    s += L"    $form.ClientSize = New-Object System.Drawing.Size(400, 124)\n";
    s += L"    $label = New-Object System.Windows.Forms.Label\n";
    s += L"    $label.Text = " + ps_literal(message) + L"\n";
    s += L"    $label.SetBounds(20, 16, 360, 64)\n";
    s += L"    $bar = New-Object System.Windows.Forms.ProgressBar\n";
    s += L"    $bar.Style = 'Marquee'; $bar.MarqueeAnimationSpeed = 30\n";
    s += L"    $bar.SetBounds(20, 88, 360, 16)\n";
    s += L"    $form.Controls.AddRange(@($label, $bar))\n";
    s += L"    $form.Show(); $form.Activate()\n";
    s += L"} catch { $form = $null }\n";
    s += L"function Pump($seconds) {\n";
    s += L"    $until = (Get-Date).AddSeconds($seconds)\n";
    s += L"    do { if ($form) { [System.Windows.Forms.Application]::DoEvents() }; Start-Sleep -Milliseconds 100 } while ((Get-Date) -lt $until)\n";
    s += L"}\n";
    s += L"function CloseForm { if ($form) { $form.Close(); $form.Dispose() } }\n";
    s += L"$deadline = (Get-Date).AddSeconds(120)\n";
    s += L"while ((Get-Process -Id " + std::to_wstring(pid) + L" -ErrorAction SilentlyContinue) -and (Get-Date) -lt $deadline) { Pump 0.2 }\n";
    // Files of a running copy are locked, so never copy while another copy of this install still runs
    // (or hangs while exiting). Without a restart the last copy to close installs instead; a process
    // whose path can't be read counts as a copy.
    s += L"$exe = " + ps_literal(exe.wstring()) + L"\n";
    s += L"$name = [System.IO.Path]::GetFileNameWithoutExtension($exe)\n";
    s += L"$deadline = (Get-Date).AddSeconds(30)\n";
    s += L"do {\n";
    s += L"    $others = @(Get-Process -Name $name -ErrorAction SilentlyContinue | Where-Object { -not $_.Path -or $_.Path -eq $exe })\n";
    s += L"    if ($others.Count -eq 0) { break }\n";
    s += L"    Pump 1\n";
    s += L"} while ((Get-Date) -lt $deadline)\n";
    s += L"if ($others.Count -gt 0) {\n";
    s += L"    CloseForm\n";
    s += L"    if (" + flag_restart + L") { Log " + ps_literal(L"failed " + fs::path(zip_name).wstring() + L": another copy of Unified Slicer is still open") +
         L"; Start-Process -FilePath $exe }\n";
    s += L"    exit\n";
    s += L"}\n";
    s += L"$argList = " + ps_literal(args) + L"\n";
    s += L"$inner = " + ps_literal((dest / INSTALL_LOG_NAME).wstring()) + L"\n";
    s += L"try {\n";
    s += L"    if (" + flag_elevate + L") { $p = Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -Verb RunAs -WindowStyle Hidden -PassThru }\n";
    s += L"    else { $p = Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -WindowStyle Hidden -PassThru }\n";
    // Reading the handle keeps it open, so the exit code can still be read once the process ends.
    s += L"    $null = $p.Handle\n";
    s += L"    while (-not $p.HasExited) { Pump 0.2 }\n";
    s += L"    $p.WaitForExit()\n";
    s += L"    if ($p.ExitCode -eq 0) {\n";
    s += L"        Log 'installed'\n";
    s += L"        Remove-Item -LiteralPath " + ps_literal(zip.wstring()) + L" -Force -ErrorAction SilentlyContinue\n";
    s += L"    } else {\n";
    s += L"        $detail = 'exit code ' + $p.ExitCode\n";
    s += L"        if (Test-Path -LiteralPath $inner) {\n";
    s += L"            $line = [string](Get-Content -LiteralPath $inner -Tail 1)\n";
    s += L"            $i = $line.IndexOf(' failed: ')\n";
    s += L"            if ($i -ge 0) { $detail = $line.Substring($i + 9) }\n";
    s += L"        }\n";
    s += L"        Log (" + ps_literal((partial ? L"failed-partial " : L"failed ") + fs::path(zip_name).wstring() + L": ") + L" + $detail)\n";
    // The full package is downloaded next, so the changed files are of no more use.
    if (partial)
        s += L"        Remove-Item -LiteralPath " + ps_literal(zip.wstring()) + L" -Force -ErrorAction SilentlyContinue\n";
    s += L"    }\n";
    s += L"} catch {\n";
    // Start-Process only throws for the elevated run when UAC was declined.
    s += L"    if (" + flag_elevate + L") { Log " + ps_literal(L"declined " + fs::path(zip_name).wstring()) + L" } else { Log (" +
         ps_literal(L"failed " + fs::path(zip_name).wstring() + L": ") + L" + $_) }\n";
    s += L"}\n";
    s += L"CloseForm\n";
    s += L"if (" + flag_restart + L") { Start-Process -FilePath " + ps_literal(exe.wstring()) + L" }\n";
    return s;
}
#endif

} // namespace

UnifiedUpdater& UnifiedUpdater::instance()
{
    static UnifiedUpdater updater;
    return updater;
}

UnifiedUpdater::UnifiedUpdater() { read_last_install_log(); }

std::string UnifiedUpdater::current_version() { return UNIFIED_VERSION; }

bool UnifiedUpdater::auto_install_enabled()
{
    AppConfig* cfg = wxGetApp().app_config;
    return cfg == nullptr || cfg->get(AUTO_INSTALL_KEY).empty() || cfg->get_bool(AUTO_INSTALL_KEY);
}

void UnifiedUpdater::set_auto_install(bool enable)
{
    if (AppConfig* cfg = wxGetApp().app_config)
        cfg->set_bool(AUTO_INSTALL_KEY, enable);
}

bool UnifiedUpdater::beta_channel_enabled()
{
    AppConfig* cfg = wxGetApp().app_config;
    return UpdateChannel::follows_beta(cfg != nullptr ? cfg->get(UpdateChannel::CONFIG_KEY) : std::string(), current_version());
}

std::string UnifiedUpdater::updates_dir() const { return (fs::path(data_dir()) / "updates").string(); }

// The install helper appends "installed", "failed <package>: <reason>", "failed-partial <package>:
// <reason>" when only the changed files were to be installed, or "declined <package>".
// A failure is only reported while this build is older than the package that failed: once a later
// update or a manual install brought this version or newer, the failure is history. Lines from
// helpers before the package name was logged ("failed: <reason>") are always history by then.
void UnifiedUpdater::read_last_install_log()
{
    try {
        const fs::path log = fs::path(updates_dir()) / INSTALL_LOG_NAME;
        if (!fs::exists(log))
            return;
        boost::nowide::ifstream in(log.string());
        std::string             line, last;
        while (std::getline(in, line))
            if (!line.empty())
                last = line;
        const std::string partial_mark = " failed-partial ";
        const size_t      partial      = last.find(partial_mark);
        if (partial != std::string::npos) {
            const size_t name = partial + partial_mark.size(), colon = last.find(": ", name);
            if (colon != std::string::npos && package_newer_than_this_build(last.substr(name, colon - name))) {
                m_full_only_package  = last.substr(name, colon - name);
                m_last_install_error = last.substr(colon + 2);
            }
            return;
        }
        const size_t failed   = last.find(" failed ");
        const size_t declined = last.find(" declined ");
        if (failed != std::string::npos) {
            const size_t colon   = last.find(": ", failed);
            const auto   package = colon == std::string::npos ? std::string() : last.substr(failed + 8, colon - failed - 8);
            if (package_newer_than_this_build(package))
                m_last_install_error = last.substr(colon + 2);
        } else if (declined != std::string::npos)
            m_declined_package = last.substr(declined + 10);
    } catch (const std::exception&) {}
}

UnifiedUpdater::State UnifiedUpdater::state() const { std::lock_guard<std::mutex> lock(m_mutex); return m_state; }
UnifiedUpdater::Release UnifiedUpdater::release() const { std::lock_guard<std::mutex> lock(m_mutex); return m_release; }
std::string UnifiedUpdater::error() const { std::lock_guard<std::mutex> lock(m_mutex); return m_error; }
double UnifiedUpdater::progress() const { std::lock_guard<std::mutex> lock(m_mutex); return m_progress; }

std::string UnifiedUpdater::last_install_error() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_declined_package.empty() && m_declined_package == m_release.zip_name)
        return _u8L("Windows did not get administrator rights to install it. Use \"Update and relaunch\" to try again.");
    return m_last_install_error;
}

bool UnifiedUpdater::install_declined() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_declined_package.empty() && m_declined_package == m_release.zip_name;
}

bool UnifiedUpdater::can_install() const
{
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_release.zip_url.empty() && !m_release.sha256_url.empty() && !m_release.sig_url.empty();
#else
    return false;
#endif
}

int UnifiedUpdater::add_listener(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners[m_next_listener] = std::move(fn);
    return m_next_listener++;
}

void UnifiedUpdater::remove_listener(int id)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.erase(id);
}

void UnifiedUpdater::set_state(State state, const std::string& error)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = state;
        m_error = error;
    }
    if (!error.empty())
        BOOST_LOG_TRIVIAL(warning) << "Updater: " << error;
    notify();
}

void UnifiedUpdater::notify()
{
    // Requests finish on worker threads, possibly while the app is shutting down.
    if (wxTheApp == nullptr)
        return;
    wxTheApp->CallAfter([this]() {
        std::vector<std::function<void()>> listeners;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& [id, fn] : m_listeners)
                listeners.push_back(fn);
        }
        for (auto& fn : listeners)
            fn();
    });
}

void UnifiedUpdater::check()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state == State::Checking || m_state == State::Downloading || m_state == State::Ready)
            return;
    }
    set_state(State::Checking);

    // The stable channel asks for GitHub's "latest" release, which is never a pre-release or a draft.
    // The beta channel lists the releases and takes the newest, pre-releases included.
    const bool        beta = beta_channel_enabled();
    const std::string url  = std::string("https://api.github.com/repos/") + UNIFIED_UPDATE_REPO +
                            (beta ? "/releases?per_page=30" : "/releases/latest");
    Http::get(url)
        .header("Accept", "application/vnd.github+json")
        .tls_verify(true)
        .timeout_connect(10)
        .timeout_max(30)
        .on_error([this](std::string, std::string error, unsigned status) {
            // 404: the repository has no published release yet.
            if (status == 404)
                set_state(State::UpToDate);
            else
                set_state(State::Failed, format(_u8L("Could not reach GitHub: %1%"), network_error(error, status)));
        })
        .on_complete([this, beta](std::string body, unsigned) {
            try {
                const auto            answer = nlohmann::json::parse(body);
                const nlohmann::json* picked = beta ? UpdateChannel::newest_beta_release(answer, current_version()) : &answer;
                if (picked == nullptr) {
                    set_state(State::UpToDate);
                    return;
                }
                const auto& json = *picked;
                const auto  tag  = UpdateChannel::parse_tag(json.value("tag_name", ""));
                const auto  mine = Semver::parse(current_version());
                if (!tag || !mine || !(*mine < *tag) || json.value("draft", false) || (!beta && json.value("prerelease", false))) {
                    set_state(State::UpToDate);
                    return;
                }
                Release rel;
                rel.version  = tag->to_string_sf();
                rel.notes    = json.value("body", "");
                rel.page_url = json.value("html_url", "");
                rel.prerelease = json.value("prerelease", false);
                // Only the package named after the release's own version: its name is in the signed
                // checksum file, so an older signed package can't be passed off as this release.
                const std::string zip_name = "UnifiedSlicer-" + rel.version + "-win64.zip";
                const auto        assets   = json.value("assets", nlohmann::json::array());
                auto              find     = [&assets](const std::string& name, size_t* size = nullptr) {
                    for (const auto& asset : assets)
                        if (asset.is_object() && boost::iequals(asset.value("name", ""), name)) {
                            if (size != nullptr)
                                *size = asset.value("size", size_t(0));
                            return asset.value("browser_download_url", "");
                        }
                    return std::string();
                };
                rel.zip_url = find(zip_name, &rel.zip_size);
                if (!rel.zip_url.empty()) {
                    rel.zip_name   = zip_name;
                    rel.sha256_url = find(zip_name + ".sha256");
                    rel.sig_url    = find(zip_name + ".sha256.sig");
                    rel.files_url     = find(zip_name + ".files");
                    rel.files_sig_url = find(zip_name + ".files.sig");
                }
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_release  = rel;
                    m_progress = 0.;
                }
                set_state(State::Available);
                // The settings are read on the GUI thread only.
                if (wxTheApp != nullptr)
                    wxTheApp->CallAfter([this]() {
                        if (state() == State::Available && auto_install_enabled() && can_install())
                            download();
                    });
            } catch (const std::exception& e) {
                set_state(State::Failed, format(_u8L("Unexpected answer from GitHub: %1%"), e.what()));
            }
        })
        .perform();
}

void UnifiedUpdater::fetch_asset(const std::string& url, std::function<void(std::string)> then)
{
    Http::get(url)
        .tls_verify(true)
        .size_limit(MAX_SMALL_ASSET)
        .timeout_connect(10)
        .timeout_max(60)
        .on_error([this](std::string, std::string error, unsigned status) {
            set_state(State::Failed, format(_u8L("Could not download the update checksum: %1%"), network_error(error, status)));
        })
        .on_complete([then](std::string body, unsigned) { then(std::move(body)); })
        .perform();
}

void UnifiedUpdater::download()
{
    if (!can_install())
        return;
    const fs::path exe(into_u8(wxStandardPaths::Get().GetExecutablePath()));
    Release        rel;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != State::Available && m_state != State::Failed)
            return;
        rel           = m_release;
        m_install_dir = exe.parent_path().string();
        m_progress    = 0.;
    }
    set_state(State::Downloading);

    // The signed checksum first: it decides which package is trusted, and whether one left over from
    // an earlier session can be used.
    fetch_asset(rel.sha256_url, [this, rel](std::string checksum) {
        fetch_asset(rel.sig_url, [this, rel, checksum](std::string signature) { download_verified(rel, checksum, signature); });
    });
}

void UnifiedUpdater::download_verified(const Release& rel, const std::string& checksum, const std::string& signature)
{
    if (!UpdateSignature::verify(checksum, signature)) {
        set_state(State::Failed, _u8L("The update is not signed with the Unified Slicer release key, so it was not downloaded."));
        return;
    }
    std::string digest, file_name;
    if (!UpdateSignature::parse_checksum(checksum, digest, file_name) || !boost::iequals(file_name, rel.zip_name)) {
        set_state(State::Failed, _u8L("The update checksum file is not valid."));
        return;
    }
    const fs::path target  = fs::path(updates_dir()) / rel.zip_name;
    const fs::path partial = target.string() + ".part";
    try {
        fs::create_directories(target.parent_path());
        if (fs::exists(target) && UpdateSignature::sha256_of_file(target.string()) == digest) {
            set_ready(target.string(), digest, false);
            return;
        }
    } catch (const std::exception& e) {
        set_state(State::Failed, format(_u8L("Could not prepare the update folder: %1%"), e.what()));
        return;
    }

    if (download_changed_files(rel, digest) || m_exiting)
        return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_progress = 0.;
    }

    Http::get(rel.zip_url)
        .tls_verify(true)
        .size_limit(MAX_PACKAGE_SIZE)
        .timeout_connect(15)
        .body_to_file(partial)
        .on_progress([this](Http::Progress p, bool&) {
            if (p.dltotal != 0)
                report_progress(double(p.dlnow) / double(p.dltotal));
        })
        .on_error([this, partial](std::string, std::string error, unsigned status) {
            boost::system::error_code ec;
            fs::remove(partial, ec);
            set_state(State::Failed, format(_u8L("Could not download the update: %1%"), network_error(error, status)));
        })
        .on_complete([this, target, partial, digest](std::string, unsigned) {
            try {
                if (UpdateSignature::sha256_of_file(partial.string()) != digest) {
                    fs::remove(partial);
                    set_state(State::Failed, _u8L("The downloaded update does not match its signed checksum."));
                    return;
                }
                fs::rename(partial, target);
                set_ready(target.string(), digest, false);
            } catch (const std::exception& e) {
                set_state(State::Failed, format(_u8L("Could not save the update: %1%"), e.what()));
            }
        })
        .perform();
}

void UnifiedUpdater::set_ready(const std::string& package, const std::string& digest, bool partial)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_package = package;
        m_sha256  = digest;
        m_partial = partial;
    }
    set_state(State::Ready);
}

void UnifiedUpdater::report_progress(double now)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (now - m_progress < 0.01 && now < 1.)
            return;
        m_progress = now;
    }
    notify();
}

bool UnifiedUpdater::download_changed_files(const Release& rel, const std::string& zip_digest)
{
    std::string install_dir;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_full_only_package == rel.zip_name)
            return false;
        install_dir = m_install_dir;
    }
    if (rel.files_url.empty() || rel.files_sig_url.empty())
        return false;

    std::vector<fs::path> parts;
    bool                  ready = false;
    try {
        const std::string       list_text = fetch_now(rel.files_url, MAX_FILE_LIST);
        const std::string       signature = fetch_now(rel.files_sig_url, MAX_SMALL_ASSET);
        PartialUpdate::FileList list;
        // The offsets only fit the very package the signed checksum names.
        if (!UpdateSignature::verify(list_text, signature) || !PartialUpdate::parse_file_list(list_text, list) ||
            !boost::iequals(list.package, rel.zip_name) || list.package_sha256 != zip_digest) {
            BOOST_LOG_TRIVIAL(warning) << "Updater: no valid file list, downloading the full package";
            return false;
        }
        const auto changed = PartialUpdate::changed_files(list.files, install_dir, [this]() { return m_exiting.load(); });
        if (m_exiting)
            return false;

        const std::string list_digest = UpdateSignature::sha256(list_text);
        const fs::path    package     = fs::path(updates_dir()) / (rel.zip_name + ".partial");
        // Left over from an earlier session.
        if (fs::exists(package) && PartialUpdate::package_has(package, changed)) {
            set_ready(package.string(), list_digest, true);
            return true;
        }

        const auto ranges = PartialUpdate::download_ranges(changed);
        uint64_t   total  = 0;
        for (const auto& range : ranges)
            total += range.end - range.begin;
        BOOST_LOG_TRIVIAL(info) << "Updater: " << changed.size() << " of " << list.files.size() << " files changed, " << total << " bytes in "
                                << ranges.size() << " ranges";
        if (ranges.size() > MAX_RANGES || double(total) > MAX_PARTIAL_SHARE * double(rel.zip_size))
            return false;

        uint64_t done = 0;
        bool     ok   = true;
        for (const auto& range : ranges) {
            const uint64_t size = range.end - range.begin;
            parts.emplace_back(package.string() + "." + std::to_string(parts.size()));
            // Only empty files changed.
            if (size == 0) {
                boost::nowide::ofstream(parts.back().string(), std::ios::binary);
                continue;
            }
            ok = false;
            Http::get(rel.zip_url)
                .tls_verify(true)
                .set_range(std::to_string(range.begin) + "-" + std::to_string(range.end - 1))
                .size_limit(size_t(size))
                .timeout_connect(15)
                .body_to_file(parts.back())
                .on_progress([this, done, total](Http::Progress p, bool& cancel) {
                    cancel = m_exiting;
                    report_progress(double(done + p.dlnow) / double(total));
                })
                .on_error([](std::string, std::string error, unsigned status) {
                    BOOST_LOG_TRIVIAL(warning) << "Updater: could not download the changed files: " << network_error(error, status);
                })
                // Anything but 206 is not the part that was asked for.
                .on_complete([&ok](std::string, unsigned status) { ok = status == 206; })
                .perform_sync();
            if (!ok || fs::file_size(parts.back()) != size) {
                ok = false;
                break;
            }
            done += size;
        }
        if (ok) {
            const fs::path unchecked = package.string() + ".part";
            ready = PartialUpdate::write_package(unchecked, list_text, ranges, parts) && PartialUpdate::package_has(unchecked, changed);
            if (ready) {
                fs::rename(unchecked, package);
                set_ready(package.string(), list_digest, true);
            } else {
                boost::system::error_code ec;
                fs::remove(unchecked, ec);
            }
        }
        if (!ready)
            BOOST_LOG_TRIVIAL(warning) << "Updater: could not get the changed files, downloading the full package";
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Updater: could not get the changed files, downloading the full package: " << e.what();
    }
    for (const fs::path& part : parts) {
        boost::system::error_code ec;
        fs::remove(part, ec);
    }
    return ready;
}

bool UnifiedUpdater::install_waiting_at_exit() const
{
    if (!can_install() || !auto_install_enabled())
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state == State::Ready && !m_restart_after_install &&
           (m_declined_package.empty() || m_declined_package != m_release.zip_name);
}

void UnifiedUpdater::set_relaunch_after_install(bool relaunch)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_restart_after_install = relaunch;
}

void UnifiedUpdater::restart_and_install()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != State::Ready)
            return;
        m_restart_after_install = true;
    }
    // Closing goes through the usual "save project?" questions; if the user cancels, closing later
    // asks again whether to relaunch. Deferred so that a modal dialog that asked for this has
    // finished closing first.
    wxGetApp().CallAfter([this]() {
        if (MainFrame* frame = wxGetApp().mainframe; frame != nullptr && !frame->Close())
            set_relaunch_after_install(false);
    });
}

void UnifiedUpdater::prepare_exit_install()
{
    m_exiting = true;
    const bool        auto_install = auto_install_enabled();
    const std::string script       = (fs::path(resources_dir()) / "updater" / "apply_update.ps1").string();
    const std::string exe          = into_u8(wxStandardPaths::Get().GetExecutablePath());
    std::lock_guard<std::mutex> lock(m_mutex);
    // Translated here, on the GUI thread: install_pending() may run on the exit watchdog's thread.
    m_exit_title = _u8L("Updating Unified Slicer");
    // TRN %1% is a version number. Shown while the update installs, after Unified Slicer has closed.
    m_exit_message_relaunch = format(_u8L("Installing Unified Slicer %1%. Unified Slicer opens again when the update is done."),
                                     m_release.version);
    // TRN %1% is a version number. Shown while the update installs, after Unified Slicer has closed.
    m_exit_message = format(_u8L("Installing Unified Slicer %1%. This window closes when the update is done."), m_release.version);
    m_exit_prepared     = true;
    m_exit_auto_install = auto_install;
    m_exit_script       = script;
    m_exit_exe          = exe;
}

void UnifiedUpdater::install_pending()
{
    bool prepared;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_install_started)
            return;
        m_install_started = true;
        prepared          = m_exit_prepared;
    }
    // From OnExit without a watchdog: the app is still whole, so ask it now.
    if (!prepared)
        prepare_exit_install();
#ifdef _WIN32
    bool        restart;
    std::string digest, zip_name, package;
    bool        partial;
    bool        declined;
    bool        auto_install;
    std::string script_path, exe_path, title, message;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state != State::Ready)
            return;
        restart      = m_restart_after_install;
        digest       = m_sha256;
        package      = m_package;
        partial      = m_partial;
        zip_name     = m_release.zip_name;
        declined     = !m_declined_package.empty() && m_declined_package == zip_name;
        auto_install = m_exit_auto_install;
        script_path  = m_exit_script;
        exe_path     = m_exit_exe;
        title        = m_exit_title;
        message      = restart ? m_exit_message_relaunch : m_exit_message;
    }
    // Refused administrator rights once: only "Update and relaunch" asks again, not every exit.
    if (!restart && (!auto_install || declined))
        return;
    try {
        const fs::path zip = package;
        // Checked again: the file sat in the user's data folder since it was downloaded.
        // apply_update.ps1 checks its own copy once more before installing it. With only the changed
        // files, it checks each file it takes from the package against the signed list instead.
        if (zip.empty() || digest.empty() || !fs::exists(zip) || (!partial && UpdateSignature::sha256_of_file(zip.string()) != digest)) {
            BOOST_LOG_TRIVIAL(error) << "Updater: package missing or changed, not installing";
            return;
        }
        const fs::path script(script_path);
        if (!fs::exists(script)) {
            BOOST_LOG_TRIVIAL(error) << "Updater: " << script.string() << " is missing, not installing";
            return;
        }
        const fs::path exe(exe_path);
        const fs::path dest = exe.parent_path();

        // An install under Program Files needs administrator rights for the copy.
        bool writable = false;
        try {
            const fs::path probe = dest / ".unified_update_probe";
            {
                boost::nowide::ofstream out(probe.string());
                writable = bool(out);
            }
            fs::remove(probe);
        } catch (const std::exception&) {}

        const std::wstring helper = install_helper(GetCurrentProcessId(), script, zip, digest, dest, exe,
                                                   fs::path(updates_dir()) / INSTALL_LOG_NAME, zip_name, partial, !writable, restart,
                                                   boost::nowide::widen(title), boost::nowide::widen(message));
        const std::wstring args   = L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -EncodedCommand " + encode_command(helper);

        SHELLEXECUTEINFOW info{};
        info.cbSize       = sizeof(info);
        info.fMask        = SEE_MASK_NOASYNC;
        info.lpVerb       = L"open";
        info.lpFile       = L"powershell.exe";
        info.lpParameters = args.c_str();
        info.nShow        = SW_HIDE;
        if (!ShellExecuteExW(&info))
            BOOST_LOG_TRIVIAL(error) << "Updater: could not start the install helper, error " << GetLastError();
        else
            BOOST_LOG_TRIVIAL(info) << "Updater: installing " << zip.string() << " into " << dest.string();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Updater: " << e.what();
    }
#endif
}

}} // namespace Slic3r::GUI
