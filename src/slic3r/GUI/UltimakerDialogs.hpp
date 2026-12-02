#pragma once

// Dialogs for UltiMaker printers: the Digital Factory sign-in (an API token) and a printer's
// status page (job, progress, pause / resume / abort, camera). The protocol lives in
// slic3r/Utils/UltimakerCloud.hpp.

#include <string>

class wxWindow;

namespace Slic3r { namespace GUI {

// Asks for a Digital Factory API token, checks it against Digital Factory and saves it.
// True when signed in afterwards.
bool ask_ultimaker_token(wxWindow* parent);

// Which printer the status dialog shows.
struct UltimakerPrinterRef
{
    std::string name;
    // LAN printer: the address of the printer hosting the group.
    std::string host;
    // Digital Factory printer.
    std::string cluster_id;
    std::string printer_uuid; // host printer, for camera pictures

    bool cloud() const { return !cluster_id.empty(); }
};

// Shows the printer's status, its jobs and camera, with job controls. Modal.
void show_ultimaker_printer(wxWindow* parent, const UltimakerPrinterRef& printer);

}} // namespace Slic3r::GUI
