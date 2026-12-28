// Pinned and hidden printers of the Device tab, and the Elegoo serial numbers they are kept by.

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/DeviceHub/BuiltinCloudProviders.hpp"
#include "slic3r/GUI/DeviceHub/CloudPrinterProvider.hpp"
#include "slic3r/GUI/DeviceHub/PrinterMarks.hpp"
#include "slic3r/Utils/ElegooCC2LanPrinterAgent.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

CloudPrinter printer(const std::string& provider, const std::string& id)
{
    CloudPrinter p;
    p.provider_id = provider;
    p.id          = id;
    return p;
}

std::vector<std::string> ids(const std::vector<CloudPrinter>& printers)
{
    std::vector<std::string> out;
    for (const CloudPrinter& p : printers)
        out.push_back(p.id);
    return out;
}

} // namespace

TEST_CASE("Pinned printers come first and hidden ones are left out", "[DeviceHub]")
{
    const std::vector<CloudPrinter> all{printer("a", "1"), printer("a", "2"), printer("b", "3"), printer("b", "4"), printer("b", "5")};
    const auto mark_of = [](const CloudPrinter& p) {
        return p.id == "2" ? PrinterMark::Hidden : p.id == "3" || p.id == "5" ? PrinterMark::Pinned : PrinterMark::None;
    };
    CHECK(ids(arrange_printers(all, mark_of, false)) == std::vector<std::string>{"3", "5", "1", "4"});
    CHECK(ids(arrange_printers(all, mark_of, true)) == std::vector<std::string>{"3", "5", "1", "4", "2"});
    CHECK(ids(arrange_printers(all, [](const CloudPrinter&) { return PrinterMark::None; }, false)) == ids(all));
    CHECK(arrange_printers(all, [](const CloudPrinter&) { return PrinterMark::Hidden; }, false).empty());
}

TEST_CASE("Cards fill the places beside the wide pinned ones", "[DeviceHub]")
{
    using Places = std::vector<std::pair<int, int>>;
    CHECK(place_cards({2, 1, 1, 1}, 4) == Places{{0, 0}, {0, 2}, {0, 3}, {1, 0}});
    CHECK(place_cards({2, 2, 1, 1, 1}, 3) == Places{{0, 0}, {1, 0}, {0, 2}, {1, 2}, {2, 0}});
    CHECK(place_cards({2, 1}, 1) == Places{{0, 0}, {1, 0}}); // too narrow for two columns
    CHECK(place_cards({}, 3).empty());
}

TEST_CASE("A printer's mark is kept per service and can be taken back", "[DeviceHub]")
{
    AppConfig          config;
    const CloudPrinter bambu = printer("bambu", "SN1");
    CHECK(printer_mark(config, bambu) == PrinterMark::None);
    set_printer_mark(config, bambu, PrinterMark::Hidden);
    CHECK(printer_mark(config, bambu) == PrinterMark::Hidden);
    CHECK(printer_mark(config, printer("creality", "SN1")) == PrinterMark::None);
    set_printer_mark(config, bambu, PrinterMark::Pinned);
    CHECK(printer_mark(config, bambu) == PrinterMark::Pinned);
    set_printer_mark(config, bambu, PrinterMark::None);
    CHECK(printer_mark(config, bambu) == PrinterMark::None);
}

TEST_CASE("An Elegoo printer keeps its mark when its serial number becomes known", "[DeviceHub][ElegooCC2]")
{
    AppConfig          config;
    const CloudPrinter by_address = printer("elegoo", "cc2-192.0.2.7");
    const CloudPrinter by_serial  = printer("elegoo", "SERIAL7");
    set_printer_mark(config, by_address, PrinterMark::Pinned);

    ElegooCC2LanPrinterAgent::restore_lan_serials({{"192.0.2.7", "SERIAL7"}});
    CHECK(printer_mark(config, by_address) == PrinterMark::Pinned);

    // Set again, it holds for the account's entry of the same printer too, and is taken back for both.
    set_printer_mark(config, by_address, PrinterMark::Hidden);
    CHECK(printer_mark(config, by_address) == PrinterMark::Hidden);
    CHECK(printer_mark(config, by_serial) == PrinterMark::Hidden);
    set_printer_mark(config, by_serial, PrinterMark::None);
    CHECK(printer_mark(config, by_address) == PrinterMark::None);
}

TEST_CASE("An Elegoo printer has one mark on USB & LAN and on the Elegoo page", "[DeviceHub][ElegooCC2]")
{
    AppConfig          config;
    CloudPrinter       by_preset  = printer("local", "preset:My CC2");
    const CloudPrinter by_address = printer("elegoo", "cc2-192.0.2.17");
    const CloudPrinter by_serial  = printer("elegoo", "SERIAL17");
    by_preset.elegoo_host         = "192.0.2.17";

    // Marked before the serial number is known.
    set_printer_mark(config, by_preset, PrinterMark::Hidden);
    CHECK(printer_mark(config, by_preset) == PrinterMark::Hidden);
    CHECK(printer_mark(config, by_address) == PrinterMark::Hidden);

    ElegooCC2LanPrinterAgent::restore_lan_serials({{"192.0.2.17", "SERIAL17"}});
    CHECK(printer_mark(config, by_preset) == PrinterMark::Hidden);
    CHECK(printer_mark(config, by_serial) == PrinterMark::Hidden);

    set_printer_mark(config, by_serial, PrinterMark::Pinned);
    CHECK(printer_mark(config, by_preset) == PrinterMark::Pinned);
    CHECK(printer_mark(config, by_address) == PrinterMark::Pinned);
    set_printer_mark(config, by_preset, PrinterMark::None);
    CHECK(printer_mark(config, by_serial) == PrinterMark::None);
}

TEST_CASE("A printer on any account or at two addresses is listed once", "[DeviceHub][ElegooCC2]")
{
    ElegooCC2LanPrinterAgent::restore_lan_serials({{"192.0.2.21", "SERIAL21"}, {"192.0.2.22", "SERIAL21"}});
    const CloudPrinter new_address = printer("elegoo", "cc2-192.0.2.22");
    const CloudPrinter old_address = printer("elegoo", "cc2-192.0.2.21");
    const CloudPrinter unknown     = printer("elegoo", "cc2-192.0.2.23");
    CloudPrinter       on_account  = printer("elegoo", "SERIAL21");
    on_account.account_key         = "other";

    CHECK(ids(ElegooCloudProvider::list_once({new_address, old_address, unknown})) ==
          std::vector<std::string>{"cc2-192.0.2.22", "cc2-192.0.2.23"});
    // The other accounts' printers come after the local ones.
    CHECK(ids(ElegooCloudProvider::list_once({new_address, unknown, on_account})) == std::vector<std::string>{"cc2-192.0.2.23", "SERIAL21"});
}

TEST_CASE("Only an Elegoo FDM preset has a CC2 address", "[ElegooCC2]")
{
    DynamicPrintConfig config;
    config.set_key_value("print_host", new ConfigOptionString("http://192.0.2.30/"));
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htElegooLink));
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptFFF));
    CHECK(ElegooCC2LanPrinterAgent::host_of_preset(config) == "192.0.2.30");
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htOctoPrint));
    CHECK(ElegooCC2LanPrinterAgent::host_of_preset(config).empty());
    config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htElegooLink));
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    CHECK(ElegooCC2LanPrinterAgent::host_of_preset(config).empty());
}

TEST_CASE("Saved Elegoo serial numbers answer without asking the printer", "[ElegooCC2]")
{
    ElegooCC2LanPrinterAgent::restore_lan_serials({{"192.0.2.8", "SERIAL8"}, {"192.0.2.9", ""}});
    CHECK(ElegooCC2LanPrinterAgent::cached_lan_serial("192.0.2.8") == "SERIAL8");
    CHECK(ElegooCC2LanPrinterAgent::cached_lan_serial("http://192.0.2.8/") == "SERIAL8");
    const std::map<std::string, std::string> known = ElegooCC2LanPrinterAgent::known_lan_serials();
    CHECK(known.count("192.0.2.8") == 1);
    CHECK(known.count("192.0.2.9") == 0);

    CHECK(ElegooCC2LanPrinterAgent::host_of_dev_id("cc2-192.0.2.8") == "192.0.2.8");
    CHECK(ElegooCC2LanPrinterAgent::host_of_dev_id("SERIAL8").empty());
}
