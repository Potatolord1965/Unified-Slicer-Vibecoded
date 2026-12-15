#include "ElegooGOO.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"

#include <cstdint>
#include <boost/algorithm/string/replace.hpp>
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
    return out;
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

    MSLABuffer out(true);
    out.bytes("V3.0", 4);
    out.bytes(FILE_MAGIC, sizeof(FILE_MAGIC));
    out.text(SLIC3R_APP_NAME, 32);
    out.text(SoftFever_VERSION, 24);
    out.text(boost::replace_first_copy(Utils::utc_timestamp(), " at ", " "), 24); // "YYYY-MM-DD HH:MM:SS"
    out.text(machine, 32);
    out.text("DLP", 32);
    out.text(projectname, 32);
    out.u16(8); // anti-aliasing level
    out.u16(1); // grey level
    out.u16(0); // blur level
    write_rgb565_thumbnail(out, thumbnails, SMALL_PREVIEW, SMALL_PREVIEW);
    out.bytes(DELIMITER, 2);
    write_rgb565_thumbnail(out, thumbnails, BIG_PREVIEW, BIG_PREVIEW);
    out.bytes(DELIMITER, 2);
    out.u32(layer_count);
    out.u16(uint16_t(s.res_x));
    out.u16(uint16_t(s.res_y));
    // The layer images are already mirrored; the flags record it, as Elegoo's slicer writes them.
    out.u8(m_cfg.display_mirror_x.getBool() ? 1 : 0);
    out.u8(m_cfg.display_mirror_y.getBool() ? 1 : 0);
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
    out.u8(0);    // per-layer settings off
    out.u32(s.print_time_s);
    out.f32(s.volume_ml * 1000.f); // mm3
    out.f32(s.weight_g);
    out.f32(s.cost);
    out.text("$", 8);
    const size_t layer_def_offset_pos = out.size();
    out.u32(0);
    out.u8(1);  // 8-bit gray
    out.u16(0); // transition layers
    out.set_u32(layer_def_offset_pos, uint32_t(out.size()));

    for (size_t i = 0; i < m_layers.size(); ++i) {
        const bool bottom = s.is_bottom(i);
        out.u16(0); // no pause
        out.f32(s.machine_z_mm);
        out.f32(s.layer_z(i));
        out.f32(bottom ? s.bottom_exposure_s : s.exposure_s);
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

} // namespace Slic3r
