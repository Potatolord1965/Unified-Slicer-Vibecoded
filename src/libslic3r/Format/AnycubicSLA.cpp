// The writer is ported from PrusaSlicer's AnycubicSLA.cpp
// (Copyright (c) 2023 Mimoja, Prusa Research 2022 Tomáš Mészáros, Lukáš Hejl, 2022 ole00; AGPLv3 or higher).
#include "AnycubicSLA.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r_version.h"

#include <cstdint>
#include <vector>

#include "SLAArchiveFormats.hpp"

namespace Slic3r {

namespace {

constexpr unsigned int PREVIEW_W = 224;
constexpr unsigned int PREVIEW_H = 168;
// The second preview of version 518.
constexpr unsigned int PREVIEW2_W = 330;
constexpr unsigned int PREVIEW2_H = 190;

struct AnycubicRasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        return sla::EncodedRaster(anycubic_encode_layer(static_cast<const uint8_t *>(ptr), w * h * num_components), "pwimg");
    }
};

void write_tag(MSLABuffer &out, const char *tag)
{
    out.text(tag, 12);
}

} // namespace

std::vector<uint8_t> anycubic_encode_layer(const uint8_t *pixels, size_t count)
{
    const uint8_t       *src = pixels;
    const uint8_t       *end = src + count;
    std::vector<uint8_t> dst;
    dst.reserve(count / 8);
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
    // The archive keeps every layer until the print changes: give back the unused part of the reserve.
    dst.shrink_to_fit();
    return dst;
}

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

Vec2ds AnycubicSLAArchive::thumbnail_sizes() const
{
    if (m_version >= 518)
        return {Vec2d(PREVIEW_W, PREVIEW_H), Vec2d(PREVIEW2_W, PREVIEW2_H)};
    return {Vec2d(PREVIEW_W, PREVIEW_H)};
}

uint32_t anycubic_lit_pixels(const uint8_t *data, size_t size)
{
    uint32_t lit = 0;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t pixel = data[i] & 0xF0;
        uint32_t      len   = data[i] & 0x0F;
        if (pixel == 0 || pixel == 0xF0) {
            if (++i >= size)
                break;
            len = (len << 8) | data[i];
        }
        if (pixel != 0)
            lit += len;
    }
    return lit;
}

void AnycubicSLAArchive::export_print(const std::string    &fname,
                                      const SLAPrint       &print,
                                      const ThumbnailsList &thumbnails,
                                      const std::string & /*projectname*/)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const bool              v516        = m_version >= 516;
    const bool              v517        = m_version >= 517;
    const bool              v518        = m_version >= 518;

    const uint32_t file_mark_size = 12 + 4 * (9 + (v516 ? 1 : 0) + (v517 ? 1 : 0) + (v518 ? 2 : 0));
    const uint32_t header_length  = v518 ? 96 : v517 ? 92 : v516 ? 84 : 80;
    constexpr uint32_t preview_size = 12 + 4 + 3 * 4 + PREVIEW_W * PREVIEW_H * 2;
    const uint32_t preview_offset   = file_mark_size + 16 + header_length;
    const uint32_t color_offset     = v516 ? preview_offset + preview_size : 0;
    const uint32_t layers_offset    = preview_offset + preview_size + (v516 ? 4 + 4 + 16 + 4 : 0);

    MSLABuffer out(false);
    write_tag(out, "ANYCUBIC");
    out.u32(m_version);
    out.u32(v518 ? 11 : v517 ? 9 : v516 ? 8 : 4); // number of tables
    out.u32(file_mark_size);                     // header
    const size_t software_slot = out.size();
    out.u32(0);
    out.u32(preview_offset);
    out.u32(color_offset);
    out.u32(layers_offset);
    const size_t extra_slot = out.size();
    out.u32(0);
    const size_t machine_slot = out.size();
    if (v516)
        out.u32(0);
    const size_t image_slot = out.size();
    out.u32(0);
    const size_t model_slot = out.size();
    if (v517)
        out.u32(0);
    const size_t sublayers_slot = out.size();
    if (v518) {
        out.u32(0);
        out.u32(0); // second preview
    }

    write_tag(out, "HEADER");
    out.u32(header_length);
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
    if (v516)
        out.u32(0); // advanced (two-stage motion) mode
    if (v517) {
        out.u16(0); // gray
        out.u16(0); // blur level
        out.u32(0); // resin type
    }
    if (v518)
        out.u32(0); // intelligent exposure

    write_tag(out, "PREVIEW");
    if (v516) {
        // Later versions count the table's name and length in it, name the third field "x" and
        // store red in the high bits, as Photon Workshop does.
        out.u32(preview_size);
        out.u32(PREVIEW_W);
        out.text("x", 4);
        out.u32(PREVIEW_H);
        write_rgb565_thumbnail(out, thumbnails, PREVIEW_W, PREVIEW_H);
    } else {
        out.u32(preview_size - 16);
        out.u32(PREVIEW_W);
        out.u32(42); // dpi
        out.u32(PREVIEW_H);
        write_rgb565_thumbnail(out, thumbnails, PREVIEW_W, PREVIEW_H, true);
    }

    if (v516) {
        // Gray level table for anti-aliasing level 1: every lit level is fully lit.
        out.u32(0);  // full grayscale off
        out.u32(16); // levels
        for (int i = 0; i < 16; ++i)
            out.u8(0xFF);
        out.u32(0);
    }

    constexpr uint32_t layer_record_size = 8 * 4;
    write_tag(out, "LAYERDEF");
    out.u32(4 + layer_record_size * layer_count);
    out.u32(layer_count);
    const size_t layer_table = out.size();
    out.bytes(std::vector<uint8_t>(size_t(layer_record_size) * layer_count, 0).data(), size_t(layer_record_size) * layer_count);

    if (v516) {
        out.set_u32(extra_slot, uint32_t(out.size()));
        write_tag(out, "EXTRA");
        out.u32(24); // as Photon Workshop writes it, whatever the table's size
        // Two-stage lift and retract, with the second stage unused.
        out.u32(2);
        out.f32(s.bottom_lift_mm);
        out.f32(s.bottom_lift_speed / 60.f);
        out.f32(s.retract_speed / 60.f);
        out.f32(0.f);
        out.f32(s.bottom_lift_speed / 60.f);
        out.f32(s.retract_speed / 60.f);
        out.u32(2);
        out.f32(s.lift_mm);
        out.f32(s.lift_speed / 60.f);
        out.f32(s.retract_speed / 60.f);
        out.f32(0.f);
        out.f32(s.lift_speed / 60.f);
        out.f32(s.retract_speed / 60.f);

        const auto       *model_opt = print.full_print_config().option<ConfigOptionString>("printer_model");
        std::string       machine   = model_opt != nullptr ? model_opt->value : std::string();
        const std::string vendor    = "Anycubic ";
        if (machine.compare(0, vendor.size(), vendor) == 0)
            machine.erase(0, vendor.size());

        out.set_u32(machine_slot, uint32_t(out.size()));
        write_tag(out, "MACHINE");
        out.u32(v518 ? 224 : 156);
        out.text(machine, 96);
        out.text("pw0Img", 16);
        out.u32(16);                             // highest anti-aliasing level
        out.u32(v518 ? 15 : v517 ? 7 : 1);       // property fields
        out.f32(s.display_width_mm);
        out.f32(s.display_height_mm);
        out.f32(s.machine_z_mm);
        out.u32(m_max_version);
        out.u32(6506241); // background color
        if (v518) {
            const float pixel_h_um = s.res_y > 0 ? s.display_height_mm / float(s.res_y) * 1000.f : 0.f;
            out.f32(s.pixel_size_um);
            out.f32(pixel_h_um);
            for (int i = 0; i < 8; ++i)
                out.u32(0);
            out.u32(1); // displays
            out.u32(0);
            out.u16(uint16_t(s.res_x));
            out.u16(uint16_t(s.res_y));
            for (int i = 0; i < 4; ++i)
                out.u32(0);
        }
    }

    if (v517) {
        out.set_u32(software_slot, uint32_t(out.size()));
        out.text(SLIC3R_APP_NAME, 32);
        out.u32(164);
        out.text(UNIFIED_VERSION, 32);
        out.text("", 64); // operating system
        out.text("", 32); // OpenGL version

        // Model bounds relative to the display's center.
        BoundingBox bb;
        for (const auto &layer : print.print_layers())
            for (const ExPolygon &island : layer.transformed_slices())
                bb.merge(get_extents(island.contour));
        const auto mm = [](coord_t v) { return float(v * SCALING_FACTOR); };
        const float cx = s.display_width_mm / 2.f, cy = s.display_height_mm / 2.f;
        out.set_u32(model_slot, uint32_t(out.size()));
        write_tag(out, "MODEL");
        out.u32(48);
        out.f32(bb.defined ? mm(bb.min.x()) - cx : 0.f);
        out.f32(bb.defined ? mm(bb.min.y()) - cy : 0.f);
        out.f32(0.f);
        out.f32(bb.defined ? mm(bb.max.x()) - cx : 0.f);
        out.f32(bb.defined ? mm(bb.max.y()) - cy : 0.f);
        out.f32(layer_count > 0 ? s.layer_z(layer_count - 1) : 0.f);
        const auto *supports = print.full_print_config().option("supports_enable");
        out.u32(supports != nullptr && supports->getBool() ? 1 : 0);
        out.f32(0.f); // support density
    }

    constexpr uint32_t sublayer_record_size = 11 * 4;
    size_t             sublayer_table       = 0;
    if (v518) {
        out.set_u32(sublayers_slot, uint32_t(out.size()));
        write_tag(out, "SUBIMGS");
        out.u32(16 + 8 + sublayer_record_size * layer_count);
        out.u32(layer_count);
        out.u32(1); // index
        sublayer_table = out.size();
        out.bytes(std::vector<uint8_t>(size_t(sublayer_record_size) * layer_count, 0).data(), size_t(sublayer_record_size) * layer_count);

        out.set_u32(sublayers_slot + 4, uint32_t(out.size()));
        write_tag(out, "PREVIEW2");
        out.u32(16 + 12 + PREVIEW2_W * PREVIEW2_H * 2);
        out.u32(PREVIEW2_W);
        out.u16(4293); // background colors
        out.u16(0);
        out.u32(PREVIEW2_H);
        write_rgb565_thumbnail(out, thumbnails, PREVIEW2_W, PREVIEW2_H);
    }

    // Layer images follow the tables. Version 1 stores no table after the layer definitions.
    const auto image_offset = uint32_t(out.size());
    out.set_u32(image_slot, image_offset);
    uint32_t offset = image_offset;
    out.reserve_layers(m_layers);
    for (size_t i = 0; i < m_layers.size(); ++i) {
        const sla::EncodedRaster &layer  = m_layers[i];
        const bool                bottom = s.is_bottom(i);
        const auto                size   = uint32_t(layer.size());
        const uint32_t            lit    = v516 ? anycubic_lit_pixels(static_cast<const uint8_t *>(layer.data()), layer.size()) : 0;
        MSLABuffer                rec(false);
        rec.u32(offset);
        rec.u32(size);
        rec.f32(bottom ? s.bottom_lift_mm : s.lift_mm);
        rec.f32((bottom ? s.bottom_lift_speed : s.lift_speed) / 60.f);
        rec.f32(bottom ? s.bottom_exposure_s : s.exposure_s);
        rec.f32(i == 0 ? s.bottom_height_mm : s.layer_height_mm);
        rec.u32(lit);
        rec.u32(0);
        out.set_bytes(layer_table + i * layer_record_size, rec.data());
        if (v518) {
            MSLABuffer sub(false);
            sub.u32(offset);
            sub.u32(size);
            sub.u32(lit);
            out.set_bytes(sublayer_table + i * sublayer_record_size, sub.data());
        }
        out.bytes(layer.data(), layer.size());
        offset += size;
    }

    out.save(fname);
}

} // namespace Slic3r
