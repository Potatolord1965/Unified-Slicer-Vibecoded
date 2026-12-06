// The writer is ported from PrusaSlicer's AnycubicSLA.cpp
// (Copyright (c) 2023 Mimoja, Prusa Research 2022 Tomáš Mészáros, Lukáš Hejl, 2022 ole00; AGPLv3 or higher).
#include "AnycubicSLA.hpp"

#include <cstddef>
#include <memory>
#include <utility>
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"

#include <cstdint>
#include <vector>

#include "SLAArchiveFormats.hpp"

namespace Slic3r {

namespace {

constexpr unsigned int PREVIEW_W = 224;
constexpr unsigned int PREVIEW_H = 168;

// Run-length encoding of 4-bit gray: fully black or white runs take two bytes and up to 0xFFF
// pixels, anti-aliased runs one byte and up to 15 pixels.
struct AnycubicRasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        const size_t         size = w * h * num_components;
        const auto          *src  = static_cast<const uint8_t *>(ptr);
        const uint8_t       *end  = src + size;
        std::vector<uint8_t> dst;
        dst.reserve(size / 8);
        while (src < end) {
            const uint8_t pixel   = *src & 0xF0;
            const size_t  max_len = (pixel == 0 || pixel == 0xF0) ? 0xFFF : 0xF;
            size_t        len     = 0;
            while (src < end && len < max_len && (*src & 0xF0) == pixel) {
                ++len;
                ++src;
            }
            if (pixel == 0 || pixel == 0xF0) {
                dst.push_back(uint8_t(pixel | (len >> 8)));
                dst.push_back(uint8_t(len & 0xFF));
            } else
                dst.push_back(uint8_t(pixel | len));
        }
        return sla::EncodedRaster(std::move(dst), "pwimg");
    }
};

void write_tag(MSLABuffer &out, const char *tag)
{
    out.text(tag, 12);
}

} // namespace

std::unique_ptr<sla::RasterBase> AnycubicSLAArchive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder AnycubicSLAArchive::get_encoder() const { return AnycubicRasterEncoder{}; }

void AnycubicSLAArchive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds AnycubicSLAArchive::thumbnail_sizes() const { return {Vec2d(PREVIEW_W, PREVIEW_H)}; }

void AnycubicSLAArchive::export_print(const std::string    &fname,
                                      const SLAPrint       &print,
                                      const ThumbnailsList &thumbnails,
                                      const std::string & /*projectname*/)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);

    constexpr uint32_t intro_size        = 12 + 9 * 4;
    constexpr uint32_t header_size       = 12 + 4 + 20 * 4;
    constexpr uint32_t preview_size      = 12 + 4 + 3 * 4 + PREVIEW_W * PREVIEW_H * 2;
    constexpr uint32_t layers_head_size  = 12 + 4 + 4;
    constexpr uint32_t layer_record_size = 8 * 4;
    const uint32_t     preview_offset    = intro_size + header_size;
    const uint32_t     layers_offset     = preview_offset + preview_size;
    const uint32_t     image_offset      = layers_offset + layers_head_size + layer_record_size * layer_count;

    MSLABuffer out(false);
    write_tag(out, "ANYCUBIC");
    out.u32(1); // version
    out.u32(4); // number of tables
    out.u32(intro_size);
    out.u32(0); // software data, unused in version 1
    out.u32(preview_offset);
    out.u32(0); // layer colors, unused in version 1
    out.u32(layers_offset);
    out.u32(0); // extra data, unused in version 1
    out.u32(image_offset);

    write_tag(out, "HEADER");
    out.u32(header_size - 16);
    out.f32(s.pixel_size_um);
    out.f32(s.layer_height_mm);
    out.f32(s.exposure_s);
    out.f32(s.wait_before_exposure);
    out.f32(s.bottom_exposure_s);
    out.f32(float(s.bottom_layers));
    out.f32(s.lift_mm);
    out.f32(s.lift_speed / 60.f);
    out.f32(s.retract_speed / 60.f);
    out.f32(s.volume_ml);
    out.u32(1); // anti-aliasing
    out.u32(s.res_x);
    out.u32(s.res_y);
    out.f32(s.weight_g);
    out.f32(s.cost);
    out.u32('$');
    out.u32(0); // per-layer settings
    out.u32(s.print_time_s);
    out.u32(0); // transition layers
    out.u32(0); // transition type

    write_tag(out, "PREVIEW");
    out.u32(preview_size - 16);
    out.u32(PREVIEW_W);
    out.u32(42); // dpi
    out.u32(PREVIEW_H);
    write_rgb565_thumbnail(out, thumbnails, PREVIEW_W, PREVIEW_H, true);

    write_tag(out, "LAYERDEF");
    out.u32(image_offset - layers_offset - 16);
    out.u32(layer_count);
    uint32_t offset = image_offset;
    for (size_t i = 0; i < m_layers.size(); ++i) {
        const bool bottom = s.is_bottom(i);
        out.u32(offset);
        out.u32(uint32_t(m_layers[i].size()));
        out.f32(bottom ? s.bottom_lift_mm : s.lift_mm);
        out.f32((bottom ? s.bottom_lift_speed : s.lift_speed) / 60.f);
        out.f32(bottom ? s.bottom_exposure_s : s.exposure_s);
        out.f32(i == 0 ? s.bottom_height_mm : s.layer_height_mm);
        out.f32(0.f);
        out.f32(0.f);
        offset += uint32_t(m_layers[i].size());
    }
    for (const sla::EncodedRaster &layer : m_layers)
        out.bytes(layer.data(), layer.size());

    out.save(fname);
}

} // namespace Slic3r
