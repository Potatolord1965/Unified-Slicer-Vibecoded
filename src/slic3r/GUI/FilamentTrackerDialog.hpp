#pragma once

#include "Widgets/WebViewHostDialog.hpp"

#include <atomic>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

class wxWindow;

namespace Slic3r { namespace GUI {

// The Filament Tracker window (Utils/FilamentTracker.hpp): spools, the project's slots and the
// captured print jobs, on a bundled page (resources/web/dialog/FilamentTracker). Modeless; one at a
// time.
class FilamentTrackerDialog : public WebViewHostDialog
{
public:
    // Shows the window, creating it the first time.
    static void show(wxWindow* parent);
    // Hooks the tracker to the app: each captured job refreshes the window and warns about spools
    // running low. Call once the main frame exists.
    static void install();

    ~FilamentTrackerDialog() override;

protected:
    void           on_script_message(const nlohmann::json& payload) override;
    nlohmann::json localized_strings() const override;

private:
    explicit FilamentTrackerDialog(wxWindow* parent);

    // Runs one command from the page; returns a status line for it (may be empty).
    std::string handle(const nlohmann::json& message);
    void        push_state(const std::string& status = std::string());

    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
};

}} // namespace Slic3r::GUI
