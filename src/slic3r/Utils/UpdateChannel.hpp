#pragma once

#include <string>

#include <boost/optional/optional.hpp>
#include <nlohmann/json_fwd.hpp>

#include "libslic3r/Semver.hpp"

namespace Slic3r { namespace UpdateChannel {

// AppConfig key naming the release feed the updater follows: "stable" or "beta". When it is unset,
// a pre-release build follows the beta channel and a release build the stable one.
// See docs/HLSD/updater.md.
inline constexpr const char* CONFIG_KEY = "update_channel";
inline constexpr const char* BETA       = "beta";
inline constexpr const char* STABLE     = "stable";

// The version of a release tag, "vX.Y.Z" or "X.Y.Z"; none for other tags such as "companion-latest".
boost::optional<Semver> parse_tag(std::string tag);

// True when an install of `current_version` whose AppConfig value is `value` follows the beta channel:
// always for "beta", never for "stable", and otherwise when `current_version` is a pre-release
// (X.Y.Z-beta.N), which the stable feed would never update.
bool follows_beta(const std::string& value, const std::string& current_version);

// From a GitHub "list releases" answer, the newest release whose tag (vX.Y.Z) is newer than
// `current_version`, pre-releases included; drafts and tags that aren't versions are skipped.
// Returns nullptr when there is none.
const nlohmann::json* newest_beta_release(const nlohmann::json& releases, const std::string& current_version);

}} // namespace Slic3r::UpdateChannel
