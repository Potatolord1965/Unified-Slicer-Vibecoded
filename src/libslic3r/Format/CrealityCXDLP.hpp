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

// The Creality CXDLP format (version 3), read by the Halot printers up to the Halot Max and Ray. Big
// endian, with each layer stored as vertical lines of one gray value. The layout follows UVtools'
// CrealityCXDLPFile (AGPLv3), the reference implementation of this format.
class CrealityCXDLPArchive : public SLAArchive
{
    SLAPrinterConfig m_cfg;

protected:
    std::unique_ptr<sla::RasterBase> create_raster() const override;
    sla::RasterEncoder               get_encoder() const override;

public:
    explicit CrealityCXDLPArchive(const SLAPrinterConfig &cfg) : m_cfg(cfg) {}

    void apply(const SLAPrinterConfig &cfg) override;

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;

    Vec2ds thumbnail_sizes() const override;
};

// The lines of one 8-bit gray layer of w x h pixels, row by row: every run of one non-black gray value
// down a column, column by column, as 6 bytes each (13-bit start row, 13-bit end row, 14-bit column, gray).
std::vector<uint8_t> cxdlp_encode_layer(const uint8_t *pixels, size_t w, size_t h);

// The printer code the Halot firmware checks (CL-89, CL925), taken from the printer model name.
// The name itself when it holds no code.
std::string cxdlp_printer_code(const std::string &printer_model);

} // namespace Slic3r
