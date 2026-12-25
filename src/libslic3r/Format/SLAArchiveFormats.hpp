#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <cstring>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"

namespace Slic3r {

class SLAArchive;
class SLAPrint;

// The print file formats of resin printers. sla_archive_format on the printer profile picks one,
// and the slicer writes that format only, under its own extension.

// The archive that writes the format.
std::unique_ptr<SLAArchive> create_sla_archive(SLAArchiveFormat format, const SLAPrinterConfig &cfg);

// Whether the format stores an exposure time for each layer (SLAArchive::stores_layer_exposures()).
bool sla_archive_stores_layer_exposures(SLAArchiveFormat format);

// The format's file extension, with the dot (".pwmx").
std::string sla_archive_extension(SLAArchiveFormat format);

// path with its extension replaced by the format's, unless it already has one the format is read under.
std::string sla_archive_fix_extension(const std::string &path, SLAArchiveFormat format);

// The grayscale raster of the printer's display, as every format rasterizes its layers.
std::unique_ptr<sla::RasterBase> create_sla_display_raster(const SLAPrinterConfig &cfg);
// The raster gamma of the printer's anti-aliasing settings: 0, which thresholds, when anti-aliasing is off.
double sla_raster_gamma(const SLAPrinterConfig &cfg);
// The blur and minimum gray level applied to each layer image.
sla::RasterFilter sla_raster_filter(const SLAPrinterConfig &cfg);

// The layer, exposure and motion settings the MSLA formats store, with speeds in mm/min and
// times in seconds.
struct MSLAPrintSettings
{
    uint32_t res_x                = 0;
    uint32_t res_y                = 0;
    float    display_width_mm     = 0.f;
    float    display_height_mm    = 0.f;
    float    pixel_size_um        = 0.f;
    float    machine_z_mm         = 0.f;
    float    layer_height_mm      = 0.f;
    float    bottom_height_mm     = 0.f;
    float    exposure_s           = 0.f;
    float    bottom_exposure_s    = 0.f;
    uint32_t bottom_layers        = 0;
    float    lift_mm              = 0.f;
    float    lift_speed           = 0.f;
    float    bottom_lift_mm       = 0.f;
    float    bottom_lift_speed    = 0.f;
    float    retract_speed        = 0.f;
    float    wait_before_exposure = 0.f;
    float    wait_after_exposure  = 0.f;
    float    wait_after_lift      = 0.f;
    // Two-stage motion: a second, faster lift stage after lift_mm, and the last retract2_mm of the way
    // down at the slow retract speed. Zero distances move in one stage.
    float    lift2_mm             = 0.f;
    float    lift2_speed          = 0.f;
    float    bottom_lift2_mm      = 0.f;
    float    bottom_lift2_speed   = 0.f;
    float    retract2_mm          = 0.f;
    float    retract2_speed       = 0.f;
    float    volume_ml            = 0.f;
    float    weight_g             = 0.f;
    float    cost                 = 0.f;
    uint32_t print_time_s         = 0;
    // For a print whose objects have their own exposure times (SLAPrint::raster_layers()), each layer's
    // print layer, which gives its height, and its own exposure time, 0 for the material's. Empty when
    // every layer is a print layer at the material's time.
    std::vector<uint32_t> layer_print_index;
    std::vector<float>    layer_exposure_s;
    // For a print sliced at variable layer heights (SLAPrint::variable_layer_tops()), the top of each print
    // layer above the build plate. Empty when the layers are layer_height_mm thick.
    std::vector<float>    print_layer_z;

    // Whether the layers carry their own exposure times.
    bool   has_layer_exposures() const { return !layer_print_index.empty(); }
    // Whether the layers carry their own exposure times or heights, which the formats flag as per-layer settings.
    bool   has_layer_settings() const { return has_layer_exposures() || !print_layer_z.empty(); }
    size_t print_layer(size_t layer) const { return has_layer_exposures() ? layer_print_index[layer] : layer; }
    bool   is_bottom(size_t layer) const { return print_layer(layer) < bottom_layers; }
    // The layer's exposure time.
    float  exposure(size_t layer) const
    {
        if (is_bottom(layer))
            return bottom_exposure_s;
        return has_layer_exposures() && layer_exposure_s[layer] > 0.f ? layer_exposure_s[layer] : exposure_s;
    }
    // The first and second lift stage of the bottom or the other layers, and their speeds.
    float lift1(bool bottom) const { return bottom ? bottom_lift_mm : lift_mm; }
    float lift1_speed(bool bottom) const { return bottom ? bottom_lift_speed : lift_speed; }
    float lift2(bool bottom) const { return bottom ? bottom_lift2_mm : lift2_mm; }
    float lift2_speed_of(bool bottom) const { return bottom ? bottom_lift2_speed : lift2_speed; }
    // The retract covers the whole lift: the slow last stage, as far as the lift allows, and the rest fast.
    float retract2(bool bottom) const { return std::min(retract2_mm, lift1(bottom) + lift2(bottom)); }
    float retract1(bool bottom) const { return lift1(bottom) + lift2(bottom) - retract2(bottom); }
    // The second stage speeds as stored: 0 when the stage is unused.
    float lift2_speed_stored(bool bottom) const { return lift2(bottom) > 0.f ? lift2_speed_of(bottom) : 0.f; }
    float retract2_speed_stored(bool bottom) const { return retract2(bottom) > 0.f ? retract2_speed : 0.f; }
    // The seconds the light is off between two exposures: the waits and the moves.
    float off_time_s(bool bottom) const;
    // The seconds the layer takes: its exposure and the time the light is off after it.
    float layer_time_s(size_t layer) const { return exposure(layer) + off_time_s(is_bottom(layer)); }
    // The height of the top of the layer above the build plate.
    float layer_z(size_t layer) const
    {
        const size_t i = print_layer(layer);
        return i < print_layer_z.size() ? print_layer_z[i] : bottom_height_mm + float(i) * layer_height_mm;
    }
};

MSLAPrintSettings msla_print_settings(const SLAPrint &print, size_t layer_count);

// What a sliced resin print takes: time in seconds, resin in ml, its weight in grams and its cost.
// The MSLA formats time each layer by its exposure, lift, retract and wait, as the print file tells the
// printer; SL1 keeps the engine's tilt-based estimate.
struct SLAPrintEstimate
{
    double time_s    = 0.;
    double volume_ml = 0.;
    double weight_g  = 0.;
    double cost      = 0.;
};

SLAPrintEstimate sla_print_estimate(const SLAPrint &print);

// The full_print_config() keys msla_print_settings() reads.
const std::vector<std::string> &msla_print_settings_keys();

// The last sla_print_estimate() of a print, for a view that redraws often. It is computed again when the
// steps that fill the layers, statistics and raster layers re-ran or a setting the estimate reads changed.
class SLAPrintEstimateCache
{
public:
    const SLAPrintEstimate &get(const SLAPrint &print);

private:
    const SLAPrint                            *m_print     = nullptr;
    std::array<size_t, 2>                      m_timestamps{}; // Of slapsMergeSlicesAndEval and slapsRasterize
    std::vector<std::unique_ptr<ConfigOption>> m_options; // By msla_print_settings_keys(), null where unset
    SLAPrintEstimate                           m_estimate;
};

// A byte buffer for the binary MSLA formats, which differ in byte order.
class MSLABuffer
{
public:
    explicit MSLABuffer(bool big_endian) : m_big_endian(big_endian) {}

    void u8(uint8_t v) { m_data.push_back(v); }
    void u16(uint16_t v) { put(v, 2); }
    void u32(uint32_t v) { put(v, 4); }
    void f32(float v)
    {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        put(bits, 4);
    }
    void bytes(const void *data, size_t size)
    {
        const auto *p = static_cast<const uint8_t *>(data);
        m_data.insert(m_data.end(), p, p + size);
    }
    // text in a field of size bytes, cut to leave a terminating zero, the rest zeroed.
    void text(const std::string &text, size_t size)
    {
        const size_t n = std::min(text.size(), size - 1);
        bytes(text.data(), n);
        m_data.insert(m_data.end(), size - n, 0);
    }
    // Makes room for the layers that follow and their records (up to 256 bytes each, plus the file's tail), so that
    // writing them doesn't regrow the buffer, which is about as large as the file.
    void reserve_layers(const std::vector<sla::EncodedRaster> &layers)
    {
        size_t size = m_data.size() + layers.size() * 256 + 4096;
        for (const sla::EncodedRaster &layer : layers)
            size += layer.size();
        m_data.reserve(size);
    }
    // The buffer from offset on, which must already be in it, to change in place.
    uint8_t *bytes_at(size_t offset) { return m_data.data() + offset; }
    // Overwrites the bytes at offset, which must already be in the buffer.
    void set_bytes(size_t offset, const std::vector<uint8_t> &data) { std::copy(data.begin(), data.end(), m_data.begin() + offset); }
    void set_u32(size_t offset, uint32_t v)
    {
        for (size_t i = 0; i < 4; ++i)
            m_data[offset + i] = uint8_t(v >> (m_big_endian ? 8 * (3 - i) : 8 * i));
    }

    size_t                      size() const { return m_data.size(); }
    const std::vector<uint8_t> &data() const { return m_data; }
    // Writes the buffer to fname, throwing on failure.
    void save(const std::string &fname) const;

private:
    void put(uint32_t v, size_t n)
    {
        for (size_t i = 0; i < n; ++i)
            m_data.push_back(uint8_t(v >> (m_big_endian ? 8 * (n - 1 - i) : 8 * i)));
    }

    bool                 m_big_endian;
    std::vector<uint8_t> m_data;
};

// The thumbnail of size w x h as RGB565 pixels, top row first, in the buffer's byte order.
// A missing thumbnail gives a black image.
void write_rgb565_thumbnail(MSLABuffer &out, const ThumbnailsList &thumbnails, unsigned int w, unsigned int h, bool bgr = false);

} // namespace Slic3r
