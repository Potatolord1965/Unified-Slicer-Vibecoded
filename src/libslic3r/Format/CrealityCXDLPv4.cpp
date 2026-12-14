// The layout follows UVtools' CrealityCXDLPv4File.cs (Copyright (c) Tiago Conceição, sn4k3; AGPLv3).
#include "CrealityCXDLPv4.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ChituboxCTB.hpp"
#include "CrealityCXDLP.hpp"
#include "SLAArchiveFormats.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {

namespace {

constexpr char         MAGIC[]           = "CXSW3DV2"; // stored with its terminating zero
constexpr uint16_t     VERSION           = 4;
constexpr unsigned int SMALL_PREVIEW     = 120;
constexpr unsigned int LARGE_PREVIEW     = 300;
constexpr uint32_t     PREVIEW_DEF_SIZE  = 32;
constexpr uint32_t     PRINT_PARAMS_SIZE = 68;
constexpr uint32_t     SLICER_INFO_SIZE  = 76;
constexpr uint32_t     LAYER_DEF_SIZE    = 40;
constexpr uint32_t     LAYER_DEF_EX_SIZE = 44;
constexpr float        LIGHT_PWM         = 255.f;

struct CXDLPv4RasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        return sla::EncodedRaster(ctb_encode_layer(static_cast<const uint8_t *>(ptr), w * h * num_components), "cxdlpv4");
    }
};

// The area of the layer's largest island outline in mm², times 1000, as the format stores it.
uint32_t largest_area(const SLAPrint &print, size_t layer)
{
    if (layer >= print.print_layers().size())
        return 0;
    double area = 0.;
    for (const ExPolygon &island : print.print_layers()[layer].transformed_slices())
        area = std::max(area, std::abs(island.contour.area()));
    return uint32_t(area * SCALING_FACTOR * SCALING_FACTOR * 1000.);
}

} // namespace

uint32_t cxdlpv4_checksum(const std::vector<uint8_t> &data)
{
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int j = 0; j < 8; ++j)
                v = (v & 1) ? (v >> 1) ^ 0xEDB88320u : v >> 1;
            t[i] = v;
        }
        return t;
    }();
    uint32_t sum = 0;
    for (uint8_t b : data)
        sum = table[uint8_t(sum) ^ b] ^ (sum >> 8);
    return sum;
}

std::unique_ptr<sla::RasterBase> CrealityCXDLPv4Archive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder CrealityCXDLPv4Archive::get_encoder() const { return CXDLPv4RasterEncoder{}; }

void CrealityCXDLPv4Archive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds CrealityCXDLPv4Archive::thumbnail_sizes() const { return {Vec2d(SMALL_PREVIEW, SMALL_PREVIEW), Vec2d(LARGE_PREVIEW, LARGE_PREVIEW)}; }

void CrealityCXDLPv4Archive::export_print(const std::string    &fname,
                                          const SLAPrint       &print,
                                          const ThumbnailsList &thumbnails,
                                          const std::string & /*projectname*/)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const auto             *model_opt   = print.full_print_config().option<ConfigOptionString>("printer_model");
    const std::string       machine     = cxdlp_printer_code(model_opt != nullptr ? model_opt->value : std::string());

    MSLABuffer out(false);
    // The magic, version and printer model are big endian, the rest little endian.
    out.bytes(std::array<uint8_t, 4>{0, 0, 0, uint8_t(sizeof(MAGIC))}.data(), 4);
    out.bytes(MAGIC, sizeof(MAGIC));
    out.bytes(std::array<uint8_t, 2>{uint8_t(VERSION >> 8), uint8_t(VERSION)}.data(), 2);
    const auto name_size = uint32_t(machine.size() + 1);
    out.bytes(std::array<uint8_t, 4>{uint8_t(name_size >> 24), uint8_t(name_size >> 16), uint8_t(name_size >> 8), uint8_t(name_size)}.data(), 4);
    out.bytes(machine.c_str(), name_size);
    out.u16(uint16_t(s.res_x));
    out.u16(uint16_t(s.res_y));
    out.f32(s.display_width_mm);
    out.f32(s.display_height_mm);
    out.f32(s.machine_z_mm);
    out.f32(layer_count > 0 ? s.layer_z(layer_count - 1) : 0.f); // print height
    out.f32(s.layer_height_mm);
    out.u32(s.bottom_layers);
    const size_t small_offset_at = out.size();
    out.u32(0); // small preview address
    const size_t layers_offset_at = out.size();
    out.u32(0); // layer table address
    out.u32(layer_count);
    const size_t large_offset_at = out.size();
    out.u32(0); // large preview address
    out.u32(s.print_time_s);
    out.u32(m_cfg.display_mirror_x.getBool() ? 1 : 0); // projector type: the layer images are mirrored
    const size_t params_offset_at = out.size();
    out.u32(0); // print parameters address
    out.u32(PRINT_PARAMS_SIZE);
    out.u32(1); // anti-aliasing level: the layer data stores gray levels
    out.u16(uint16_t(LIGHT_PWM));
    out.u16(uint16_t(LIGHT_PWM)); // bottom
    out.u32(0); // encryption key: none
    const size_t slicer_offset_at = out.size();
    out.u32(0); // slicer info address
    out.u32(SLICER_INFO_SIZE);

    for (const auto &[size, offset_at] : {std::pair(SMALL_PREVIEW, small_offset_at), std::pair(LARGE_PREVIEW, large_offset_at)}) {
        const std::vector<uint8_t> preview = ctb_encode_preview(thumbnails, size, size);
        out.set_u32(offset_at, uint32_t(out.size()));
        out.u32(size);
        out.u32(size);
        out.u32(uint32_t(out.size() + PREVIEW_DEF_SIZE - 8)); // the image follows this record
        out.u32(uint32_t(preview.size()));
        for (int i = 0; i < 4; ++i)
            out.u32(0);
        out.bytes(preview.data(), preview.size());
    }

    // Lift heights are stored as the whole lift, both stages together.
    out.set_u32(params_offset_at, uint32_t(out.size()));
    out.f32(s.lift1(true) + s.lift2(true));
    out.f32(s.lift1_speed(true));
    out.f32(s.lift1(false) + s.lift2(false));
    out.f32(s.lift1_speed(false));
    out.f32(s.retract_speed);
    out.f32(s.volume_ml);
    out.f32(s.weight_g);
    out.f32(s.cost);
    out.f32(0.f); // bottom light-off delay: the waits below are used instead
    out.f32(0.f); // light-off delay
    out.u32(s.bottom_layers);
    out.f32(s.exposure_s);
    out.f32(s.bottom_exposure_s);
    for (int i = 0; i < 4; ++i)
        out.u32(0);

    out.set_u32(slicer_offset_at, uint32_t(out.size()));
    out.f32(s.lift2(true));
    out.f32(s.lift2_speed_stored(true));
    out.f32(s.lift2(false));
    out.f32(s.lift2_speed_stored(false));
    out.f32(s.retract2(false));
    out.f32(s.retract2_speed_stored(false));
    out.f32(s.wait_after_lift);
    out.u32(0); // per-layer settings off
    out.u32(uint32_t(std::chrono::duration_cast<std::chrono::minutes>(std::chrono::system_clock::now().time_since_epoch()).count()));
    out.u32(1); // anti-aliasing level
    out.u32(0); // software version
    out.f32(s.wait_before_exposure); // rest after retract
    out.f32(s.wait_after_exposure);  // rest before lift
    out.f32(s.exposure_s);
    out.f32(s.bottom_exposure_s);
    out.f32(s.wait_after_lift); // rest after the second lift stage
    out.u32(0);                 // transition layers
    out.u32(0);
    out.u32(0);

    // The layer table, then each layer's extended record followed by its data.
    const size_t table_offset = out.size();
    out.set_u32(layers_offset_at, uint32_t(table_offset));
    out.bytes(std::vector<uint8_t>(size_t(layer_count) * LAYER_DEF_SIZE, 0).data(), size_t(layer_count) * LAYER_DEF_SIZE);
    for (uint32_t i = 0; i < layer_count; ++i) {
        const bool  bottom = s.is_bottom(i);
        const auto *rle    = static_cast<const uint8_t *>(m_layers[i].data());

        MSLABuffer def(false);
        def.f32(s.layer_z(i));
        def.f32(bottom ? s.bottom_exposure_s : s.exposure_s);
        def.f32(0.f); // light-off delay
        def.u32(uint32_t(out.size()));
        def.u32(LAYER_DEF_EX_SIZE + uint32_t(m_layers[i].size()));
        def.u32(0); // data type: run-length layers
        def.u32(0); // centroid distance
        def.u32(largest_area(print, i));
        def.u32(0);
        def.u32(0);
        out.set_bytes(table_offset + size_t(i) * LAYER_DEF_SIZE, def.data());

        out.f32(s.lift1(bottom) + s.lift2(bottom));
        out.f32(s.lift1_speed(bottom));
        out.f32(s.lift2(bottom));
        out.f32(s.lift2_speed_stored(bottom));
        out.f32(s.retract_speed);
        out.f32(s.retract2(bottom));
        out.f32(s.retract2_speed_stored(bottom));
        out.f32(s.wait_after_exposure); // rest before lift
        out.f32(s.wait_after_lift);
        out.f32(s.wait_before_exposure); // rest after retract
        out.f32(LIGHT_PWM);
        out.bytes(rle, m_layers[i].size());
    }

    const uint32_t sum = cxdlpv4_checksum(out.data());
    out.bytes(std::array<uint8_t, 4>{uint8_t(sum >> 24), uint8_t(sum >> 16), uint8_t(sum >> 8), uint8_t(sum)}.data(), 4);
    out.save(fname);
}

} // namespace Slic3r
