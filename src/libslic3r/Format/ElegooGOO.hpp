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

    bool stores_layer_exposures() const override { return true; }
    bool stores_layer_heights() const override { return true; }

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// The Elegoo GOO V5.1 format, read by the Jupiter 2. Little endian, with the V3 header followed by index tables
// for the layer settings, the layer images and the resin, each layer image cut into vertical halves encoded
// with 3-bit gray VUF runs, and an MD5 of the file at the end. The layout follows UVtools' GooV5File.
class ElegooGOO5Archive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit ElegooGOO5Archive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    bool stores_layer_exposures() const override { return true; }
    bool stores_layer_heights() const override { return true; }

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// The GOO run-length encoding of one 8-bit gray layer, with its 0x55 magic and checksum.
std::vector<uint8_t> goo_encode_layer(const uint8_t *pixels, size_t count);

// The GOO V5 block of one partition: columns x0 to x0 + part_width of a width x height 8-bit gray image,
// encoded as 3-bit gray VUF runs after the 0x55 magic and followed by the checksum byte.
std::vector<uint8_t> goo5_encode_partition(const uint8_t *pixels, size_t width, size_t height, size_t x0, size_t part_width);

// The MD5 of data as lowercase hex, as GOO V5 files end with it.
std::string goo5_checksum(const std::vector<uint8_t> &data);

} // namespace Slic3r
