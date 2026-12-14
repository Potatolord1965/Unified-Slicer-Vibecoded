#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// Anycubic's zip-based Photon Workshop format, read by the Photon Mono 4 Ultra, M7, M7 Pro, M7 Max, P1 and
// P1 Max: JSON settings for the machine and the resin, per-layer settings, print estimates, binary scene and
// resin volume tables, PNG previews and one pw0Img run-length image per layer. The layout and the default
// values follow UVtools' AnycubicZipFile, which writes the same files for every extension; the printer picks
// files by extension.
class AnycubicZipArchive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit AnycubicZipArchive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// Whether the format is one of Anycubic's zip-based formats.
inline bool is_anycubic_zip(SLAArchiveFormat format)
{
    switch (format) {
    case slafPM4U:
    case slafPM7:
    case slafPM7M:
    case slafPWSZ:
    case slafPP1:
    case slafPP1M: return true;
    default: return false;
    }
}

// The lit pixels' bounding box of a w-pixel-wide layer encoded by anycubic_encode_layer, as the first and
// last lit column and row. Returns false for an empty layer.
bool anycubic_layer_bounds(const uint8_t *data, size_t size, size_t w, size_t &x0, size_t &y0, size_t &x1, size_t &y1);

} // namespace Slic3r
