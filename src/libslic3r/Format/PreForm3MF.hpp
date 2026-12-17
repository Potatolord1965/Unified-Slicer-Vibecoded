#pragma once

#include <memory>
#include <string>

#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// Formlabs printers take only PreForm's own print jobs, so they are not sliced here: the print file
// is a 3MF of the plate's objects, one per instance, as placed on the plate and without supports,
// which PreForm opens to orient, support, slice and print.
class PreForm3MFArchive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit PreForm3MFArchive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override { m_cfg = cfg; }

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    bool rasterizes() const override { return false; }
};

} // namespace Slic3r
