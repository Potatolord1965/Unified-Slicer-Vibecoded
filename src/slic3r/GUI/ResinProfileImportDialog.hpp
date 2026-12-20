#pragma once

class wxWindow;

namespace Slic3r {
namespace GUI {

// File > Import > Import Resin Profiles from Lychee or CHITUBOX: the person picks exported profile files
// (.cfgx, .lyr, .lyp); each resin in them is saved as a user resin profile on top of the selected resin,
// so it stays with the selected resin printer. The reading is ResinProfiles (libslic3r).
void import_resin_profiles(wxWindow *parent);

} // namespace GUI
} // namespace Slic3r
