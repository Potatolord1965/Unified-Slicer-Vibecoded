#pragma once
// After Print on a printer with host type anycubic_cloud: where the file was saved, and how to print it
// with Anycubic's own app or website. See docs/HLSD/anycubic-cloud.md.

#include <boost/filesystem/path.hpp>

namespace Slic3r { namespace GUI {

// Shows, over the main window, that `file` is saved and offers to open Anycubic Cloud's website, show the
// file, or open it in Anycubic Photon Workshop when that is installed and `resin` is set.
void show_anycubic_handoff(const boost::filesystem::path& file, bool resin);

}} // namespace Slic3r::GUI
