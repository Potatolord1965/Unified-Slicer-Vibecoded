#include "ElegooGOO.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <utility>
#include <cstddef>
#include <memory>
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"

#include <cstdint>
#include <boost/algorithm/string/replace.hpp>
#include <openssl/md5.h>
#include <vector>

#include "SLAArchiveFormats.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r_version.h"
#include "libslic3r/Time.hpp"

namespace Slic3r {

namespace {

constexpr unsigned int SMALL_PREVIEW = 116;
constexpr unsigned int BIG_PREVIEW   = 290;
constexpr uint8_t      FILE_MAGIC[8] = {0x07, 0x00, 0x00, 0x00, 0x44, 0x4C, 0x50, 0x00};
constexpr uint8_t      DELIMITER[2]  = {0x0D, 0x0A};
constexpr uint8_t      LAYER_MAGIC   = 0x55;

// One run of a single gray value. Byte 0 bits 7-6 give the kind (00 black, 01 gray with the value in
// the next byte, 11 white), bits 5-4 how many more bytes hold the run length, bits 3-0 its low nibble.
void add_run(std::vector<uint8_t> &out, uint8_t color, uint32_t length)
{
    while (length > 0) {
        const uint32_t run   = std::min<uint32_t>(length, 0xFFFFFFF);
        const int      extra = run <= 0xF ? 0 : run <= 0xFFF ? 1 : run <= 0xFFFFF ? 2 : 3;
        uint8_t        first = uint8_t((run & 0xF) | (extra << 4));
        if (color == 0xFF)
            first |= 0b11 << 6;
        else if (color != 0)
            first |= 0b01 << 6;
        out.push_back(first);
        if (color != 0 && color != 0xFF)
            out.push_back(color);
        if (extra >= 3) out.push_back(uint8_t(run >> 20));
        if (extra >= 2) out.push_back(uint8_t(run >> 12));
        if (extra >= 1) out.push_back(uint8_t(run >> 4));
        length -= run;
    }
}

struct GOORasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        return sla::EncodedRaster(goo_encode_layer(static_cast<const uint8_t *>(ptr), w * h * num_components), "goo");
    }
};

// GOO V5 layer images: each layer is cut into vertical partitions, each encoded with the VUF run-length
// codec on 3-bit gray values. Chunks: 01 RUN repeats the last value, 10 DIFF steps it by -32..+31 (0xA0 is +32),
// 00 GRAY sets it for up to 8 pixels.
constexpr uint8_t GOO5_PIXEL_BITS = 3;
constexpr uint8_t GOO5_GRAY_MAX   = (1 << GOO5_PIXEL_BITS) - 1;

void vuf_run(std::vector<uint8_t> &out, uint32_t size)
{
    while (size > 0) {
        const uint32_t n = std::min<uint32_t>(size, 0x10000000);
        const uint32_t v = n - 1;
        if (n <= 0x10)
            out.push_back(uint8_t(0x40 | v));
        else if (n <= 0x1000) {
            out.push_back(uint8_t(0x50 | (v & 0xF)));
            out.push_back(uint8_t(v >> 4));
        } else if (n <= 0x100000) {
            out.push_back(uint8_t(0x60 | (v & 0xF)));
            out.push_back(uint8_t(v >> 4));
            out.push_back(uint8_t(v >> 12));
        } else {
            out.push_back(uint8_t(0x70 | (v & 0xF)));
            out.push_back(uint8_t(v >> 4));
            out.push_back(uint8_t(v >> 12));
            out.push_back(uint8_t(v >> 20));
        }
        size -= n;
    }
}

void vuf_diff(std::vector<uint8_t> &out, int diff) { out.push_back(diff == 32 ? uint8_t(0xA0) : uint8_t(0x80 | (diff + 32))); }

void vuf_gray(std::vector<uint8_t> &out, uint32_t run, uint8_t value)
{
    run = std::min<uint32_t>(run, 8);
    if (run <= 7 && value < 7)
        out.push_back(uint8_t((run << 3) | value));
    else if (run <= 7 && value == GOO5_GRAY_MAX)
        out.push_back(uint8_t((run << 3) | 0x07));
    else {
        out.push_back(uint8_t(run - 1));
        out.push_back(value);
    }
}

// One run of value after a run of prev, as UVtools' VufCodec writes it.
void vuf_chunk(std::vector<uint8_t> &out, uint32_t run, uint8_t value, uint8_t prev)
{
    const int diff = int(value) - int(prev);
    if (diff == 0)
        vuf_run(out, run);
    else if (run == 1 && diff >= -32 && diff <= 32)
        vuf_diff(out, diff);
    else if (run <= 7) // 3-bit values always fit a one-byte gray chunk
        vuf_gray(out, run, value);
    else if (diff >= -32 && diff <= 32) {
        vuf_diff(out, diff);
        vuf_run(out, run - 1);
    } else {
        vuf_gray(out, 7, value);
        vuf_run(out, run - 7);
    }
}

struct GOO5RasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        // The printer splits the image into two halves; an odd width can only be stored whole.
        const auto *px         = static_cast<const uint8_t *>(ptr);
        const size_t width     = w * num_components;
        const size_t parts     = width % 2 == 0 ? 2 : 1;
        const size_t part_w    = width / parts;
        std::vector<uint8_t> out{uint8_t(parts)};
        for (size_t p = 0; p < parts; ++p) {
            const std::vector<uint8_t> block = goo5_encode_partition(px, width, h, p * part_w, part_w);
            MSLABuffer size(false);
            size.u32(uint32_t(block.size()));
            out.insert(out.end(), size.data().begin(), size.data().end());
            out.insert(out.end(), block.begin(), block.end());
        }
        return sla::EncodedRaster(std::move(out), "goo");
    }
};

// The GOO header from the version to the transition layer count, as V3 and V5 share it, in the buffer's byte
// order. Returns the position of the layer content address, for the caller to fill in.
size_t write_goo_header(MSLABuffer              &out,
                        const char              *version,
                        const SLAPrinterConfig  &cfg,
                        const MSLAPrintSettings &s,
                        const std::string       &machine,
                        const ThumbnailsList    &thumbnails,
                        const std::string       &projectname,
                        uint32_t                 layer_count)
{
    out.bytes(version, 4);
    out.bytes(FILE_MAGIC, sizeof(FILE_MAGIC));
    out.text(SLIC3R_APP_NAME, 32);
    out.text(SoftFever_VERSION, 24);
    out.text(boost::replace_first_copy(Utils::utc_timestamp(), " at ", " "), 24); // "YYYY-MM-DD HH:MM:SS"
    out.text(machine, 32);
    out.text("DLP", 32);
    out.text(projectname, 32);
    out.u16(cfg.sla_antialiasing.getBool() ? 8 : 1);       // anti-aliasing level
    out.u16(1);                                            // grey level
    out.u16(uint16_t(sla_raster_filter(cfg).blur_radius)); // blur level
    write_rgb565_thumbnail(out, thumbnails, SMALL_PREVIEW, SMALL_PREVIEW);
    out.bytes(DELIMITER, 2);
    write_rgb565_thumbnail(out, thumbnails, BIG_PREVIEW, BIG_PREVIEW);
    out.bytes(DELIMITER, 2);
    out.u32(layer_count);
    out.u16(uint16_t(s.res_x));
    out.u16(uint16_t(s.res_y));
    // The layer images are already mirrored; the flags record it, as Elegoo's slicer writes them.
    out.u8(cfg.display_mirror_x.getBool() ? 1 : 0);
    out.u8(cfg.display_mirror_y.getBool() ? 1 : 0);
    out.f32(s.display_width_mm);
    out.f32(s.display_height_mm);
    out.f32(s.machine_z_mm);
    out.f32(s.layer_height_mm);
    out.f32(s.exposure_s);
    out.u8(1); // delay mode: wait times
    out.f32(0.f); // light-off delay
    out.f32(s.wait_after_exposure); // bottom wait after cure
    out.f32(s.wait_after_lift);     // bottom wait after lift
    out.f32(s.wait_before_exposure);
    out.f32(s.wait_after_exposure);
    out.f32(s.wait_after_lift);
    out.f32(s.wait_before_exposure);
    out.f32(s.bottom_exposure_s);
    out.u32(s.bottom_layers);
    out.f32(s.lift1(true));
    out.f32(s.lift1_speed(true));
    out.f32(s.lift1(false));
    out.f32(s.lift1_speed(false));
    out.f32(s.retract1(true)); // first, fast retract stage
    out.f32(s.retract_speed);
    out.f32(s.retract1(false));
    out.f32(s.retract_speed);
    out.f32(s.lift2(true));
    out.f32(s.lift2_speed_stored(true));
    out.f32(s.lift2(false));
    out.f32(s.lift2_speed_stored(false));
    out.f32(s.retract2(true)); // last, slow retract stage
    out.f32(s.retract2_speed_stored(true));
    out.f32(s.retract2(false));
    out.f32(s.retract2_speed_stored(false));
    out.u16(255); // bottom light PWM
    out.u16(255); // light PWM
    out.u8(s.has_layer_settings() ? 1 : 0); // per-layer settings, for layers with their own exposure time or height
    out.u32(s.print_time_s);
    out.f32(s.volume_ml * 1000.f); // mm3
    out.f32(s.weight_g);
    out.f32(s.cost);
    out.text("$", 8);
    const size_t layer_content_pos = out.size();
    out.u32(0); // where the layer content starts
    out.u8(1);  // gray scale level
    out.u16(0); // transition layers
    return layer_content_pos;
}

// A layer's settings, from the pause flag to the delimiter after the light PWM, as V3 and V5 share them.
void write_goo_layer_def(MSLABuffer &out, const MSLAPrintSettings &s, size_t i)
{
    const bool bottom = s.is_bottom(i);
    out.u16(0); // no pause
    out.f32(s.machine_z_mm);
    out.f32(s.layer_z(i));
    out.f32(s.exposure(i));
    out.f32(0.f); // light-off delay
    out.f32(s.wait_after_exposure);
    out.f32(s.wait_after_lift);
    out.f32(s.wait_before_exposure);
    out.f32(s.lift1(bottom));
    out.f32(s.lift1_speed(bottom));
    out.f32(s.lift2(bottom));
    out.f32(s.lift2_speed_stored(bottom));
    out.f32(s.retract1(bottom));
    out.f32(s.retract_speed);
    out.f32(s.retract2(bottom));
    out.f32(s.retract2_speed_stored(bottom));
    out.u16(255);
    out.bytes(DELIMITER, 2);
}

} // namespace

std::vector<uint8_t> goo_encode_layer(const uint8_t *pixels, size_t count)
{
    std::vector<uint8_t> out;
    out.reserve(count / 16 + 8);
    out.push_back(LAYER_MAGIC);
    size_t i = 0;
    while (i < count) {
        const uint8_t color = pixels[i];
        size_t        j     = i + 1;
        while (j < count && pixels[j] == color)
            ++j;
        add_run(out, color, uint32_t(j - i));
        i = j;
    }
    uint8_t sum = 0;
    for (size_t k = 1; k < out.size(); ++k)
        sum = uint8_t(sum + out[k]);
    out.push_back(uint8_t(~sum));
    // The archive keeps every layer until the print changes: give back the unused part of the reserve.
    out.shrink_to_fit();
    return out;
}

std::vector<uint8_t> goo5_encode_partition(const uint8_t *pixels, size_t width, size_t height, size_t x0, size_t part_width)
{
    std::vector<uint8_t> out{LAYER_MAGIC};
    auto quantize = [](uint8_t v) { return uint8_t((unsigned(v) * GOO5_GRAY_MAX + 127) / 255); };
    uint8_t  prev  = 0;
    uint8_t  value = quantize(pixels[x0]);
    uint32_t run   = 0;
    for (size_t y = 0; y < height; ++y)
        for (size_t x = x0; x < x0 + part_width; ++x) {
            const uint8_t q = quantize(pixels[y * width + x]);
            if (q == value) {
                ++run;
                continue;
            }
            vuf_chunk(out, run, value, prev);
            prev  = value;
            value = q;
            run   = 1;
        }
    if (run > 0)
        vuf_chunk(out, run, value, prev);
    uint8_t sum = 0;
    for (size_t k = 1; k < out.size(); ++k)
        sum = uint8_t(sum + out[k]);
    out.push_back(uint8_t(~sum));
    return out;
}

std::string goo5_checksum(const std::vector<uint8_t> &data)
{
    // The low-level MD5 functions, as bbs_3mf.cpp uses them: EVP_Digest loads OpenSSL's providers, which on
    // Windows need crypt32, a library libslic3r doesn't link.
    std::array<unsigned char, MD5_DIGEST_LENGTH> md{};
    MD5_CTX                                      ctx;
    MD5_Init(&ctx);
    MD5_Update(&ctx, data.data(), data.size());
    MD5_Final(md.data(), &ctx);
    static constexpr char HEX[] = "0123456789abcdef";
    std::string           hex;
    for (size_t i = 0; i < md.size(); ++i) {
        hex += HEX[md[i] >> 4];
        hex += HEX[md[i] & 0xF];
    }
    return hex;
}

std::unique_ptr<sla::RasterBase> ElegooGOOArchive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder ElegooGOOArchive::get_encoder() const { return GOORasterEncoder{}; }

void ElegooGOOArchive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds ElegooGOOArchive::thumbnail_sizes() const { return {Vec2d(BIG_PREVIEW, BIG_PREVIEW), Vec2d(SMALL_PREVIEW, SMALL_PREVIEW)}; }

void ElegooGOOArchive::export_print(const std::string    &fname,
                                    const SLAPrint       &print,
                                    const ThumbnailsList &thumbnails,
                                    const std::string    &projectname)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const auto             *model_opt   = print.full_print_config().option<ConfigOptionString>("printer_model");
    const std::string       machine     = model_opt != nullptr ? model_opt->value : std::string();

    MSLABuffer   out(true);
    const size_t layer_def_offset_pos = write_goo_header(out, "V3.0", m_cfg, s, machine, thumbnails, projectname, layer_count);
    out.set_u32(layer_def_offset_pos, uint32_t(out.size()));

    out.reserve_layers(m_layers);
    for (size_t i = 0; i < m_layers.size(); ++i) {
        write_goo_layer_def(out, s, i);
        out.u32(uint32_t(m_layers[i].size()));
        out.bytes(m_layers[i].data(), m_layers[i].size());
        out.bytes(DELIMITER, 2);
    }
    out.u8(0);
    out.u8(0);
    out.u8(0);
    out.bytes(FILE_MAGIC, sizeof(FILE_MAGIC));
    out.save(fname);
}

std::unique_ptr<sla::RasterBase> ElegooGOO5Archive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder ElegooGOO5Archive::get_encoder() const { return GOO5RasterEncoder{}; }

void ElegooGOO5Archive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds ElegooGOO5Archive::thumbnail_sizes() const { return {Vec2d(BIG_PREVIEW, BIG_PREVIEW), Vec2d(SMALL_PREVIEW, SMALL_PREVIEW)}; }

void ElegooGOO5Archive::export_print(const std::string    &fname,
                                     const SLAPrint       &print,
                                     const ThumbnailsList &thumbnails,
                                     const std::string    &projectname)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const DynamicPrintConfig &config    = print.full_print_config();
    auto                    string_opt  = [&config](const char *key) {
        const auto *opt = config.option<ConfigOptionString>(key);
        return opt != nullptr ? opt->value : std::string();
    };

    // Each layer's partitions, as the encoder stored them: the count, then each block after its size.
    const uint8_t parts = layer_count > 0 ? *static_cast<const uint8_t *>(m_layers.front().data()) : uint8_t(s.res_x % 2 == 0 ? 2 : 1);
    std::vector<std::vector<std::pair<const uint8_t *, uint32_t>>> blocks(layer_count);
    for (uint32_t i = 0; i < layer_count; ++i) {
        const auto *data = static_cast<const uint8_t *>(m_layers[i].data());
        size_t      at   = 1;
        for (uint8_t p = 0; p < parts; ++p) {
            const uint32_t size = uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24;
            blocks[i].emplace_back(data + at + 4, size);
            at += 4 + size;
        }
    }

    MSLABuffer   out(false);
    const size_t layer_content_pos = write_goo_header(out, "V5.1", m_cfg, s, string_opt("printer_model"), thumbnails, projectname, layer_count);
    out.u8(parts);
    const size_t tables_pos = out.size();
    for (int i = 0; i < 3; ++i)
        out.u32(0); // layer, image and resin table addresses
    out.u8(0);                   // anti-aliasing support
    out.u8(GOO5_PIXEL_BITS);
    out.u32(0); // no extension table
    const auto header_size = uint32_t(out.size());
    // As Elegoo's files store it: the size of the V3 header.
    out.set_u32(layer_content_pos, header_size - 19);

    const uint32_t layer_table = header_size;
    const uint32_t image_table = layer_table + 1 + 8 * layer_count;
    const uint32_t resin_table = image_table + 1 + 8 * layer_count * parts;
    const uint32_t content     = resin_table + 1 + 4 + 8;
    out.set_u32(tables_pos, layer_table);
    out.set_u32(tables_pos + 4, image_table);
    out.set_u32(tables_pos + 8, resin_table);

    constexpr uint32_t LAYER_DEF_SIZE  = 66;
    constexpr uint32_t RESIN_DEF_SIZE  = 270;
    out.reserve_layers(m_layers);
    out.u8(0xA1);
    for (uint32_t i = 0; i < layer_count; ++i) {
        out.u32(content + LAYER_DEF_SIZE * i);
        out.u32(LAYER_DEF_SIZE);
    }
    out.u8(0xA2);
    uint32_t address = content + LAYER_DEF_SIZE * layer_count;
    for (const auto &layer : blocks)
        for (const auto &[data, size] : layer) {
            out.u32(address);
            out.u32(size + 2);
            address += size + 2;
        }
    out.u8(0xA3);
    out.u32(1);
    out.u32(address);
    out.u32(RESIN_DEF_SIZE);

    for (uint32_t i = 0; i < layer_count; ++i)
        write_goo_layer_def(out, s, i);
    for (const auto &layer : blocks)
        for (const auto &[data, size] : layer) {
            out.bytes(data, size);
            out.bytes(DELIMITER, 2);
        }

    out.u8(0x66);
    out.text(string_opt("sla_material_settings_id"), 128);
    out.text(string_opt("material_type"), 128);
    const std::string colour = string_opt("material_colour");
    const bool        rgb    = colour.size() == 7 && colour[0] == '#' &&
                       std::all_of(colour.begin() + 1, colour.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
    for (size_t c = 0; c < 3; ++c)
        out.u8(rgb ? uint8_t(std::stoul(colour.substr(1 + 2 * c, 2), nullptr, 16)) : uint8_t(0x80));
    out.f32(s.volume_ml > 0.f && s.weight_g > 0.f ? s.weight_g / s.volume_ml : 1.f); // density
    out.f32(0.5f);                                                                  // stickiness
    out.bytes(DELIMITER, 2);

    const std::string checksum = goo5_checksum(out.data());
    out.bytes(checksum.data(), checksum.size());
    out.save(fname);
}

} // namespace Slic3r
