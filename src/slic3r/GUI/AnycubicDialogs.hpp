#pragma once
// Anycubic Cloud windows: the sign-in, the printer choice when printing, and a printer's status page.
// The cloud client is slic3r/Utils/AnycubicCloud.hpp; see docs/HLSD/anycubic-cloud.md.

#include <string>
#include <vector>

#include <wx/string.h>

#include "slic3r/Utils/AnycubicCloud.hpp"

class wxWindow;

namespace Slic3r {
struct PrintHostUpload;

namespace GUI {

// Signs in to Anycubic Cloud as the active account (Anycubic::SessionStore): on the Anycubic website in
// a web view, with Anycubic Slicer Next's sign-in on Windows, or with a pasted token. True when an
// account is signed in afterwards.
bool anycubic_sign_in(wxWindow* parent);

// The signed-in accounts that are turned on, the active one first.
std::vector<Anycubic::Session> anycubic_sessions();

// Asks which Anycubic printer prints the file, listing the resin (or FDM) printers of every signed-in
// account, and what to call the file. On OK fills the upload's file name and the AnycubicCloudHost keys.
bool choose_anycubic_printer(wxWindow* parent, const wxString& file_name, bool resin, PrintHostUpload& upload);

// A printer on the Device tab, with the account it belongs to.
struct AnycubicPrinterRef
{
    std::string       id;
    std::string       name;
    Anycubic::Session session;
};

// The printer's state and running job, with pause, resume and stop.
void show_anycubic_printer(wxWindow* parent, const AnycubicPrinterRef& printer);

// Short translated state for lists: "Offline", "Idle", "Printing 42%", "Paused".
wxString anycubic_status_text(const Anycubic::Printer& printer, const Anycubic::Project* project);

}} // namespace Slic3r::GUI
