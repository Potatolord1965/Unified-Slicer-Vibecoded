#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "libslic3r/Point.hpp"
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// The Anycubic Photon Workshop format. Version 1 (.pwmo, .pwms, .pwmx, .pmsq) is ported from PrusaSlicer.
// Versions 516 to 518, which later printers read (.pwmb, .pwma, .pm3 and newer), follow UVtools'
// AnycubicFile: they add a gray level table, two-stage motion settings, a machine description and,
// from 517, software and model bounds; 518 also adds a sub-layer table and a second preview.
// Every extension of one version shares its layout; the printer checks the resolution and extension.
class AnycubicSLAArchive : public SLAArchive
{
    SLAPrinterConfig m_cfg;
    uint32_t         m_version;
    uint32_t         m_max_version; // the newest version the printer reads, stored in the machine table

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    // version is 1, 516, 517 or 518.
    AnycubicSLAArchive(const SLAPrinterConfig &cfg, uint32_t version = 1, uint32_t max_version = 1)
        : m_cfg(cfg), m_version(version), m_max_version(std::max(version, max_version))
    {}

    void apply(const SLAPrinterConfig &cfg) override;

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// Run-length encoding of 4-bit gray (Anycubic's "pw0Img"): fully black or white runs take two bytes and up
// to 0xFFF pixels, anti-aliased runs one byte and up to 15 pixels.
std::vector<uint8_t> anycubic_encode_layer(const uint8_t *pixels, size_t count);

// The number of lit pixels in a layer encoded by the Anycubic writer.
uint32_t anycubic_lit_pixels(const uint8_t *data, size_t size);

} // namespace Slic3r
