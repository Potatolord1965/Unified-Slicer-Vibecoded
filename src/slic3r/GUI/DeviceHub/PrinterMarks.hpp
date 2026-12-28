#pragma once

#include "CloudPrinterProvider.hpp"

#include <functional>
#include <utility>
#include <vector>

namespace Slic3r {
class AppConfig;

namespace GUI {

// What the user chose for a printer in the All printers list.
enum class PrinterMark { None, Pinned, Hidden };

// The user's choice, kept in the app config. An Elegoo printer is remembered by serial number once
// that is known, so its mark holds whether the account or the local network lists it.
PrinterMark printer_mark(const AppConfig& config, const CloudPrinter& printer);
void        set_printer_mark(AppConfig& config, const CloudPrinter& printer, PrinterMark mark);

// The All printers order: pinned printers first and hidden ones left out, or last with `show_hidden`.
// Otherwise the order stays as given.
std::vector<CloudPrinter> arrange_printers(std::vector<CloudPrinter>                               printers,
                                           const std::function<PrinterMark(const CloudPrinter&)>& mark_of,
                                           bool                                                    show_hidden);

// Where cards of one row's height go in a grid: the row and column of each, given how many columns
// each spans. A card takes the first free place it fits, so narrower ones fill the gaps beside wide ones.
std::vector<std::pair<int, int>> place_cards(const std::vector<int>& spans, int columns);

}} // namespace Slic3r::GUI
