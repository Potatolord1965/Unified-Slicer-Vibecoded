#pragma once

#include <memory>

#include <cstddef>
#include <cstdint>
#include <vector>
#include "libslic3r/Point.hpp"
#include <string>

#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// The Elegoo GOO format (V3.0), read by the Saturn and Mars printers. Big endian, with 8-bit gray
// run-length encoded layers. The layout follows Elegoo's published GOO specification, as UVtools
// implements it.
class ElegooGOOArchive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit ElegooGOOArchive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// The GOO run-length encoding of one 8-bit gray layer, with its 0x55 magic and checksum.
std::vector<uint8_t> goo_encode_layer(const uint8_t *pixels, size_t count);

} // namespace Slic3r
