#pragma once

#include <atomic>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>
#include <wx/panel.h>

#include "Lazy.hpp"

class wxCommandEvent;
class wxWebView;
class wxWebViewEvent;
class wxWindow;

namespace Slic3r { namespace GUI {

// The Filaments tab: the spool inventory of Utils/FilamentTracker.hpp, laid out like Bambu Studio's
// Filament Manager (filters, search, grouping, add by hand or from the project's filaments) with the
// project's filament slots and the captured prints. The page is resources/web/dialog/FilamentManager.
// See docs/HLSD/filament-manager.md.
class FilamentManagerPanel : public wxPanel, public LazyInstance<FilamentManagerPanel>
{
public:
    explicit FilamentManagerPanel(wxWindow* parent);
    ~FilamentManagerPanel() override;

    // Hooks the tracker to the app: each captured job refreshes the tab and warns about spools
    // running low. Call once the main frame exists.
    static void install();

    // Refreshes the page each time the tab is shown: the project's filaments may have changed.
    bool Show(bool show = true) override;

private:
    void create_browser();
    void on_script_message(wxWebViewEvent& event);
    void on_webview_recreated(wxCommandEvent& event);
    // Runs one command from the page; returns a status line for it (may be empty).
    std::string handle(const nlohmann::json& message);
    void        push_state(const std::string& status = std::string());

    // Creates a user filament preset from a spool's details; returns its name.
    std::string create_preset(const nlohmann::json& message);

    wxWebView*                         m_browser{nullptr};
    // A preset made by the last create_preset command, handed to the page with the next state.
    std::string                        m_created_preset;
    bool                               m_reset_on_show{false};
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
};

}} // namespace Slic3r::GUI
