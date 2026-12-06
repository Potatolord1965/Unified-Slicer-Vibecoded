#pragma once

#include <string>

#include <boost/optional/optional.hpp>
#include <nlohmann/json_fwd.hpp>

#include "libslic3r/Semver.hpp"

namespace Slic3r { namespace UpdateChannel {

// AppConfig key naming the release feed the updater follows: "stable" (default, also when empty)
// or "beta". See docs/HLSD/updater.md.
inline constexpr const char* CONFIG_KEY = "update_channel";
inline constexpr const char* BETA       = "beta";

// The version of a release tag, "vX.Y.Z" or "X.Y.Z"; none for other tags such as "companion-latest".
boost::optional<Semver> parse_tag(std::string tag);

// True when the AppConfig value `value` selects the beta channel.
bool is_beta(const std::string& value);

// From a GitHub "list releases" answer, the newest release whose tag (vX.Y.Z) is newer than
// `current_version`, pre-releases included; drafts and tags that aren't versions are skipped.
// Returns nullptr when there is none.
const nlohmann::json* newest_beta_release(const nlohmann::json& releases, const std::string& current_version);

}} // namespace Slic3r::UpdateChannel
