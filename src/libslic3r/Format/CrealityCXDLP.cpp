// The layout follows UVtools' CrealityCXDLPFile.cs (Copyright (c) Tiago Conceição, sn4k3; AGPLv3).
#include "CrealityCXDLP.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "SLAArchiveFormats.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r_version.h"

namespace Slic3r {

namespace {

constexpr unsigned int SMALL_PREVIEW = 116;
constexpr unsigned int BIG_PREVIEW   = 290;
constexpr char         MAGIC[]       = "CXSW3DV2"; // stored with its terminating zero
constexpr uint8_t      PAGE_BREAK[2] = {0x0D, 0x0A};
constexpr size_t       MAX_ROWS      = 1 << 13;
constexpr size_t       MAX_COLUMNS   = 1 << 14;

struct CXDLPRasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t /*num_components*/)
    {
        return sla::EncodedRaster(cxdlp_encode_layer(static_cast<const uint8_t *>(ptr), w, h), "cxdlp");
    }
};

void add_line(std::vector<uint8_t> &out, size_t start_y, size_t end_y, size_t x, uint8_t gray)
{
    out.push_back(uint8_t(start_y >> 5));
    out.push_back(uint8_t((start_y << 3) | (end_y >> 10)));
    out.push_back(uint8_t(end_y >> 2));
    out.push_back(uint8_t((end_y << 6) | (x >> 8)));
    out.push_back(uint8_t(x));
    out.push_back(gray);
}

// A string with a 32-bit length in front and a terminating zero, as the format stores names.
void add_name(MSLABuffer &out, const std::string &name)
{
    out.u32(uint32_t(name.size() + 1));
    out.bytes(name.c_str(), name.size() + 1);
}

// A number as UTF-16BE text with a 32-bit byte length in front, rounded to decimals places, without
// trailing zeros ("198.14", "192", "0.05").
void add_number_text(MSLABuffer &out, double value, int decimals)
{
    const long long scale = decimals == 3 ? 1000 : 100;
    const long long v     = std::llround(value * double(scale));
    std::string     text  = std::to_string(v / scale);
    long long       frac  = v % scale;
    if (frac != 0) {
        std::string digits = std::to_string(frac);
        digits.insert(0, size_t(decimals) - digits.size(), '0');
        digits.erase(digits.find_last_not_of('0') + 1);
        text += "." + digits;
    }
    out.u32(uint32_t(2 * text.size()));
    for (char c : text) {
        out.u8(0);
        out.u8(uint8_t(c));
    }
}

void add_le16(MSLABuffer &out, uint16_t v)
{
    out.u8(uint8_t(v));
    out.u8(uint8_t(v >> 8));
}

void add_le32(MSLABuffer &out, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        out.u8(uint8_t(v >> (8 * i)));
}

uint16_t to_u16(float v) { return uint16_t(std::clamp(std::lround(v), 0L, 0xFFFFL)); }

// CRC-32 (polynomial 0xEDB88320) of the file, started at 0 and without the final inversion.
uint32_t cxdlp_checksum(const std::vector<uint8_t> &data)
{
    std::array<uint32_t, 256> table;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t v = i;
        for (int j = 0; j < 8; ++j)
            v = (v & 1) ? (v >> 1) ^ 0xEDB88320u : v >> 1;
        table[i] = v;
    }
    uint32_t sum = 0;
    for (uint8_t b : data)
        sum = table[uint8_t(sum) ^ b] ^ (sum >> 8);
    return sum;
}

} // namespace

std::vector<uint8_t> cxdlp_encode_layer(const uint8_t *pixels, size_t w, size_t h)
{
    if (w > MAX_COLUMNS || h > MAX_ROWS)
        throw Slic3r::RuntimeError("The printer's display is too large for the CXDLP format");

    // Columns are scanned in blocks, reading the rows in order, so the image is read row by row.
    constexpr size_t                  BLOCK = 64;
    std::vector<uint8_t>              out;
    std::array<std::vector<uint8_t>, BLOCK> lines;
    std::array<uint8_t, BLOCK>        color;
    std::array<size_t, BLOCK>         start;
    for (size_t x0 = 0; x0 < w; x0 += BLOCK) {
        const size_t n = std::min(BLOCK, w - x0);
        for (size_t k = 0; k < n; ++k) {
            lines[k].clear();
            color[k] = 0;
            start[k] = 0;
        }
        for (size_t y = 0; y <= h; ++y) {
            const uint8_t *row = y < h ? pixels + y * w + x0 : nullptr;
            for (size_t k = 0; k < n; ++k) {
                const uint8_t c = row != nullptr ? row[k] : 0;
                if (c == color[k])
                    continue;
                if (color[k] != 0)
                    add_line(lines[k], start[k], y - 1, x0 + k, color[k]);
                color[k] = c;
                start[k] = y;
            }
        }
        for (size_t k = 0; k < n; ++k)
            out.insert(out.end(), lines[k].begin(), lines[k].end());
    }
    return out;
}

std::string cxdlp_printer_code(const std::string &printer_model)
{
    static const std::regex code("(CL|CT)-?[0-9]+[a-zA-Z]?");
    std::smatch             match;
    return std::regex_search(printer_model, match, code) ? match.str() : printer_model;
}

std::unique_ptr<sla::RasterBase> CrealityCXDLPArchive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder CrealityCXDLPArchive::get_encoder() const { return CXDLPRasterEncoder{}; }

void CrealityCXDLPArchive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds CrealityCXDLPArchive::thumbnail_sizes() const { return {Vec2d(SMALL_PREVIEW, SMALL_PREVIEW), Vec2d(BIG_PREVIEW, BIG_PREVIEW)}; }

void CrealityCXDLPArchive::export_print(const std::string    &fname,
                                        const SLAPrint       &print,
                                        const ThumbnailsList &thumbnails,
                                        const std::string & /*projectname*/)
{
    const size_t            layer_count = m_layers.size();
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const DynamicPrintConfig &cfg       = print.full_print_config();
    auto string_opt = [&cfg](const char *key) {
        const auto *opt = cfg.option<ConfigOptionString>(key);
        return opt != nullptr ? opt->value : std::string();
    };
    if (layer_count > 0xFFFF)
        throw Slic3r::RuntimeError("The print has more layers than the CXDLP format can hold");

    MSLABuffer out(true);
    out.u32(sizeof(MAGIC));
    out.bytes(MAGIC, sizeof(MAGIC));
    out.u16(3); // version
    add_name(out, cxdlp_printer_code(string_opt("printer_model")));
    out.u16(uint16_t(layer_count));
    out.u16(uint16_t(s.res_x));
    out.u16(uint16_t(s.res_y));
    for (int i = 0; i < 64; ++i)
        out.u8(0);

    for (unsigned int size : {SMALL_PREVIEW, BIG_PREVIEW, BIG_PREVIEW}) {
        write_rgb565_thumbnail(out, thumbnails, size, size);
        out.bytes(PAGE_BREAK, 2);
    }

    add_number_text(out, s.display_width_mm, 2);
    add_number_text(out, s.display_height_mm, 2);
    add_number_text(out, s.layer_height_mm, 3);
    // Times are whole seconds except the exposure, in tenths; heights whole millimetres; speeds whole mm/s.
    // The printer refuses a zero wait or lift.
    out.u16(to_u16(s.exposure_s * 10.f));
    out.u16(std::max<uint16_t>(1, to_u16(s.wait_before_exposure)));
    out.u16(to_u16(s.bottom_exposure_s));
    out.u16(uint16_t(std::min<uint32_t>(s.bottom_layers, 0xFFFF)));
    out.u16(std::max<uint16_t>(1, to_u16(s.bottom_lift_mm)));
    out.u16(to_u16(s.bottom_lift_speed / 60.f));
    out.u16(std::max<uint16_t>(1, to_u16(s.lift_mm)));
    out.u16(to_u16(s.lift_speed / 60.f));
    out.u16(to_u16(s.retract_speed / 60.f));
    out.u16(255); // bottom light PWM
    out.u16(255); // light PWM

    // The area of each layer's largest island, in thousandths of mm2.
    const auto           &print_layers = print.print_layers();
    std::vector<uint32_t> areas(layer_count, 0);
    for (size_t i = 0; i < layer_count && i < print_layers.size(); ++i) {
        double largest = 0.;
        for (const ExPolygon &island : print_layers[i].transformed_slices())
            largest = std::max(largest, std::abs(island.contour.area()));
        areas[i] = uint32_t(std::lround(largest * SCALING_FACTOR * SCALING_FACTOR * 1000.));
    }
    for (uint32_t area : areas)
        out.u32(area);
    out.bytes(PAGE_BREAK, 2);

    // Version 3 slicer information. Its numbers are little endian.
    add_name(out, std::string(SLIC3R_APP_NAME) + " " + UNIFIED_VERSION);
    const std::string material = string_opt("sla_material_settings_id");
    if (material.empty())
        out.u32(0);
    else
        add_name(out, material);
    out.u8(0);            // distortion compensation off
    add_le32(out, 600);   // distortion compensation thickness
    add_le32(out, 300000); // distortion compensation focal length
    out.u8(1);            // XY profile compensation on
    add_le16(out, 0);     // XY profile compensation value
    out.u8(0);            // Z penetration compensation off
    add_le16(out, 1000);  // Z penetration compensation level
    // The anti-aliasing settings the layer images were drawn with (sla_raster_filter()).
    const sla::RasterFilter filter = sla_raster_filter(m_cfg);
    out.u8(m_cfg.sla_antialiasing.getBool() ? 1 : 0);                          // anti-aliasing on
    out.u8(std::max<uint8_t>(filter.min_grey, 1));                             // anti-aliasing minimum gray
    out.u8(255);                                                               // anti-aliasing maximum gray
    out.u8(filter.blur_radius > 0 ? 1 : 0);                                    // image blur on
    out.u8(filter.blur_radius > 0 ? uint8_t(filter.blur_radius) : uint8_t(2)); // image blur level
    out.bytes(PAGE_BREAK, 2);

    out.reserve_layers(m_layers);
    for (size_t i = 0; i < layer_count; ++i) {
        const sla::EncodedRaster &layer = m_layers[i];
        out.u32(areas[i]);
        out.u32(uint32_t(layer.size() / 6));
        out.bytes(layer.data(), layer.size());
        out.bytes(PAGE_BREAK, 2);
    }

    out.u32(sizeof(MAGIC));
    out.bytes(MAGIC, sizeof(MAGIC));
    out.u32(cxdlp_checksum(out.data()));
    out.save(fname);
}

} // namespace Slic3r
