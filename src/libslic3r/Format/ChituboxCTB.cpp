// The layout follows UVtools' ChituboxFile.cs and CtbRleCodec.cs (Copyright (c) Tiago Conceição, sn4k3; AGPLv3).
#include "ChituboxCTB.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "SLAArchiveFormats.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"

namespace Slic3r {

namespace {

constexpr uint32_t     MAGIC_CTB          = 0x12FD0086;
constexpr uint32_t     VERSION            = 3;
constexpr unsigned int LARGE_PREVIEW_W    = 400;
constexpr unsigned int LARGE_PREVIEW_H    = 300;
constexpr unsigned int SMALL_PREVIEW_W    = 200;
constexpr unsigned int SMALL_PREVIEW_H    = 125;
constexpr uint32_t     CTB_HEADER_SIZE        = 112;
constexpr uint32_t     PRINT_PARAMS_SIZE  = 60;
constexpr uint32_t     SLICER_INFO_SIZE   = 76; // without the machine name that follows it
constexpr uint32_t     LAYER_DEF_SIZE     = 36;
constexpr uint32_t     LAYER_DEF_EX_SIZE  = LAYER_DEF_SIZE + 48;
constexpr uint32_t     MAX_RUN            = 0xFFFFFFF;

struct CTBRasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        return sla::EncodedRaster(ctb_encode_layer(static_cast<const uint8_t *>(ptr), w * h * num_components), "ctb");
    }
};

// One run: the 7-bit gray, with the high bit set when a length follows in 1 to 4 bytes.
void add_run(std::vector<uint8_t> &out, uint32_t length, uint8_t gray7)
{
    while (length > 0) {
        const uint32_t run = std::min(length, MAX_RUN);
        length -= run;
        if (run == 1) {
            out.push_back(gray7);
            continue;
        }
        out.push_back(uint8_t(gray7 | 0x80));
        if (run <= 0x7F)
            out.push_back(uint8_t(run));
        else if (run <= 0x3FFF) {
            out.push_back(uint8_t((run >> 8) | 0x80));
            out.push_back(uint8_t(run));
        } else if (run <= 0x1FFFFF) {
            out.push_back(uint8_t((run >> 16) | 0xC0));
            out.push_back(uint8_t(run >> 8));
            out.push_back(uint8_t(run));
        } else {
            out.push_back(uint8_t((run >> 24) | 0xE0));
            out.push_back(uint8_t(run >> 16));
            out.push_back(uint8_t(run >> 8));
            out.push_back(uint8_t(run));
        }
    }
}

// The time from the end of one exposure to the start of the next: the lift, the retract and the waits.
float light_off_delay(const MSLAPrintSettings &s, bool bottom) { return std::round(s.off_time_s(bottom) * 100.f) / 100.f; }

} // namespace

// The thumbnail of size w x h as Chitubox's run-length encoded 15-bit color, top row first. Each pixel is
// (b >> 3) | (g >> 2) << 5 | (r >> 3) << 11 with bit 5 marking a run, whose length follows.
std::vector<uint8_t> ctb_encode_preview(const ThumbnailsList &thumbnails, unsigned int w, unsigned int h)
{
    const ThumbnailData *thumb = nullptr;
    for (const ThumbnailData &t : thumbnails)
        if (t.is_valid() && t.width == w && t.height == h)
            thumb = &t;

    constexpr uint16_t REPEAT = 0x20;
    constexpr uint32_t LIMIT  = 0xFFF;
    std::vector<uint8_t> out;
    auto flush = [&out](uint32_t rep, uint16_t color) {
        auto put16 = [&out](uint16_t v) {
            out.push_back(uint8_t(v));
            out.push_back(uint8_t(v >> 8));
        };
        if (rep == 0)
            return;
        if (rep <= 2) {
            for (uint32_t i = 0; i < rep; ++i)
                put16(uint16_t(color & ~REPEAT));
            return;
        }
        put16(uint16_t(color | REPEAT));
        put16(uint16_t((rep - 1) | 0x3000));
    };
    uint16_t color = 0;
    uint32_t rep   = 0;
    for (unsigned int y = 0; y < h; ++y)
        for (unsigned int x = 0; x < w; ++x) {
            uint16_t c = 0;
            if (thumb != nullptr) {
                // Rendered thumbnails are stored bottom row first.
                const unsigned char *rgba = &thumb->pixels[4 * (size_t(h - 1 - y) * w + x)];
                c = uint16_t((rgba[2] >> 3) | ((rgba[1] >> 2) << 5) | ((rgba[0] >> 3) << 11));
            }
            if (c == color && rep > 0) {
                if (++rep == LIMIT) {
                    flush(rep, color);
                    rep = 0;
                }
            } else {
                flush(rep, color);
                color = c;
                rep   = 1;
            }
        }
    flush(rep, color);
    return out;
}

std::vector<uint8_t> ctb_encode_layer(const uint8_t *pixels, size_t count)
{
    std::vector<uint8_t> out;
    out.reserve(count / 64 + 16);
    // The encoder starts from white, so an image that begins white starts with a white run.
    uint8_t  gray7  = 0x7F;
    uint32_t stride = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t g = pixels[i] >> 1;
        if (g == gray7)
            ++stride;
        else {
            add_run(out, stride, gray7);
            gray7  = g;
            stride = 1;
        }
    }
    add_run(out, stride, gray7);
    // The archive keeps every layer until the print changes: give back the unused part of the reserve.
    out.shrink_to_fit();
    return out;
}

void ctb_crypt_layer(uint32_t key, uint32_t layer_index, uint8_t *data, size_t size)
{
    if (key == 0)
        return;
    const uint32_t init = key * 0x2D83CDACu + 0xD8A83423u;
    uint32_t       xkey = (layer_index * 0x1E1530CDu + 0xEC3D47CDu) * init;
    size_t         i    = 0;
    for (; i + 4 <= size; i += 4) {
        for (size_t b = 0; b < 4; ++b)
            data[i + b] ^= uint8_t(xkey >> (8 * b));
        xkey += init;
    }
    for (int shift = 0; i < size; ++i, shift += 8)
        data[i] ^= uint8_t(xkey >> shift);
}

void ctb_crypt_layer(uint32_t key, uint32_t layer_index, std::vector<uint8_t> &data) { ctb_crypt_layer(key, layer_index, data.data(), data.size()); }

std::unique_ptr<sla::RasterBase> ChituboxCTBArchive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder ChituboxCTBArchive::get_encoder() const { return CTBRasterEncoder{}; }

void ChituboxCTBArchive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds ChituboxCTBArchive::thumbnail_sizes() const
{
    return {Vec2d(LARGE_PREVIEW_W, LARGE_PREVIEW_H), Vec2d(SMALL_PREVIEW_W, SMALL_PREVIEW_H)};
}

void ChituboxCTBArchive::export_print(const std::string    &fname,
                                      const SLAPrint       &print,
                                      const ThumbnailsList &thumbnails,
                                      const std::string & /*projectname*/)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const auto             *model_opt   = print.full_print_config().option<ConfigOptionString>("printer_model");
    const std::string       machine     = model_opt != nullptr ? model_opt->value : std::string();
    const float bottom_light_off = light_off_delay(s, true);
    const float light_off        = light_off_delay(s, false);

    std::mt19937   rng(std::random_device{}());
    const uint32_t key = std::uniform_int_distribution<uint32_t>(0xFF, 0x7FFFFFFE)(rng);

    const std::vector<uint8_t> large = ctb_encode_preview(thumbnails, LARGE_PREVIEW_W, LARGE_PREVIEW_H);
    const std::vector<uint8_t> small = ctb_encode_preview(thumbnails, SMALL_PREVIEW_W, SMALL_PREVIEW_H);
    const uint32_t large_offset   = CTB_HEADER_SIZE;
    const uint32_t small_offset   = large_offset + 32 + uint32_t(large.size());
    const uint32_t params_offset  = small_offset + 32 + uint32_t(small.size());
    const uint32_t slicer_offset  = params_offset + PRINT_PARAMS_SIZE;
    const uint32_t layers_offset  = slicer_offset + SLICER_INFO_SIZE + uint32_t(machine.size());

    MSLABuffer out(false);
    out.u32(MAGIC_CTB);
    out.u32(VERSION);
    out.f32(s.display_width_mm);
    out.f32(s.display_height_mm);
    out.f32(s.machine_z_mm);
    out.u32(0);
    out.u32(0);
    out.f32(layer_count > 0 ? s.layer_z(layer_count - 1) : 0.f); // total height
    out.f32(s.layer_height_mm);
    out.f32(s.exposure_s);
    out.f32(s.bottom_exposure_s);
    out.f32(light_off);
    out.u32(s.bottom_layers);
    out.u32(s.res_x);
    out.u32(s.res_y);
    out.u32(large_offset);
    out.u32(layers_offset);
    out.u32(layer_count);
    out.u32(small_offset);
    out.u32(s.print_time_s);
    out.u32(m_cfg.display_mirror_x.getBool() ? 1 : 0); // projector type: the layer images are mirrored
    out.u32(params_offset);
    out.u32(PRINT_PARAMS_SIZE);
    out.u32(1); // anti-aliasing level: CTB stores gray levels in the layer data
    out.u16(255); // light PWM
    out.u16(255); // bottom light PWM
    out.u32(key);
    out.u32(slicer_offset);
    out.u32(SLICER_INFO_SIZE);

    for (const auto &[preview, w, h, offset] : {std::tuple(&large, LARGE_PREVIEW_W, LARGE_PREVIEW_H, large_offset),
                                                std::tuple(&small, SMALL_PREVIEW_W, SMALL_PREVIEW_H, small_offset)}) {
        out.u32(w);
        out.u32(h);
        out.u32(offset + 32);
        out.u32(uint32_t(preview->size()));
        for (int i = 0; i < 4; ++i)
            out.u32(0);
        out.bytes(preview->data(), preview->size());
    }

    out.f32(s.bottom_lift_mm);
    out.f32(s.bottom_lift_speed);
    out.f32(s.lift_mm);
    out.f32(s.lift_speed);
    out.f32(s.retract_speed);
    out.f32(s.volume_ml);
    out.f32(s.weight_g);
    out.f32(s.cost);
    out.f32(bottom_light_off);
    out.f32(light_off);
    out.u32(s.bottom_layers);
    for (int i = 0; i < 4; ++i)
        out.u32(0);

    for (int i = 0; i < 7; ++i)
        out.f32(0.f); // second lift and retract stages and rest time, version 4 only
    out.u32(slicer_offset + SLICER_INFO_SIZE); // machine name address
    out.u32(uint32_t(machine.size()));
    out.u8(0x0F); // anti-aliasing flag
    out.u16(0);
    // Per-layer settings, for layers with their own exposure time or height: UVtools writes the version times 0x10.
    out.u8(s.has_layer_settings() ? uint8_t(VERSION * 0x10) : uint8_t(0));
    out.u32(uint32_t(std::chrono::duration_cast<std::chrono::minutes>(std::chrono::system_clock::now().time_since_epoch()).count()));
    out.u32(1);          // anti-aliasing level
    out.u32(0x01090000); // Chitubox version the layout matches
    out.f32(0.f);        // rest after retract
    out.f32(0.f);        // rest after second lift
    out.u32(0);          // transition layers
    out.u32(0);          // version 4 parameters address
    out.u32(0);
    out.u32(0);
    out.bytes(machine.data(), machine.size());

    // The layer table, then each layer's extended record followed by its data.
    out.reserve_layers(m_layers);
    const size_t table_offset = out.size();
    for (uint32_t i = 0; i < layer_count * LAYER_DEF_SIZE; ++i)
        out.u8(0);
    for (uint32_t i = 0; i < layer_count; ++i) {
        const bool  bottom = s.is_bottom(i);
        const float lift   = bottom ? s.bottom_lift_mm : s.lift_mm;
        const float speed  = bottom ? s.bottom_lift_speed : s.lift_speed;
        const auto  *rle    = static_cast<const uint8_t *>(m_layers[i].data());
        const size_t size   = m_layers[i].size();

        MSLABuffer def(false);
        def.f32(s.layer_z(i));
        def.f32(s.exposure(i));
        def.f32(bottom ? bottom_light_off : light_off);
        def.u32(uint32_t(out.size() + LAYER_DEF_EX_SIZE)); // data address
        def.u32(uint32_t(size));
        def.u32(0); // page
        def.u32(LAYER_DEF_EX_SIZE);
        def.u32(0);
        def.u32(0);
        out.set_bytes(table_offset + size_t(i) * LAYER_DEF_SIZE, def.data());

        out.bytes(def.data().data(), def.size());
        out.u32(LAYER_DEF_EX_SIZE + uint32_t(size));
        out.f32(lift);
        out.f32(speed);
        out.f32(0.f); // second lift
        out.f32(0.f);
        out.f32(s.retract_speed);
        out.f32(0.f); // second retract
        out.f32(0.f);
        out.f32(0.f); // rest times, version 4 only
        out.f32(0.f);
        out.f32(0.f);
        out.f32(255.f); // light PWM
        // Scrambled in place, in the file.
        const size_t data_at = out.size();
        out.bytes(rle, size);
        ctb_crypt_layer(key, i, out.bytes_at(data_at), size);
    }
    out.save(fname);
}

} // namespace Slic3r
