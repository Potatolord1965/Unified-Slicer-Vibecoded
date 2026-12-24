#include "SLAArchiveFormats.hpp"

#include <cstddef>
#include <cstdint>
#include <ios>
#include <memory>
#include <string>
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cmath>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>

#include "AnycubicSLA.hpp"
#include "AnycubicZip.hpp"
#include "ChituboxCTB.hpp"
#include "ChituboxCTBEncrypted.hpp"
#include "CrealityCXDLP.hpp"
#include "CrealityCXDLPv4.hpp"
#include "ElegooGOO.hpp"
#include "PreForm3MF.hpp"
#include "SL1.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

std::unique_ptr<SLAArchive> create_sla_archive(SLAArchiveFormat format, const SLAPrinterConfig &cfg)
{
    switch (format) {
    case slafPWMO:
    case slafPWMS:
    case slafPWMX:
    case slafPMSQ: return std::make_unique<AnycubicSLAArchive>(cfg);
    case slafPWMA: return std::make_unique<AnycubicSLAArchive>(cfg, 516, 516);
    case slafPM3: return std::make_unique<AnycubicSLAArchive>(cfg, 516, 516);
    case slafPM3M: return std::make_unique<AnycubicSLAArchive>(cfg, 516, 516);
    case slafPWMB: return std::make_unique<AnycubicSLAArchive>(cfg, 516, 517);
    case slafPMX2: return std::make_unique<AnycubicSLAArchive>(cfg, 517, 517);
    case slafPM3R: return std::make_unique<AnycubicSLAArchive>(cfg, 517, 517);
    case slafPM3N: return std::make_unique<AnycubicSLAArchive>(cfg, 517, 517);
    case slafPX6S: return std::make_unique<AnycubicSLAArchive>(cfg, 517, 517);
    case slafPM5: return std::make_unique<AnycubicSLAArchive>(cfg, 517, 517);
    case slafPM5S: return std::make_unique<AnycubicSLAArchive>(cfg, 518, 518);
    case slafM5SP: return std::make_unique<AnycubicSLAArchive>(cfg, 518, 518);
    case slafPM4N: return std::make_unique<AnycubicSLAArchive>(cfg, 518, 518);
    case slafPM4U:
    case slafPM7:
    case slafPM7M:
    case slafPWSZ:
    case slafPP1:
    case slafPP1M: return std::make_unique<AnycubicZipArchive>(cfg);
    case slafGOO: return std::make_unique<ElegooGOOArchive>(cfg);
    case slafGOO5: return std::make_unique<ElegooGOO5Archive>(cfg);
    case slafCXDLP: return std::make_unique<CrealityCXDLPArchive>(cfg);
    case slafCXDLPV4: return std::make_unique<CrealityCXDLPv4Archive>(cfg);
    case slafCTB: return std::make_unique<ChituboxCTBArchive>(cfg);
    case slafCTBE4: return std::make_unique<ChituboxCTBEncryptedArchive>(cfg, 4);
    case slafCTBE5: return std::make_unique<ChituboxCTBEncryptedArchive>(cfg, 5);
    case slafPreForm: return std::make_unique<PreForm3MFArchive>(cfg);
    case slafSL1:
    default: return std::make_unique<SL1Archive>(cfg);
    }
}

bool sla_archive_stores_layer_exposures(SLAArchiveFormat format)
{
    return create_sla_archive(format, SLAPrinterConfig())->stores_layer_exposures();
}

std::string sla_archive_extension(SLAArchiveFormat format)
{
    switch (format) {
    case slafPWMO: return ".pwmo";
    case slafPWMS: return ".pwms";
    case slafPWMX: return ".pwmx";
    case slafGOO:
    case slafGOO5: return ".goo";
    case slafPMSQ: return ".pmsq";
    case slafCXDLP: return ".cxdlp";
    case slafCTB:
    case slafCTBE4:
    case slafCTBE5: return ".ctb";
    case slafPWMA: return ".pwma";
    case slafPM3: return ".pm3";
    case slafPM3M: return ".pm3m";
    case slafPWMB: return ".pwmb";
    case slafPMX2: return ".pmx2";
    case slafPM3R: return ".pm3r";
    case slafPM3N: return ".pm3n";
    case slafPX6S: return ".px6s";
    case slafPM5: return ".pm5";
    case slafPM5S: return ".pm5s";
    case slafM5SP: return ".m5sp";
    case slafPM4N: return ".pm4n";
    case slafPM4U: return ".pm4u";
    case slafPM7: return ".pm7";
    case slafPM7M: return ".pm7m";
    case slafPWSZ: return ".pwsz";
    case slafPP1: return ".pp1";
    case slafPP1M: return ".pp1m";
    case slafCXDLPV4: return ".cxdlpv4";
    // Not ".3mf" alone, so that the file can't be taken for the project it was exported from.
    case slafPreForm: return ".preform.3mf";
    case slafSL1:
    default: return ".sl1";
    }
}

std::string sla_archive_fix_extension(const std::string &path, SLAArchiveFormat format)
{
    boost::filesystem::path p(path);
    const std::string       ext = boost::algorithm::to_lower_copy(p.extension().string());
    // SL1S printers read the same archive under their own extension.
    if (boost::algorithm::iends_with(p.filename().string(), sla_archive_extension(format)) || (format == slafSL1 && ext == ".sl1s"))
        return path;
    p.replace_extension(sla_archive_extension(format));
    return p.string();
}

std::unique_ptr<sla::RasterBase> create_sla_display_raster(const SLAPrinterConfig &cfg)
{
    double w  = cfg.display_width.getFloat();
    double h  = cfg.display_height.getFloat();
    auto   pw = size_t(cfg.display_pixels_x.getInt());
    auto   ph = size_t(cfg.display_pixels_y.getInt());

    std::array<bool, 2> mirror;
    mirror[X] = cfg.display_mirror_x.getBool();
    mirror[Y] = cfg.display_mirror_y.getBool();

    const sla::RasterBase::Orientation orientation = cfg.display_orientation.getInt() == sla::RasterBase::roPortrait ?
                                                         sla::RasterBase::roPortrait :
                                                         sla::RasterBase::roLandscape;
    if (orientation == sla::RasterBase::roPortrait) {
        std::swap(w, h);
        std::swap(pw, ph);
    }

    return sla::create_filtered_raster(sla::create_raster_grayscale_aa(sla::Resolution{pw, ph}, sla::PixelDim{w / pw, h / ph},
                                                                       sla_raster_gamma(cfg), sla::RasterBase::Trafo{orientation, mirror}),
                                       sla_raster_filter(cfg));
}

double sla_raster_gamma(const SLAPrinterConfig &cfg)
{
    // A gamma of zero thresholds the image, which turns anti-aliasing off.
    return cfg.sla_antialiasing.getBool() ? cfg.gamma_correction.getFloat() : 0.;
}

sla::RasterFilter sla_raster_filter(const SLAPrinterConfig &cfg)
{
    sla::RasterFilter filter;
    filter.blur_radius = std::clamp(cfg.sla_image_blur.getInt(), 0, 10);
    filter.min_grey    = uint8_t(std::clamp(cfg.sla_min_grey_level.getInt(), 0, 254));
    return filter;
}

const std::vector<std::string> &msla_print_settings_keys()
{
    static const std::vector<std::string> keys{
        "display_pixels_x", "display_pixels_y", "display_width", "display_height", "display_orientation", "printable_height",
        "layer_height", "initial_layer_height", "exposure_time", "initial_exposure_time", "bottom_layer_count",
        "lift_distance", "lift_speed", "bottom_lift_distance", "bottom_lift_speed", "retract_speed",
        "wait_before_exposure", "wait_after_exposure", "wait_after_lift", "lift_distance2", "lift_speed2",
        "bottom_lift_distance2", "bottom_lift_speed2", "retract_distance2", "retract_speed2", "bottle_volume",
        "bottle_weight", "material_density", "bottle_cost", "sla_archive_format"};
    return keys;
}

[[maybe_unused]] static bool is_msla_print_settings_key(const char *key)
{
    const std::vector<std::string> &keys = msla_print_settings_keys();
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

MSLAPrintSettings msla_print_settings(const SLAPrint &print, size_t layer_count)
{
    const DynamicPrintConfig &cfg = print.full_print_config();
    // SLAPrintEstimateCache only notices changes to the listed keys.
    auto f = [&cfg](const char *key) { assert(is_msla_print_settings_key(key)); return cfg.has(key) ? float(cfg.option(key)->getFloat()) : 0.f; };
    auto i = [&cfg](const char *key) { assert(is_msla_print_settings_key(key)); return cfg.has(key) ? cfg.option(key)->getInt() : 0; };

    MSLAPrintSettings s;
    s.res_x             = uint32_t(std::max(i("display_pixels_x"), 0));
    s.res_y             = uint32_t(std::max(i("display_pixels_y"), 0));
    s.display_width_mm  = f("display_width");
    s.display_height_mm = f("display_height");
    // The layer images are landscape after rasterizing; the header describes them as they are stored.
    if (cfg.has("display_orientation") && cfg.option("display_orientation")->getInt() == sladoPortrait) {
        std::swap(s.res_x, s.res_y);
        std::swap(s.display_width_mm, s.display_height_mm);
    }
    s.pixel_size_um        = s.res_x > 0 ? s.display_width_mm / float(s.res_x) * 1000.f : 0.f;
    s.machine_z_mm         = f("printable_height");
    s.layer_height_mm      = f("layer_height");
    s.bottom_height_mm     = f("initial_layer_height");
    s.exposure_s           = f("exposure_time");
    s.bottom_exposure_s    = f("initial_exposure_time");
    s.bottom_layers        = uint32_t(std::clamp<int>(i("bottom_layer_count"), 0, int(layer_count)));
    // The raster layers, when the print has its own (SLAPrint::raster_layers()) and the caller counts them.
    const std::vector<SLAPrint::RasterLayer> &raster = print.raster_layers();
    if (!raster.empty() && raster.size() == layer_count) {
        s.layer_print_index.reserve(layer_count);
        s.layer_exposure_s.reserve(layer_count);
        for (const SLAPrint::RasterLayer &layer : raster) {
            s.layer_print_index.push_back(uint32_t(layer.print_layer));
            s.layer_exposure_s.push_back(layer.exposure_s);
        }
        // The bottom layers are never split, so their count holds in raster layers too.
        s.bottom_layers = uint32_t(std::clamp<size_t>(s.bottom_layers, 0, print.print_layers().size()));
    }
    // Variable layer heights: each print layer's top, which is its level above the plate.
    if (!print.variable_layer_tops().empty() && layer_count > 0) {
        s.print_layer_z.reserve(print.print_layers().size());
        for (const SLAPrint::PrintLayer &layer : print.print_layers())
            s.print_layer_z.push_back(unscaled<float>(layer.level()));
    }
    s.lift_mm              = f("lift_distance");
    s.lift_speed           = std::max(f("lift_speed"), 1.f);
    s.bottom_lift_mm       = f("bottom_lift_distance");
    s.bottom_lift_speed    = std::max(f("bottom_lift_speed"), 1.f);
    s.retract_speed        = std::max(f("retract_speed"), 1.f);
    s.wait_before_exposure = f("wait_before_exposure");
    s.wait_after_exposure  = f("wait_after_exposure");
    s.wait_after_lift      = f("wait_after_lift");
    s.lift2_mm             = f("lift_distance2");
    s.lift2_speed          = std::max(f("lift_speed2"), 1.f);
    s.bottom_lift2_mm      = f("bottom_lift_distance2");
    s.bottom_lift2_speed   = std::max(f("bottom_lift_speed2"), 1.f);
    s.retract2_mm          = f("retract_distance2");
    s.retract2_speed       = std::max(f("retract_speed2"), 1.f);
    const SLAArchiveFormat format = print.printer_config().sla_archive_format.value;
    // The formats that store a second motion stage and the waits after exposure and lift.
    const bool full_motion = format == slafGOO || format == slafGOO5 || format == slafCXDLPV4 || format == slafCTBE4 ||
                             format == slafCTBE5 || is_anycubic_zip(format);
    if (!full_motion) {
        // The others lift the whole distance at the first stage's speed.
        s.lift_mm += s.lift2_mm;
        s.bottom_lift_mm += s.bottom_lift2_mm;
        s.lift2_mm = s.bottom_lift2_mm = s.retract2_mm = 0.f;
    }
    if (!full_motion && format != slafCTB)
        // CTB counts the waits in its light-off delay; the others
        // have no place for them, so the printer doesn't wait and the estimate leaves them out.
        s.wait_after_exposure = s.wait_after_lift = 0.f;

    const SLAPrintStatistics &stats = print.print_statistics();
    s.volume_ml = float((stats.objects_used_material + stats.support_used_material) / 1000.);
    const float bottle_ml = f("bottle_volume");
    const float density   = bottle_ml > 0.f ? f("bottle_weight") * 1000.f / bottle_ml : f("material_density");
    s.weight_g  = s.volume_ml * density;
    s.cost      = bottle_ml > 0.f ? s.volume_ml * f("bottle_cost") / bottle_ml : 0.f;

    double seconds = 0.;
    for (size_t layer = 0; layer < layer_count; ++layer)
        seconds += s.layer_time_s(layer);
    s.print_time_s = uint32_t(std::lround(seconds));
    return s;
}

SLAPrintEstimate sla_print_estimate(const SLAPrint &print)
{
    const MSLAPrintSettings s = msla_print_settings(print, print.raster_layer_count());
    SLAPrintEstimate        e;
    e.time_s    = print.printer_config().sla_archive_format.value == slafSL1 ? print.print_statistics().estimated_print_time :
                                                                               double(s.print_time_s);
    e.volume_ml = s.volume_ml;
    e.weight_g  = s.weight_g;
    e.cost      = s.cost;
    return e;
}

const SLAPrintEstimate &SLAPrintEstimateCache::get(const SLAPrint &print)
{
    const std::vector<std::string> &keys = msla_print_settings_keys();
    const DynamicPrintConfig       &cfg  = print.full_print_config();
    // The merge step fills the layers and statistics; rasterizing splits layers by exposure (raster_layers()).
    const std::array<size_t, 2>     timestamps{print.step_state_with_timestamp(slapsMergeSlicesAndEval).timestamp,
                                               print.step_state_with_timestamp(slapsRasterize).timestamp};
    bool same = m_print == &print && m_timestamps == timestamps && m_options.size() == keys.size();
    for (size_t k = 0; same && k < keys.size(); ++k) {
        const ConfigOption *now = cfg.option(keys[k]);
        same = now == nullptr ? m_options[k] == nullptr : m_options[k] != nullptr && *now == *m_options[k];
    }
    if (!same) {
        m_estimate   = sla_print_estimate(print);
        m_print      = &print;
        m_timestamps = timestamps;
        m_options.clear();
        for (const std::string &key : keys) {
            const ConfigOption *opt = cfg.option(key);
            m_options.emplace_back(opt != nullptr ? opt->clone() : nullptr);
        }
    }
    return m_estimate;
}

float MSLAPrintSettings::off_time_s(bool bottom) const
{
    const float moves_min = lift1(bottom) / lift1_speed(bottom) + lift2(bottom) / lift2_speed_of(bottom) +
                            retract1(bottom) / retract_speed + retract2(bottom) / retract2_speed;
    return wait_before_exposure + wait_after_exposure + wait_after_lift + 60.f * moves_min;
}

void MSLABuffer::save(const std::string &fname) const
{
    boost::nowide::ofstream out(fname, std::ios::binary | std::ios::out | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(m_data.data()), std::streamsize(m_data.size()));
    out.close();
    if (out.fail())
        throw Slic3r::RuntimeError("Failed to write the print file " + fname);
}

void write_rgb565_thumbnail(MSLABuffer &out, const ThumbnailsList &thumbnails, unsigned int w, unsigned int h, bool bgr)
{
    const ThumbnailData *thumb = nullptr;
    for (const ThumbnailData &t : thumbnails)
        if (t.is_valid() && t.width == w && t.height == h)
            thumb = &t;
    for (unsigned int y = 0; y < h; ++y)
        for (unsigned int x = 0; x < w; ++x) {
            uint16_t px = 0;
            if (thumb != nullptr) {
                // Rendered thumbnails are stored bottom row first.
                const unsigned char *rgba = &thumb->pixels[4 * (size_t(h - 1 - y) * w + x)];
                const unsigned int   r = rgba[bgr ? 2 : 0], g = rgba[1], b = rgba[bgr ? 0 : 2];
                px = uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            }
            out.u16(px);
        }
}

} // namespace Slic3r
