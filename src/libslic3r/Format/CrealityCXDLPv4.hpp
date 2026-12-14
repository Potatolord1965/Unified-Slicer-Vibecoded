#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// Creality's CXDLP version 4 (.cxdlpv4), read by the Halot Mage and Mage Pro. Despite its CXDLP magic it is
// laid out like a Chitubox file: little endian, with Chitubox's 7-bit gray run-length layers, two-stage
// motion and per-layer waits. Written unencrypted (key 0), as UVtools does. The Halot X1 reads its layers as
// 3-bit gray pixel pairs instead. The layout follows UVtools' CrealityCXDLPv4File (AGPLv3).
class CrealityCXDLPv4Archive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit CrealityCXDLPv4Archive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// The Halot X1's layer encoding: each row as runs of pixel pairs, a unit byte 0x80 | left >> 5 | (right >> 5) << 3
// followed by the run's extra repeats as big-endian 7-bit groups. The width must be even.
std::vector<uint8_t> cxdlpv4_encode_pixel_pairs(const uint8_t *pixels, size_t width, size_t height);

// The file's checksum: CRC-32's table and shifts, but starting from 0 and without the final inversion.
uint32_t cxdlpv4_checksum(const std::vector<uint8_t> &data);

} // namespace Slic3r
