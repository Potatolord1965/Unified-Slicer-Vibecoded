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

// The Chitubox CTB format, version 3, read by printers with ChiTu boards (Phrozen Sonic 4K models,
// Creality LD-002/LD-006, the first Elegoo Mars and Saturn, EPAX, QIDI, Peopoly). Little endian, with
// 7-bit gray run-length encoded layers scrambled by the file's key. It is not the encrypted CTB that
// newer boards require. The layout follows UVtools' ChituboxFile (AGPLv3).
class ChituboxCTBArchive : public SLAArchive
{
protected:
    SLAPrinterConfig m_cfg;

    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit ChituboxCTBArchive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    bool stores_layer_exposures() const override { return true; }
    bool stores_layer_heights() const override { return true; }

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// The CTB run-length encoding of one 8-bit gray layer, before scrambling.
std::vector<uint8_t> ctb_encode_layer(const uint8_t *pixels, size_t count);

// The thumbnail of size w x h (black when there is none) as Chitubox's run-length encoded 15-bit color.
std::vector<uint8_t> ctb_encode_preview(const ThumbnailsList &thumbnails, unsigned int w, unsigned int h);

// Scrambles (or unscrambles) the encoded layer layer_index with the file's key. Key 0 leaves it as is.
void ctb_crypt_layer(uint32_t key, uint32_t layer_index, std::vector<uint8_t> &data);
void ctb_crypt_layer(uint32_t key, uint32_t layer_index, uint8_t *data, size_t size);

} // namespace Slic3r
