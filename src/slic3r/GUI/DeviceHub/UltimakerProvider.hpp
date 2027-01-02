#pragma once

#include "CloudPrinterProvider.hpp"

#include <memory>
#include <string>
#include <wx/colour.h>
#include <wx/string.h>

namespace Slic3r { namespace GUI {

// UltiMaker on the Device tab: printers on the local network (found over mDNS, or set in a printer
// preset's Connection settings) and printers of the Digital Factory workspace the API token belongs to.
// Double-clicking one opens its status page (show_ultimaker_printer()).
class UltimakerProvider : public CloudPrinterProvider
{
public:
    UltimakerProvider();

    std::string id() const override { return "ultimaker"; }
    wxString    display_name() const override { return "UltiMaker"; }
    int         order() const override { return 38; }
    wxColour    brand_colour() const override;

    bool     is_logged_in() const override;
    bool     sign_in_refused() const override;
    wxString account_name() const override;
    void     login(wxWindow* parent) override;
    void     logout() override;

    void refresh_printers(PrintersCallback done) override;
    void open_printer(wxWindow* parent, const std::string& printer_id) override;

    // UltiMaker printer presets, and presets whose print host is an UltiMaker printer.
    bool handles_printer_preset(const DynamicPrintConfig& printer_config) const override;

    struct State;

private:
    std::shared_ptr<State> m_state; // shared with the refresh thread
};

// Whether a printer preset is an UltiMaker printer (vendor model or UltiMaker print host).
bool is_ultimaker_printer(const DynamicPrintConfig& printer_config);

}} // namespace Slic3r::GUI
