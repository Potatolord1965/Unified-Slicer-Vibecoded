#pragma once

#include "CloudPrinterProvider.hpp"

#include <memory>
#include <string>
#include <wx/colour.h>
#include <wx/string.h>

class wxWindow;

namespace Slic3r {
class DynamicPrintConfig;

namespace GUI {
class OtherAccountPrinters;

// Anycubic on the Device tab: the printers of the signed-in Anycubic Cloud accounts. Anycubic's Wi-Fi
// resin printers print only through the cloud, so the Print button of an Anycubic resin printer
// (print host type "Anycubic Cloud") sends there. Double-clicking a printer opens its status page
// (show_anycubic_printer()).
class AnycubicProvider : public CloudPrinterProvider
{
public:
    AnycubicProvider();

    std::string id() const override { return "anycubic"; }
    wxString    display_name() const override { return "Anycubic"; }
    int         order() const override { return 37; }
    wxColour    brand_colour() const override;

    bool     is_logged_in() const override;
    wxString account_name() const override;
    void     login(wxWindow* parent) override;
    void     logout() override;
    // Each account's token works on its own; the send dialog uses each printer's.
    bool     accounts_at_once() const override { return true; }
    bool     opens_any_account() const override { return true; }

    void refresh_printers(PrintersCallback done) override;
    void open_printer(wxWindow* parent, const std::string& printer_id) override;

    // Anycubic resin printer presets, and presets set to print through Anycubic Cloud.
    bool handles_printer_preset(const DynamicPrintConfig& printer_config) const override;

    struct State;

private:
    std::shared_ptr<State>                m_state; // shared with the refresh thread
    std::shared_ptr<OtherAccountPrinters> m_others;
};

}} // namespace Slic3r::GUI
