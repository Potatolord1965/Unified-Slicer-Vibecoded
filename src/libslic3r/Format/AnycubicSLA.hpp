#pragma once

#include <memory>

#include "libslic3r/Point.hpp"
#include <string>
#include <utility>

#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// The Anycubic Photon workshop format, version 1 (.pwmo, .pwms, .pwmx, .pmsq), ported from PrusaSlicer.
// These extensions share one layout; the printer checks the resolution. Later printers need
// versions 515 to 518 of the format (.pwmb, .pwma, .pm3 and newer), which this writer does not produce.
class AnycubicSLAArchive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit AnycubicSLAArchive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

} // namespace Slic3r
