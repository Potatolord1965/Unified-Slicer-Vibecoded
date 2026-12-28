#pragma once

#include <string>

namespace Slic3r {

// A copy of the app started with its own data folder (--datadir, or a data_dir folder next to the
// executable) keeps its own sign-ins. Most are files in that folder; what the system keeps for the app
// (credential store entries, browser profile, file and link associations) is told apart by this scope.
namespace DataDirScope {

// The data folder an installed app uses. Empty without a running app (unit tests).
std::string default_dir();

// Empty for the installed app's folder, otherwise an id that stays the same for the same folder
// however its path is written.
std::string id(const std::string &dir, const std::string &installed_dir = default_dir());

// The credential store entry a copy using `dir` keeps `service` under: `service` itself for the
// installed app, so it finds the sign-in an earlier version saved.
std::string secret_service(const std::string &service, const std::string &dir, const std::string &installed_dir = default_dir());

// Where a copy using `dir` keeps web page cookies and storage. Empty for the installed app, which
// uses the web view's own default.
std::string web_view_dir(const std::string &dir, const std::string &installed_dir = default_dir());

} // namespace DataDirScope

} // namespace Slic3r
