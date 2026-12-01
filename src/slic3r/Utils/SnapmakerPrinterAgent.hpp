#pragma once

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"

#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r {

class SnapmakerPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit SnapmakerPrinterAgent(std::string log_dir);
    ~SnapmakerPrinterAgent() override = default;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // The vendor of the filament preset with this filament id, empty when unknown.
    static std::string filament_vendor(const std::string& filament_id);

protected:
    // Head edits and loads from the device panel, as the U1's own filament macros.
    std::string vendor_print_command(const nlohmann::json& print) const override;
};

} // namespace Slic3r
