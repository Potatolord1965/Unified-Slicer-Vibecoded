#pragma once

#include <string>

class wxWindow;

namespace Slic3r { namespace GUI {

// Every saved Bambu Lab account connected at once. Bambu Lab's network plug-in works with one
// account; Open Bambu Networking (AGPL-3.0) is a drop-in replacement for it, and this project builds
// it with patches that run a cloud connection for each account handed over with
// obn_multi_account_set (see bambu-network/). With it loaded, every account's printers are live on
// the Printer page and in the print dialog, and opening one never switches the account.
//
// The Accounts tab installs it: the signed build for this computer from the bambu-network-latest
// release goes into the plug-in folder under its own version name (<series>_allaccounts), next to
// Bambu's, and the app switches to it; switching back loads Bambu's again. It holds no Bambu key, so
// prints over the cloud go through Bambu Connect, as they do with Bambu's plug-in.
// See docs/HLSD/bambu-network.md.
namespace BambuLiveAccounts {

// True when the loaded network library runs extra accounts (ours).
bool loaded();
// True when a build exists for this computer.
bool available();
// Hands the saved Bambu accounts that are on to the library, which skips the signed-in one. GUI thread
// only; does nothing unless loaded().
void sync();
// sync() from any thread.
void sync_later();
// Downloads and checks the library, switches to it and signs the active account in to it. GUI thread.
void install(wxWindow* parent);
// Goes back to Bambu Lab's plug-in. GUI thread.
void restore(wxWindow* parent);

} // namespace BambuLiveAccounts

}} // namespace Slic3r::GUI
