#pragma once

#include <memory>

namespace Slic3r {
class DynamicPrintConfig;
namespace GUI {

class VendorSendBackend;

// Send dialog backend for UltiMaker printers: printers on the local network (the printer preset's
// print host and any found over mDNS) and printers of the Digital Factory workspace.
// S-series / Factor 4 get a UFP package; Method and Sketch printers get a .makerbot package and print
// through Digital Factory only.
std::shared_ptr<VendorSendBackend> make_ultimaker_send_backend(const DynamicPrintConfig& printer_config);

}} // namespace Slic3r::GUI
