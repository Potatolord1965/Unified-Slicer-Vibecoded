#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace Slic3r { namespace GUI {

// The GitHub repository whose releases this build follows.
inline constexpr const char* UNIFIED_UPDATE_REPO = "Potatolord1965/Unified-Slicer-Vibecoded";

// Keeps Unified Slicer up to date from this project's own GitHub releases.
//
// Every engine change (OrcaSlicer, the Elegoo, Creality, Bambu and Unlayered code) reaches users
// as a Unified Slicer release, so the app only has to follow one feed: the latest release of
// UNIFIED_UPDATE_REPO. A release is offered when its tag (vX.Y.Z) is newer than UNIFIED_VERSION.
// An install on the beta channel (UpdateChannel) also follows pre-releases, which the stable feed
// never offers. Pre-release builds are on it unless their config says "stable".
//
// Nothing pops up. The top bar shows an update button while a release is available, and the
// button opens UpdateScreen. With automatic updates on (the default) the package is downloaded in
// the background and installed when the app closes, or straight away from "Update and relaunch".
// Closing with an update waiting asks first whether the app should open again afterwards.
//
// Installing is Windows only: the release must carry UnifiedSlicer-<version>-win64.zip, its .sha256
// file and that file's Ed25519 signature (.sha256.sig) by the key in UpdateSignature. The zip is
// checked against the signed hash, then a helper waits for the app to exit and runs
// resources/updater/apply_update.ps1, with administrator rights only when the install folder is
// not writable. See docs/HLSD/updater.md.
class UnifiedUpdater
{
public:
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };

    struct Release
    {
        std::string version;     // "1.2.0"
        std::string notes;       // release body, Markdown
        std::string page_url;    // release page on GitHub
        bool        prerelease{false}; // a pre-release, offered on the beta channel only
        std::string zip_url;     // Windows package, empty when the release has none
        std::string zip_name;
        std::string sha256_url;
        std::string sig_url;     // signature of the .sha256 file
        size_t      zip_size{0};
        std::string files_url;     // list of the package's files, empty when the release has none
        std::string files_sig_url; // signature of that list
    };

    static UnifiedUpdater& instance();

    // Asks GitHub for the latest release. Downloads it straight away when automatic updates are on.
    void check();
    // Downloads and verifies the package of the available release, or only the files of it that this
    // install doesn't have yet when the release lists them.
    void download();
    // True when this build can install a package itself (Windows, with a signed package in the release).
    bool can_install() const;
    // Marks the downloaded package to be installed with a restart, then closes the main window.
    // The install itself starts from install_pending() once the app has shut down.
    void restart_and_install();
    // True when closing the app now would install a downloaded update: automatic updates are on,
    // the package is verified and Windows did not refuse it administrator rights. False once
    // restart_and_install() was asked, which needs no question.
    bool install_waiting_at_exit() const;
    // Whether the install at exit starts the app again when it is done.
    void set_relaunch_after_install(bool relaunch);
    // Called from GUI_App::OnExit(): starts the install helper when a verified package is ready.
    void install_pending();
    // Called on the GUI thread when the exit watchdog is armed. Saves what install_pending() reads from
    // the app (the auto-install setting, the script and exe paths): when the watchdog fires, the app
    // config may already be deleted and install_pending() runs on the watchdog's thread.
    void prepare_exit_install();

    State       state() const;
    Release     release() const;
    std::string error() const;
    // Download progress in 0..1.
    double      progress() const;
    // What the last install attempt wrote to its log, when it failed; empty otherwise.
    std::string last_install_error() const;
    // True when Windows was refused administrator rights for this release's package, which then
    // only installs from "Update and relaunch".
    bool        install_declined() const;

    static bool auto_install_enabled();
    static void set_auto_install(bool enable);
    // True when this install follows the beta channel, which also offers pre-releases:
    // update_channel = beta in the app config, or a pre-release build with no update_channel set
    // (see UpdateChannel::follows_beta). Read on the GUI thread.
    static bool beta_channel_enabled();
    static std::string current_version();

    // Listeners run on the GUI thread whenever the state or the progress changes.
    int  add_listener(std::function<void()> fn);
    void remove_listener(int id);

private:
    UnifiedUpdater();
    void set_state(State state, const std::string& error = {});
    void notify();
    std::string updates_dir() const;
    void        read_last_install_log();
    // Marks `package` as verified and ready to install. `digest` is what apply_update.ps1 checks.
    void        set_ready(const std::string& package, const std::string& digest, bool partial);
    // Downloads a small release asset (checksum, signature) and passes its body to `then`.
    void        fetch_asset(const std::string& url, std::function<void(std::string)> then);
    void        download_verified(const Release& rel, const std::string& checksum, const std::string& signature);
    // Downloads only the files that differ from the installed ones and makes a package of them. False
    // when that isn't possible or not worth it, and the full package has to be downloaded instead.
    // Runs on the download's worker thread. `zip_digest` is the signed SHA-256 of the full package.
    bool        download_changed_files(const Release& rel, const std::string& zip_digest);
    void        report_progress(double now);

    mutable std::mutex                    m_mutex;
    State                                 m_state{State::Idle};
    Release                               m_release;
    std::string                           m_error;
    // The verified package and what apply_update.ps1 checks it with: the SHA-256 of the package, or of
    // the signed file list when the package holds only the changed files.
    std::string                           m_package;
    std::string                           m_sha256;
    bool                                  m_partial{false};
    std::string                           m_install_dir;
    // The package whose changed files could not be installed, so it is downloaded in full.
    std::string                           m_full_only_package;
    // Set at exit: stops comparing and downloading files.
    std::atomic<bool>                     m_exiting{false};
    std::string                           m_last_install_error;
    // The package whose install was refused administrator rights, so it isn't offered at every exit.
    std::string                           m_declined_package;
    double                                m_progress{0.};
    bool                                  m_restart_after_install{false};
    // install_pending() runs from OnExit and from the exit watchdog; only the first starts the helper.
    bool                                  m_install_started{false};
    // Set by prepare_exit_install(); install_pending() uses these instead of asking the app.
    bool                                  m_exit_prepared{false};
    bool                                  m_exit_auto_install{true};
    std::string                           m_exit_script;
    std::string                           m_exit_exe;
    std::string                           m_exit_title;
    std::string                           m_exit_message;
    std::string                           m_exit_message_relaunch;
    int                                   m_next_listener{1};
    std::map<int, std::function<void()>> m_listeners;
};

}} // namespace Slic3r::GUI
