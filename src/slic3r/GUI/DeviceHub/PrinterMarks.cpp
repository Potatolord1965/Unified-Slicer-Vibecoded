#include "PrinterMarks.hpp"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/DeviceHub/CloudPrinterProvider.hpp"
#include "slic3r/Utils/ElegooCC2LanPrinterAgent.hpp"

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* SECTION = "device_hub_printers";
constexpr const char* PINNED  = "pinned";
constexpr const char* HIDDEN  = "hidden";

std::string listed_key(const CloudPrinter& p) { return p.provider_id + ":" + p.id; }

// Differs from listed_key() for an Elegoo printer listed by address whose serial number is known.
std::string lasting_key(const CloudPrinter& p)
{
    const std::string host   = ElegooCC2LanPrinterAgent::host_of_dev_id(p.id);
    const std::string serial = host.empty() ? std::string() : ElegooCC2LanPrinterAgent::cached_lan_serial(host);
    return serial.empty() ? listed_key(p) : p.provider_id + ":" + serial;
}

} // namespace

PrinterMark printer_mark(const AppConfig& config, const CloudPrinter& printer)
{
    for (const std::string& key : {lasting_key(printer), listed_key(printer)}) {
        const std::string value = config.get(SECTION, key);
        if (value == PINNED)
            return PrinterMark::Pinned;
        if (value == HIDDEN)
            return PrinterMark::Hidden;
    }
    return PrinterMark::None;
}

void set_printer_mark(AppConfig& config, const CloudPrinter& printer, PrinterMark mark)
{
    config.erase(SECTION, listed_key(printer));
    config.erase(SECTION, lasting_key(printer));
    if (mark != PrinterMark::None)
        config.set(SECTION, lasting_key(printer), mark == PrinterMark::Pinned ? PINNED : HIDDEN);
}

std::vector<CloudPrinter> arrange_printers(std::vector<CloudPrinter>                               printers,
                                           const std::function<PrinterMark(const CloudPrinter&)>& mark_of,
                                           bool                                                    show_hidden)
{
    const auto hidden = std::stable_partition(printers.begin(), printers.end(),
                                              [&](const CloudPrinter& p) { return mark_of(p) != PrinterMark::Hidden; });
    std::stable_partition(printers.begin(), hidden, [&](const CloudPrinter& p) { return mark_of(p) == PrinterMark::Pinned; });
    if (!show_hidden)
        printers.erase(hidden, printers.end());
    return printers;
}

}} // namespace Slic3r::GUI
