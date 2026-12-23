#ifndef SLARASTER_CPP
#define SLARASTER_CPP

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <array>
#include <agg/agg_gamma_functions.h>
#include <functional>

#include <iterator>
#include <ios>
#include <libslic3r/SLA/RasterBase.hpp>
#include <libslic3r/SLA/AGGRaster.hpp>
#include "libslic3r/ExPolygon.hpp"

// minz image write:
#include <memory>
#include <miniz.h>
#include <vector>
#include <utility>
#include <ostream>
#include <string>

namespace Slic3r { namespace sla {

EncodedRaster PNGRasterEncoder::operator()(const void *ptr, size_t w, size_t h,
                                           size_t      num_components)
{
    std::vector<uint8_t> buf;
    size_t s = 0;
    
    void *rawdata = tdefl_write_image_to_png_file_in_memory(
        ptr, int(w), int(h), int(num_components), &s);
    
    // On error, data() will return an empty vector. No other info can be
    // retrieved from miniz anyway...
    if (rawdata == nullptr) return EncodedRaster({}, "png");
    
    auto pptr = static_cast<std::uint8_t*>(rawdata);
    
    buf.reserve(s);
    std::copy(pptr, pptr + s, std::back_inserter(buf));
    
    MZ_FREE(rawdata);
    return EncodedRaster(std::move(buf), "png");
}

std::ostream &operator<<(std::ostream &stream, const EncodedRaster &bytes)
{
    stream.write(reinterpret_cast<const char *>(bytes.data()),
                 std::streamsize(bytes.size()));
    
    return stream;
}

EncodedRaster PPMRasterEncoder::operator()(const void *ptr, size_t w, size_t h,
                                           size_t      num_components)
{
    std::vector<uint8_t> buf;
    
    auto header = std::string("P5 ") +
            std::to_string(w) + " " +
            std::to_string(h) + " " + "255 ";
    
    auto sz = w * h * num_components;
    size_t s = sz + header.size();
    
    buf.reserve(s);

    auto buff = reinterpret_cast<const std::uint8_t*>(ptr);
    std::copy(header.begin(), header.end(), std::back_inserter(buf));
    std::copy(buff, buff+sz, std::back_inserter(buf));
    
    return EncodedRaster(std::move(buf), "ppm");
}

std::unique_ptr<RasterBase> create_raster_grayscale_aa(
    const Resolution        &res,
    const PixelDim          &pxdim,
    double                   gamma,
    const RasterBase::Trafo &tr)
{
    std::unique_ptr<RasterBase> rst;
    
    if (gamma > 0)
        rst = std::make_unique<RasterGrayscaleAAGammaPower>(res, pxdim, tr, gamma);
    else if (std::abs(gamma - 1.) < 1e-6)
        rst = std::make_unique<RasterGrayscaleAA>(res, pxdim, tr, agg::gamma_none());
    else
        rst = std::make_unique<RasterGrayscaleAA>(res, pxdim, tr, agg::gamma_threshold(.5));
    
    return rst;
}

namespace {

// A box blur of the given radius along the rows, from src into dst. Pixels outside the image count as dark.
void blur_rows(const uint8_t *src, uint8_t *dst, size_t width, size_t height, size_t radius)
{
    const uint32_t div = uint32_t(2 * radius + 1);
    for (size_t y = 0; y < height; ++y) {
        const uint8_t *in  = src + y * width;
        uint8_t       *out = dst + y * width;
        if (std::all_of(in, in + width, [](uint8_t v) { return v == 0; })) {
            std::fill(out, out + width, uint8_t(0));
            continue;
        }
        uint32_t sum = 0;
        for (size_t x = 0; x < std::min(radius, width); ++x)
            sum += in[x];
        for (size_t x = 0; x < width; ++x) {
            if (x + radius < width)
                sum += in[x + radius];
            out[x] = uint8_t((sum + div / 2) / div);
            if (x >= radius)
                sum -= in[x - radius];
        }
    }
}

// A box blur of the given radius along the columns, in place. Pixels outside the image count as dark.
// It walks the image row by row with a running sum for each column, keeping the rows it still has to
// subtract after overwriting them.
void blur_columns(uint8_t *pixels, size_t width, size_t height, size_t radius)
{
    const uint32_t        div = uint32_t(2 * radius + 1);
    std::vector<uint32_t> sum(width, 0);
    // The last radius + 1 rows as they were before blurring, by row index modulo radius + 1.
    std::vector<uint8_t> kept((radius + 1) * width);
    for (size_t y = 0; y < std::min(radius, height); ++y)
        for (size_t x = 0; x < width; ++x)
            sum[x] += pixels[y * width + x];
    for (size_t y = 0; y < height; ++y) {
        uint8_t *row = pixels + y * width;
        if (y + radius < height) {
            const uint8_t *add = pixels + (y + radius) * width;
            for (size_t x = 0; x < width; ++x)
                sum[x] += add[x];
        }
        uint8_t *own = kept.data() + (y % (radius + 1)) * width;
        std::copy(row, row + width, own);
        for (size_t x = 0; x < width; ++x)
            row[x] = uint8_t((sum[x] + div / 2) / div);
        if (y >= radius) {
            // Row y - radius leaves the window. It shares its slot with row y + 1, which is kept next.
            const uint8_t *sub = kept.data() + ((y - radius) % (radius + 1)) * width;
            for (size_t x = 0; x < width; ++x)
                sum[x] -= sub[x];
        }
    }
}

// Scales the lit pixels into [min_grey, 255], in place.
void apply_min_grey(uint8_t *pixels, size_t count, uint8_t min_grey)
{
    if (min_grey == 0)
        return;
    const unsigned lo = min_grey;
    std::array<uint8_t, 256> map;
    map[0] = 0;
    for (unsigned v = 1; v < 256; ++v)
        map[v] = uint8_t(lo + (v * (255 - lo) + 127) / 255);
    for (uint8_t *p = pixels, *end = pixels + count; p != end; ++p)
        *p = map[*p];
}

class FilteredRaster : public RasterBase
{
    std::unique_ptr<RasterBase> m_raster;
    RasterFilter                m_filter;

public:
    FilteredRaster(std::unique_ptr<RasterBase> raster, const RasterFilter &filter) : m_raster(std::move(raster)), m_filter(filter) {}

    void  draw(const ExPolygon &poly) override { m_raster->draw(poly); }
    Trafo trafo() const override { return m_raster->trafo(); }

    EncodedRaster encode(RasterEncoder encoder) const override
    {
        return m_raster->encode([this, &encoder](const void *ptr, size_t w, size_t h, size_t num_components) {
            const auto *src = static_cast<const uint8_t *>(ptr);
            if (num_components != 1)
                return encoder(ptr, w, h, num_components);
            // The same steps as apply_raster_filter(), but the row blur reads the raster's own image instead of
            // a copy of it, which saves two full frame copies per layer.
            std::unique_ptr<uint8_t[]> pixels(new uint8_t[w * h]);
            if (m_filter.blur_radius > 0) {
                blur_rows(src, pixels.get(), w, h, size_t(m_filter.blur_radius));
                blur_columns(pixels.get(), w, h, size_t(m_filter.blur_radius));
            } else
                std::copy(src, src + w * h, pixels.get());
            apply_min_grey(pixels.get(), w * h, m_filter.min_grey);
            return encoder(pixels.get(), w, h, 1);
        });
    }
};

} // namespace

void apply_raster_filter(uint8_t *pixels, size_t width, size_t height, const RasterFilter &filter)
{
    if (filter.blur_radius > 0 && width > 0 && height > 0) {
        const size_t         radius = size_t(filter.blur_radius);
        std::vector<uint8_t> rows(width * height);
        blur_rows(pixels, rows.data(), width, height, radius);
        std::copy(rows.begin(), rows.end(), pixels);
        blur_columns(pixels, width, height, radius);
    }
    apply_min_grey(pixels, width * height, filter.min_grey);
}

std::unique_ptr<RasterBase> create_filtered_raster(std::unique_ptr<RasterBase> raster, const RasterFilter &filter)
{
    if (filter.empty())
        return raster;
    return std::make_unique<FilteredRaster>(std::move(raster), filter);
}

} // namespace sla
} // namespace Slic3r

#endif // SLARASTER_CPP
