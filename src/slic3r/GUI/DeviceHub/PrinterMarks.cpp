#include "PrinterMarks.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/DeviceHub/CloudPrinterProvider.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "slic3r/Utils/ElegooCC2LanPrinterAgent.hpp"

namespace Slic3r { namespace GUI {

namespace {

constexpr const char* SECTION = "device_hub_printers";
constexpr const char* PINNED  = "pinned";
constexpr const char* HIDDEN  = "hidden";

// The keys a printer's mark may be under, the one to save it under first. An Elegoo printer has the
// same ones whichever service lists it: its serial number once known, then its addresses.
std::vector<std::string> keys_of(const CloudPrinter& p)
{
    std::vector<std::string> keys;
    const std::string        prefix = std::string(ELEGOO_CLOUD_PROVIDER) + ":";
    std::string              host   = p.elegoo_host;
    std::string              serial;
    if (p.provider_id == ELEGOO_CLOUD_PROVIDER) {
        host = ElegooCC2LanPrinterAgent::host_of_dev_id(p.id);
        if (host.empty())
            serial = p.id;
    }
    if (!host.empty())
        serial = ElegooCC2LanPrinterAgent::cached_lan_serial(host);
    if (!serial.empty())
        keys.push_back(prefix + serial);
    if (!host.empty())
        keys.push_back(prefix + ElegooCC2LanPrinterAgent::dev_id_of_host(host));
    if (!serial.empty())
        for (const auto& [other_host, other_serial] : ElegooCC2LanPrinterAgent::known_lan_serials())
            if (other_serial == serial && other_host != host)
                keys.push_back(prefix + ElegooCC2LanPrinterAgent::dev_id_of_host(other_host));
    keys.push_back(p.provider_id + ":" + p.id);
    return keys;
}

} // namespace

PrinterMark printer_mark(const AppConfig& config, const CloudPrinter& printer)
{
    for (const std::string& key : keys_of(printer)) {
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
    const std::vector<std::string> keys = keys_of(printer);
    for (const std::string& key : keys)
        config.erase(SECTION, key);
    if (mark != PrinterMark::None)
        config.set(SECTION, keys.front(), mark == PrinterMark::Pinned ? PINNED : HIDDEN);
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

std::vector<std::pair<int, int>> place_cards(const std::vector<int>& spans, int columns)
{
    columns = std::max(1, columns);
    std::vector<std::vector<bool>>   taken; // per row, by column
    std::vector<std::pair<int, int>> places;
    for (const int wanted : spans) {
        const int span = std::clamp(wanted, 1, columns);
        for (size_t row = 0;; ++row) {
            if (row == taken.size())
                taken.emplace_back(columns, false);
            std::vector<bool>& cells = taken[row];
            const auto         at    = std::search_n(cells.begin(), cells.end(), span, false);
            if (at == cells.end())
                continue;
            std::fill_n(at, span, true);
            places.emplace_back(int(row), int(at - cells.begin()));
            break;
        }
    }
    return places;
}

}} // namespace Slic3r::GUI
