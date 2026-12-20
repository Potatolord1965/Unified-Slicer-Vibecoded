#include "UpdateChannel.hpp"

#include <string>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/optional/optional.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/Semver.hpp"

namespace Slic3r { namespace UpdateChannel {

boost::optional<Semver> parse_tag(std::string tag)
{
    if (!tag.empty() && (tag.front() == 'v' || tag.front() == 'V'))
        tag.erase(0, 1);
    return Semver::parse(tag);
}

bool follows_beta(const std::string& value, const std::string& current_version)
{
    if (boost::iequals(value, BETA))
        return true;
    if (boost::iequals(value, STABLE))
        return false;
    const auto mine = Semver::parse(current_version);
    return mine && mine->prerelease() != nullptr;
}

const nlohmann::json* newest_beta_release(const nlohmann::json& releases, const std::string& current_version)
{
    auto newest = Semver::parse(current_version);
    if (!newest || !releases.is_array())
        return nullptr;
    const nlohmann::json* best = nullptr;
    for (const auto& rel : releases) {
        if (!rel.is_object() || rel.value("draft", false))
            continue;
        const auto tag = parse_tag(rel.value("tag_name", ""));
        if (tag && *newest < *tag) {
            newest = tag;
            best   = &rel;
        }
    }
    return best;
}

}} // namespace Slic3r::UpdateChannel
