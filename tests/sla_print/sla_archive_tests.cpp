#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <ios>
#include "libslic3r/Config.hpp"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include "libslic3r/Format/AnycubicSLA.hpp"
#include "libslic3r/Format/AnycubicZip.hpp"
#include "libslic3r/Format/ChituboxCTB.hpp"
#include "libslic3r/Format/ChituboxCTBEncrypted.hpp"
#include "libslic3r/Format/CrealityCXDLP.hpp"
#include "libslic3r/Format/CrealityCXDLPv4.hpp"
#include "libslic3r/Format/ElegooGOO.hpp"
#include "libslic3r/Format/SLAArchiveFormats.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/miniz_extension.hpp"

#include <miniz.h>

using namespace Slic3r;

namespace {

// The encrypted CTB signature: the SHA-256 hash of checksum 0xCAFEBABE, AES encrypted under Chitubox's key,
// computed with another implementation (Python's cryptography).
const std::vector<uint8_t> CTB_SIGNATURE = {0x05, 0xA3, 0x72, 0x41, 0x6A, 0xDC, 0x7B, 0x35, 0xCD, 0x50, 0x8A,
                                            0xB1, 0x0A, 0xC3, 0x6B, 0xC4, 0x51, 0xE6, 0x40, 0xED, 0x11, 0x76,
                                            0x02, 0x20, 0xBE, 0x73, 0xBF, 0x8D, 0x96, 0x2C, 0xAE, 0xD6};

// Decodes the black, white and gray runs goo_encode_layer writes.
std::vector<uint8_t> goo_decode(const std::vector<uint8_t> &rle)
{
    std::vector<uint8_t> px;
    for (size_t i = 1; i + 1 < rle.size();) {
        const uint8_t b0    = rle[i++];
        const int     kind  = b0 >> 6;
        uint8_t       color = kind == 0 ? 0 : 0xFF;
        if (kind == 1)
            color = rle[i++];
        uint32_t len = b0 & 0xF;
        for (int extra = (b0 >> 4) & 0x3, shift = 4 + 8 * (extra - 1); extra > 0; --extra, shift -= 8)
            len |= uint32_t(rle[i++]) << shift;
        px.insert(px.end(), len, color);
    }
    return px;
}

// Decodes a GOO V5 partition block into 3-bit gray values, checking its magic and checksum.
std::vector<uint8_t> goo5_decode(const std::vector<uint8_t> &block)
{
    std::vector<uint8_t> px;
    if (block.size() < 2 || block.front() != 0x55)
        return px;
    uint8_t sum = 0;
    for (size_t i = 1; i + 1 < block.size(); ++i)
        sum = uint8_t(sum + block[i]);
    if (uint8_t(~sum) != block.back())
        return px;
    uint8_t prev = 0;
    for (size_t i = 1; i + 1 < block.size(); ++i) {
        const uint8_t tag = block[i];
        if (tag >> 6 == 1) {
            uint32_t count = tag & 0xF;
            for (int extra = (tag >> 4) & 0x3, shift = 4; extra > 0; --extra, shift += 8)
                count |= uint32_t(block[++i]) << shift;
            px.insert(px.end(), count + 1, prev);
        } else if (tag >> 6 == 2) {
            prev = uint8_t(prev + (tag == 0xA0 ? 32 : (tag & 0x3F) - 32));
            px.push_back(prev);
        } else {
            const int count = (tag >> 3) & 0x7;
            prev            = count != 0 ? uint8_t(tag & 0x7) : block[++i];
            px.insert(px.end(), count != 0 ? count : (tag & 0x7) + 1, prev);
        }
    }
    return px;
}

// Draws the lines cxdlp_encode_layer writes into a w x h image, and checks they come column by column.
std::vector<uint8_t> cxdlp_decode(const std::vector<uint8_t> &lines, size_t w, size_t h)
{
    std::vector<uint8_t> px(w * h, 0);
    size_t               last_x = 0;
    for (size_t i = 0; i + 6 <= lines.size(); i += 6) {
        const uint8_t *l       = &lines[i];
        const size_t   start_y = ((size_t(l[0]) << 8 | l[1]) >> 3) & 0x1FFF;
        const size_t   end_y   = ((size_t(l[1]) << 16 | size_t(l[2]) << 8 | l[3]) >> 6) & 0x1FFF;
        const size_t   x       = (size_t(l[3]) << 8 | l[4]) & 0x3FFF;
        REQUIRE(x >= last_x);
        REQUIRE(start_y <= end_y);
        REQUIRE(end_y < h);
        REQUIRE(x < w);
        last_x = x;
        for (size_t y = start_y; y <= end_y; ++y)
            px[y * w + x] = l[5];
    }
    return px;
}

// Decodes CTB runs into 7-bit gray values, as UVtools' CtbRleCodec reads them.
std::vector<uint8_t> ctb_decode(const std::vector<uint8_t> &rle)
{
    std::vector<uint8_t> px;
    for (size_t n = 0; n < rle.size(); ++n) {
        uint8_t  code   = rle[n];
        uint32_t stride = 1;
        if (code & 0x80) {
            code &= 0x7F;
            const uint8_t slen = rle[++n];
            if ((slen & 0x80) == 0)
                stride = slen;
            else if ((slen & 0xC0) == 0x80) {
                stride = (uint32_t(slen & 0x3F) << 8) + rle[n + 1];
                n += 1;
            } else if ((slen & 0xE0) == 0xC0) {
                stride = (uint32_t(slen & 0x1F) << 16) + (uint32_t(rle[n + 1]) << 8) + rle[n + 2];
                n += 2;
            } else {
                stride = (uint32_t(slen & 0xF) << 24) + (uint32_t(rle[n + 1]) << 16) + (uint32_t(rle[n + 2]) << 8) + rle[n + 3];
                n += 3;
            }
        }
        px.insert(px.end(), stride, code);
    }
    return px;
}

std::vector<uint8_t> read_file(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("GOO layer encoding round-trips", "[sla_archive]")
{
    std::vector<uint8_t> px(5000, 0);
    std::fill(px.begin() + 100, px.begin() + 4200, uint8_t(0xFF));
    px[4200] = 0x80;
    px[4201] = 0x10;
    const std::vector<uint8_t> rle = goo_encode_layer(px.data(), px.size());

    REQUIRE(rle.front() == 0x55);
    uint8_t sum = 0;
    for (size_t i = 1; i + 1 < rle.size(); ++i)
        sum = uint8_t(sum + rle[i]);
    CHECK(rle.back() == uint8_t(~sum));
    CHECK(goo_decode(rle) == px);
}

TEST_CASE("CXDLP layer encoding round-trips", "[sla_archive]")
{
    const size_t         w = 150, h = 90;
    std::vector<uint8_t> px(w * h, 0);
    for (size_t y = 10; y < 80; ++y)
        for (size_t x = 5; x < 140; ++x)
            px[y * w + x] = 0xFF;
    px[10 * w + 5]  = 0x80; // a gray pixel starting a column
    px[79 * w + 139] = 0x20; // and one ending another
    px[(h - 1) * w + (w - 1)] = 0xFF; // the last pixel of the image
    const std::vector<uint8_t> lines = cxdlp_encode_layer(px.data(), w, h);
    REQUIRE(lines.size() % 6 == 0);
    CHECK(cxdlp_decode(lines, w, h) == px);
    CHECK(cxdlp_encode_layer(std::vector<uint8_t>(w * h, 0).data(), w, h).empty());
}

TEST_CASE("CTB layer encoding round-trips", "[sla_archive]")
{
    std::vector<uint8_t> px(300000, 0);
    std::fill(px.begin() + 1000, px.begin() + 200000, uint8_t(0xFF));
    px[200000] = 0x81;
    px[200001] = 0x80; // the same 7-bit gray as the pixel before
    px[250000] = 0x11;
    std::fill(px.begin(), px.begin() + 3, uint8_t(0xFF)); // starts white
    const std::vector<uint8_t> rle = ctb_encode_layer(px.data(), px.size());
    std::vector<uint8_t>       gray7(px.size());
    std::transform(px.begin(), px.end(), gray7.begin(), [](uint8_t v) { return uint8_t(v >> 1); });
    CHECK(ctb_decode(rle) == gray7);

    // Scrambling with the file key is its own inverse, and key 0 leaves the data alone.
    std::vector<uint8_t> data = rle;
    ctb_crypt_layer(0x12345678, 7, data);
    CHECK(data != rle);
    ctb_crypt_layer(0x12345678, 7, data);
    CHECK(data == rle);
    ctb_crypt_layer(0, 7, data);
    CHECK(data == rle);
}

TEST_CASE("Encrypted CTB uses Chitubox's AES key", "[sla_archive]")
{
    const std::vector<uint8_t> expected = CTB_SIGNATURE;
    std::vector<uint8_t>       data     = expected;
    ctb_aes_crypt(data, false);
    CHECK(data != expected);
    ctb_aes_crypt(data, true);
    CHECK(data == expected);
    std::vector<uint8_t> odd(17);
    CHECK_THROWS(ctb_aes_crypt(odd, true));
}

TEST_CASE("GOO V5 layer partitions round-trip", "[sla_archive]")
{
    const size_t         w = 300, h = 200;
    std::vector<uint8_t> px(w * h, 0);
    std::fill(px.begin() + 1000, px.begin() + 30000, uint8_t(0xFF));
    for (size_t i = 0; i < 40; ++i)
        px[30000 + i] = uint8_t(i * 6); // a gray ramp: diff and gray chunks
    px[50000]  = 0x80;
    px.back()  = 0xFF;
    for (size_t x0 : {size_t(0), w / 2}) {
        const std::vector<uint8_t> block = goo5_encode_partition(px.data(), w, h, x0, w / 2);
        std::vector<uint8_t>       expected;
        for (size_t y = 0; y < h; ++y)
            for (size_t x = x0; x < x0 + w / 2; ++x)
                expected.push_back(uint8_t((px[y * w + x] * 7 + 127) / 255));
        CHECK(goo5_decode(block) == expected);
    }
    CHECK(goo5_checksum({'a', 'b', 'c'}) == "900150983cd24fb0d6963f7d28e17f72");
}

TEST_CASE("Anycubic layer bounds come from the encoded image", "[sla_archive]")
{
    const size_t         w = 50, h = 40;
    std::vector<uint8_t> px(w * h, 0);
    for (size_t y = 10; y <= 20; ++y)
        for (size_t x = 5; x <= 30; ++x)
            px[y * w + x] = 0xFF;
    px[25 * w + 2] = 0x80; // an anti-aliased pixel
    const std::vector<uint8_t> rle = anycubic_encode_layer(px.data(), px.size());
    size_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    REQUIRE(anycubic_layer_bounds(rle.data(), rle.size(), w, x0, y0, x1, y1));
    CHECK(x0 == 2);
    CHECK(y0 == 10);
    CHECK(x1 == 30);
    CHECK(y1 == 25);
    const std::vector<uint8_t> empty = anycubic_encode_layer(std::vector<uint8_t>(w * h, 0).data(), w * h);
    CHECK(!anycubic_layer_bounds(empty.data(), empty.size(), w, x0, y0, x1, y1));
}

TEST_CASE("Halot X1 pixel pairs round-trip", "[sla_archive]")
{
    const size_t         w = 400, h = 3;
    std::vector<uint8_t> px(w * h, 0);
    std::fill(px.begin() + 10, px.begin() + 390, uint8_t(0xFF)); // a run of 190 pairs: two repeat groups
    px[w + 5] = 0x80;                                              // a pair of different grays
    const std::vector<uint8_t> rle = cxdlpv4_encode_pixel_pairs(px.data(), w, h);
    // Decode: a unit byte with the high bit, then its extra repeats in 7-bit groups.
    std::vector<uint8_t> out;
    for (size_t i = 0; i < rle.size();) {
        const uint8_t unit = rle[i++];
        REQUIRE((unit & 0xC0) == 0x80);
        size_t repeat = 0;
        while (i < rle.size() && (rle[i] & 0x80) == 0)
            repeat = (repeat << 7) | rle[i++];
        for (size_t k = 0; k <= repeat; ++k) {
            out.push_back(uint8_t(unit & 0x7));
            out.push_back(uint8_t((unit >> 3) & 0x7));
        }
    }
    std::vector<uint8_t> expected(px.size());
    std::transform(px.begin(), px.end(), expected.begin(), [](uint8_t v) { return uint8_t(v >> 5); });
    CHECK(out == expected);
    CHECK(rle[0] == 0x80); // the first row starts with 5 black pairs
    CHECK(rle[1] == 4);
}

TEST_CASE("CXDLPv4 checksum is CRC-32 started at 0 and not inverted", "[sla_archive]")
{
    const std::string          text = "123456789";
    const std::vector<uint8_t> data(text.begin(), text.end());
    // Standard CRC-32 of this text is 0xCBF43926; starting at 0 and skipping the final inversion gives this.
    CHECK(cxdlpv4_checksum(data) == 0x2DFD2D88u);
    CHECK(cxdlpv4_checksum({}) == 0u);
}

TEST_CASE("CXDLP printer code comes from the model name", "[sla_archive]")
{
    CHECK(cxdlp_printer_code("Creality Halot Sky CL-89") == "CL-89");
    CHECK(cxdlp_printer_code("Creality Halot Lite CL-89L") == "CL-89L");
    CHECK(cxdlp_printer_code("Creality Halot Ray CL925") == "CL925");
    CHECK(cxdlp_printer_code("Some printer") == "Some printer");
}

TEST_CASE("Anycubic layers count their lit pixels", "[sla_archive]")
{
    // A white run of 256, a black run of 16 and a gray run of 5.
    const std::vector<uint8_t> rle = {0xF1, 0x00, 0x00, 0x10, 0x85};
    CHECK(anycubic_lit_pixels(rle.data(), rle.size()) == 261);
}

namespace {

// The layer image a raster of the printer's display draws for the polygon, as the encoder gets it.
std::vector<uint8_t> draw_display_raster(const SLAPrinterConfig &cfg, const ExPolygon &poly)
{
    std::unique_ptr<sla::RasterBase> raster = create_sla_display_raster(cfg);
    raster->draw(poly);
    std::vector<uint8_t> pixels;
    raster->encode([&pixels](const void *ptr, size_t w, size_t h, size_t num_components) {
        const auto *src = static_cast<const uint8_t *>(ptr);
        pixels.assign(src, src + w * h * num_components);
        return sla::EncodedRaster{};
    });
    return pixels;
}

// A box blur done the plain way, rows then columns, each rounded as apply_raster_filter rounds.
std::vector<uint8_t> reference_blur(const std::vector<uint8_t> &in, int w, int h, int r)
{
    const int div = 2 * r + 1;
    auto      at  = [w, h](const std::vector<uint8_t> &img, int x, int y) { return x < 0 || y < 0 || x >= w || y >= h ? 0 : int(img[y * w + x]); };
    std::vector<uint8_t> rows(in.size()), out(in.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int sum = 0;
            for (int d = -r; d <= r; ++d)
                sum += at(in, x + d, y);
            rows[y * w + x] = uint8_t((sum + div / 2) / div);
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int sum = 0;
            for (int d = -r; d <= r; ++d)
                sum += at(rows, x, y + d);
            out[y * w + x] = uint8_t((sum + div / 2) / div);
        }
    return out;
}

} // namespace

TEST_CASE("Image blur averages each pixel with its neighbors", "[sla_archive]")
{
    SECTION("A lit pixel spreads over the square around it") {
        std::vector<uint8_t> img(5 * 5, 0);
        img[2 * 5 + 2] = 255;
        sla::RasterFilter filter;
        filter.blur_radius = 1;
        sla::apply_raster_filter(img.data(), 5, 5, filter);
        for (int y = 0; y < 5; ++y)
            for (int x = 0; x < 5; ++x)
                CHECK(int(img[y * 5 + x]) == (std::abs(x - 2) <= 1 && std::abs(y - 2) <= 1 ? 28 : 0));
    }
    SECTION("It matches a plain box blur") {
        const int            w = 37, h = 23;
        std::vector<uint8_t> img(w * h);
        uint32_t             seed = 12345;
        for (uint8_t &v : img) {
            seed = seed * 1103515245u + 12345u;
            v    = (seed >> 16) % 3 == 0 ? 0 : uint8_t(seed >> 8);
        }
        for (int r : {1, 2, 3, 10, 40}) {
            std::vector<uint8_t> blurred = img;
            sla::RasterFilter    filter;
            filter.blur_radius = r;
            sla::apply_raster_filter(blurred.data(), w, h, filter);
            CHECK(blurred == reference_blur(img, w, h, r));
        }
    }
}

TEST_CASE("Minimum gray level scales lit pixels up from it", "[sla_archive]")
{
    std::vector<uint8_t> img(256);
    for (int v = 0; v < 256; ++v)
        img[v] = uint8_t(v);
    sla::RasterFilter filter;
    filter.min_grey = 100;
    sla::apply_raster_filter(img.data(), 256, 1, filter);
    CHECK(img[0] == 0);
    CHECK(img[1] == 101);
    CHECK(img[255] == 255);
    CHECK(std::is_sorted(img.begin(), img.end()));
    CHECK(std::all_of(img.begin() + 1, img.end(), [](uint8_t v) { return v >= 100; }));
}

TEST_CASE("Anti-aliasing settings shape the display raster", "[sla_archive]")
{
    SLAPrinterConfig cfg;
    cfg.display_width.value    = 20.;
    cfg.display_height.value   = 20.;
    cfg.display_pixels_x.value = 20;
    cfg.display_pixels_y.value = 20;
    // A triangle, whose slanted edge crosses pixels partly.
    const ExPolygon triangle(Polygon::new_scale({{3., 3.}, {16., 3.}, {3., 16.}}));
    auto is_gray = [](uint8_t v) { return v != 0 && v != 255; };

    // The defaults draw as before: anti-aliased, no blur, grays as drawn.
    CHECK(cfg.sla_antialiasing.value);
    CHECK(sla_raster_filter(cfg).empty());
    const std::vector<uint8_t> aa = draw_display_raster(cfg, triangle);
    CHECK(std::any_of(aa.begin(), aa.end(), is_gray));

    cfg.sla_antialiasing.value = false;
    const std::vector<uint8_t> sharp = draw_display_raster(cfg, triangle);
    CHECK(std::none_of(sharp.begin(), sharp.end(), is_gray));
    CHECK(std::count(sharp.begin(), sharp.end(), uint8_t(255)) > 0);

    cfg.sla_antialiasing.value   = true;
    cfg.sla_min_grey_level.value = 120;
    const std::vector<uint8_t> raised = draw_display_raster(cfg, triangle);
    CHECK(std::all_of(raised.begin(), raised.end(), [](uint8_t v) { return v == 0 || v >= 120; }));
    CHECK(std::any_of(raised.begin(), raised.end(), is_gray));

    cfg.sla_min_grey_level.value = 0;
    cfg.sla_image_blur.value     = 2;
    const std::vector<uint8_t> blurred = draw_display_raster(cfg, triangle);
    CHECK(std::count_if(blurred.begin(), blurred.end(), is_gray) > std::count_if(aa.begin(), aa.end(), is_gray));

    // The filtered raster gives the image apply_raster_filter() makes of the drawn one.
    cfg.sla_min_grey_level.value = 90;
    for (int blur : {0, 1, 3}) {
        cfg.sla_image_blur.value = blur;
        std::vector<uint8_t> expected = aa;
        sla::apply_raster_filter(expected.data(), 20, 20, sla_raster_filter(cfg));
        CHECK(draw_display_raster(cfg, triangle) == expected);
    }
}

TEST_CASE("Resin print files get their format's extension", "[sla_archive]")
{
    CHECK(sla_archive_fix_extension("cube.sl1", slafGOO) == "cube.goo");
    CHECK(sla_archive_fix_extension("cube.pwmx", slafPWMX) == "cube.pwmx");
    CHECK(sla_archive_fix_extension("cube.sl1s", slafSL1) == "cube.sl1s");
    CHECK(sla_archive_fix_extension("cube.goo", slafPWMO) == "cube.pwmo");
    CHECK(sla_archive_fix_extension("cube.sl1", slafPMSQ) == "cube.pmsq");
    CHECK(sla_archive_fix_extension("cube.goo", slafCXDLP) == "cube.cxdlp");
    CHECK(sla_archive_fix_extension("cube.sl1", slafCTB) == "cube.ctb");
    CHECK(sla_archive_fix_extension("cube.pwmx", slafPWMB) == "cube.pwmb");
    CHECK(sla_archive_fix_extension("cube.sl1", slafM5SP) == "cube.m5sp");
    CHECK(sla_archive_fix_extension("cube.cxdlp", slafCXDLPV4) == "cube.cxdlpv4");
    CHECK(sla_archive_fix_extension("cube.sl1", slafGOO5) == "cube.goo");
    CHECK(sla_archive_fix_extension("cube.pm5s", slafPM4N) == "cube.pm4n");
    CHECK(sla_archive_fix_extension("cube.pm4n", slafPWSZ) == "cube.pwsz");
    CHECK(sla_archive_fix_extension("cube.sl1", slafPP1M) == "cube.pp1m");
    CHECK(sla_archive_fix_extension("cube.3mf", slafPreForm) == "cube.preform.3mf");
    CHECK(sla_archive_fix_extension("cube.preform.3mf", slafPreForm) == "cube.preform.3mf");
    CHECK(sla_archive_fix_extension("cube.sl1", slafCTBE5) == "cube.ctb");
}

TEST_CASE("A sliced cube exports in every resin format", "[sla_archive]")
{
    Model model;
    model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)))->add_instance();
    model.objects.front()->instances.front()->set_offset(Vec3d(20., 20., 0.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("supports_enable", new ConfigOptionBool(false));
    config.set_key_value("pad_enable", new ConfigOptionBool(false));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.05));
    config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));

    const auto dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    boost::filesystem::create_directories(dir);

    for (SLAArchiveFormat format : {slafSL1, slafPWMX, slafPMSQ, slafPWMB, slafPM3N, slafPM5S, slafGOO, slafCXDLP, slafCXDLPV4, slafCTB, slafGOO5, slafPM4N, slafPM7, slafPWSZ, slafCTBE4, slafCTBE5}) {
        config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(format));
        SLAPrint print;
        print.apply(model, config);
        print.process();
        REQUIRE(!print.print_layers().empty());

        const std::string path = (dir / ("cube" + sla_archive_extension(format))).string();
        print.export_print(path, {});
        const std::vector<uint8_t> data = read_file(path);
        REQUIRE(data.size() > 64);
        if (format == slafSL1)
            CHECK(std::string(data.begin(), data.begin() + 2) == "PK");
        else if (format == slafPWMX || format == slafPMSQ) {
            CHECK(std::string(data.begin(), data.begin() + 8) == "ANYCUBIC");
            // The table offsets in the intro point at their tags.
            auto u32 = [&data](size_t at) { return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24; };
            CHECK(std::string(data.begin() + u32(20), data.begin() + u32(20) + 6) == "HEADER");
            CHECK(std::string(data.begin() + u32(28), data.begin() + u32(28) + 7) == "PREVIEW");
            const uint32_t layers = u32(36);
            REQUIRE(std::string(data.begin() + layers, data.begin() + layers + 8) == "LAYERDEF");
            const uint32_t count = u32(layers + 16);
            CHECK(count == print.print_layers().size());
            // The first layer image starts where the intro says, the last one ends the file.
            CHECK(u32(layers + 20) == u32(44));
            const size_t last = layers + 20 + 32 * (count - 1);
            CHECK(u32(last) + u32(last + 4) == data.size());
        }
        else if (format == slafPWMB || format == slafPM3N || format == slafPM5S || format == slafPM4N) {
            auto u32 = [&data](size_t at) { return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24; };
            auto tag = [&data](uint32_t at, const std::string &name) { return std::string(data.begin() + at, data.begin() + at + name.size()) == name; };
            const uint32_t version = format == slafPWMB ? 516 : format == slafPM3N ? 517 : 518; // PM5S, PM4N
            CHECK(tag(0, "ANYCUBIC"));
            CHECK(u32(12) == version);
            CHECK(u32(16) == (version == 516 ? 8u : version == 517 ? 9u : 11u));
            CHECK(u32(20) == (version == 516 ? 52u : version == 517 ? 56u : 64u));
            CHECK(tag(u32(20), "HEADER"));
            CHECK(u32(u32(20) + 12) == (version == 516 ? 84u : version == 517 ? 92u : 96u));
            CHECK(tag(u32(28), "PREVIEW"));
            CHECK(u32(u32(28) + 12) == 16 + 12 + 224 * 168 * 2);
            // The gray level table sits between the preview and the layer definitions.
            CHECK(u32(32) == u32(28) + 16 + 12 + 224 * 168 * 2);
            CHECK(u32(u32(32) + 4) == 16);
            const uint32_t layers = u32(36);
            REQUIRE(layers == u32(32) + 28);
            REQUIRE(tag(layers, "LAYERDEF"));
            CHECK(tag(u32(40), "EXTRA"));
            CHECK(u32(40) == layers + 16 + u32(layers + 12));
            CHECK(tag(u32(44), "MACHINE"));
            CHECK(u32(u32(44) + 12) == (version == 518 ? 224u : 156u));
            CHECK(u32(u32(44) + 16 + 96 + 16 + 20) == (format == slafPWMB ? 517u : version)); // newest version the printer reads
            if (version >= 517) {
                CHECK(u32(u32(24) + 32) == 164); // software
                CHECK(tag(u32(52), "MODEL"));
            }
            if (version >= 518) {
                CHECK(tag(u32(56), "SUBIMGS"));
                CHECK(tag(u32(60), "PREVIEW2"));
                CHECK(u32(60) + 16 + 12 + 330 * 190 * 2 == u32(48));
            }
            const uint32_t count = u32(layers + 16);
            REQUIRE(count == print.print_layers().size());
            // The layer images follow each other from the image address to the end of the file, and the
            // cube's layers have lit pixels.
            uint32_t address = u32(48);
            for (uint32_t i = 0; i < count; ++i) {
                const size_t def = layers + 20 + 32 * i;
                CHECK(u32(def) == address);
                CHECK(u32(def + 24) == anycubic_lit_pixels(data.data() + address, u32(def + 4)));
                CHECK(u32(def + 24) > 0);
                if (version >= 518) {
                    const size_t sub = u32(56) + 24 + 44 * i;
                    CHECK(u32(sub) == address);
                    CHECK(u32(sub + 8) == u32(def + 24));
                }
                address += u32(def + 4);
            }
            CHECK(address == data.size());
        }
        else if (format == slafCTB) {
            auto u32 = [&data](size_t at) { return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24; };
            CHECK(u32(0) == 0x12FD0086);
            CHECK(u32(4) == 3);
            CHECK(u32(52) == 240);
            CHECK(u32(56) == 160);
            const uint32_t layers = u32(68);
            REQUIRE(layers == print.print_layers().size());
            const uint32_t key = u32(100);
            CHECK(key != 0);
            // Previews 400x300 and 200x125, each a 32-byte record pointing at the data right after it.
            CHECK(u32(60) == 112);
            CHECK(u32(112) == 400);
            CHECK(u32(112 + 8) == 112 + 32);
            const uint32_t small = u32(72);
            CHECK(small == 112 + 32 + u32(112 + 12));
            CHECK(u32(small) == 200);
            CHECK(u32(84) == small + 32 + u32(small + 12)); // print parameters
            CHECK(u32(88) == 60);
            CHECK(u32(104) == u32(84) + 60); // slicer information
            // Each layer's table entry points at its data, after an 84-byte extended record, and the data
            // unscrambles into a full image.
            const uint32_t table = u32(64);
            for (uint32_t i = 0; i < layers; ++i) {
                const size_t   def     = table + 36 * i;
                const uint32_t address = u32(def + 12);
                const uint32_t size    = u32(def + 16);
                CHECK(u32(def + 24) == 84);
                CHECK(u32(address - 84 + 12) == address);
                CHECK(u32(address - 84 + 36) == 84 + size);
                std::vector<uint8_t> rle(data.begin() + address, data.begin() + address + size);
                ctb_crypt_layer(key, i, rle);
                CHECK(ctb_decode(rle).size() == 240 * 160);
                if (i + 1 == layers)
                    CHECK(address + size == data.size());
            }
        }
        else if (format == slafCTBE4 || format == slafCTBE5) {
            auto u32 = [](const std::vector<uint8_t> &d, size_t at) { return uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24; };
            const uint32_t version = format == slafCTBE4 ? 4 : 5;
            CHECK(u32(data, 0) == 0x12FD0107);
            CHECK(u32(data, 4) == 288);
            CHECK(u32(data, 8) == 48);
            CHECK(u32(data, 16) == version);
            // The settings decrypt into the print's.
            std::vector<uint8_t> settings(data.begin() + 48, data.begin() + 48 + 288);
            ctb_aes_crypt(settings, false);
            CHECK(u32(settings, 0) == 0xCAFEBABE);
            CHECK(u32(settings, 4) == 0);
            CHECK(u32(settings, 56) == 240);
            CHECK(u32(settings, 60) == 160);
            const uint32_t layers = u32(settings, 64);
            REQUIRE(layers == print.print_layers().size());
            CHECK(u32(settings, 244) == layers - 1);
            const uint32_t key = u32(settings, 128);
            CHECK(key != 0);
            // Previews 400x300 and 200x125, each a 16-byte record pointing at the data right after it.
            const uint32_t large = u32(settings, 68), small = u32(settings, 72);
            CHECK(large == 48 + 288);
            CHECK(u32(data, large) == 400);
            CHECK(u32(data, large + 8) == large + 16);
            CHECK(small == large + 16 + u32(data, large + 12));
            CHECK(u32(data, small) == 200);
            // The machine name, then the 320-byte disclaimer and, in version 5, the resin parameters.
            const uint32_t machine = u32(settings, 160);
            CHECK(machine == small + 16 + u32(data, small + 12));
            const uint32_t disclaimer = u32(settings, 264);
            CHECK(disclaimer == machine + u32(settings, 164));
            CHECK(u32(settings, 268) == 320);
            CHECK(std::string(data.begin() + disclaimer, data.begin() + disclaimer + 13) == "Layout and re");
            const uint32_t resin = u32(settings, 276);
            uint32_t       pointers = disclaimer + 320;
            if (version == 5) {
                REQUIRE(resin == pointers);
                pointers = resin + 40 + u32(data, resin + 12) + u32(data, resin + 20) + u32(data, resin + 28);
                CHECK(u32(data, resin + 8) + u32(data, resin + 28) == pointers); // the machine name comes last
            } else
                CHECK(resin == 0);
            CHECK(u32(settings, 8) == pointers);
            // Each pointer leads to an 88-byte layer record followed by its data, which unscrambles into a
            // full image; the layers follow each other.
            uint32_t address = pointers + 16 * layers;
            for (uint32_t i = 0; i < layers; ++i) {
                CHECK(u32(data, pointers + 16 * i) == address);
                CHECK(u32(data, pointers + 16 * i + 4) == 0);
                CHECK(u32(data, pointers + 16 * i + 8) == 88);
                CHECK(u32(data, address) == 88);
                CHECK(u32(data, address + 16) == address + 88);
                CHECK(u32(data, address + 36) == 0); // not AES encrypted
                const uint32_t size = u32(data, address + 24);
                std::vector<uint8_t> rle(data.begin() + address + 88, data.begin() + address + 88 + size);
                ctb_crypt_layer(key, i, rle);
                CHECK(ctb_decode(rle).size() == 240 * 160);
                address += 88 + size;
            }
            // Version 5's eight extra bytes, then the signature the header points at and four closing bytes.
            if (version == 5) {
                CHECK(u32(data, address) == 0x422052FA);
                address += 8;
            }
            CHECK(u32(data, 24) == address);
            REQUIRE(u32(data, 20) == 32);
            CHECK(std::vector<uint8_t>(data.begin() + address, data.begin() + address + 32) == CTB_SIGNATURE);
            REQUIRE(address + 32 + 4 == data.size());
            CHECK(u32(data, address + 32) == 0x6D4232B3);
        }
        else if (is_anycubic_zip(format)) {
            // A zip holding the settings, the layer table, the scene and one image per layer.
            CHECK(std::string(data.begin(), data.begin() + 2) == "PK");
            const std::string text(data.begin(), data.end());
            for (const char *entry : {"anycubic_photon_resins.pwsp", "layers_controller.conf", "lcd_function.json", "print_info.json",
                                      "software_info.conf", "calc_layer_volumes.data", "scene.slice", "layer_images/layer_0.pw0Img"})
                CHECK(text.find(entry) != std::string::npos);
            const std::string last = "layer_images/layer_" + std::to_string(print.print_layers().size() - 1) + ".pw0Img";
            CHECK(text.find(last) != std::string::npos);
        }
        else if (format == slafGOO5) {
            auto u32 = [&data](size_t at) { return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24; };
            CHECK(std::string(data.begin(), data.begin() + 4) == "V5.1");
            // The V3 header, then the partition count, the three table addresses, anti-aliasing, the pixel
            // width and the extension table address.
            constexpr size_t v3 = 195477;
            CHECK(u32(v3 - 7) == v3);
            const uint8_t  parts       = data[v3];
            const uint32_t layer_table = u32(v3 + 1), image_table = u32(v3 + 5), resin_table = u32(v3 + 9);
            CHECK(parts == 2);
            CHECK(data[v3 + 14] == 3);
            CHECK(u32(v3 + 15) == 0);
            CHECK(layer_table == v3 + 19);
            const uint32_t layers = (image_table - layer_table - 1) / 8;
            REQUIRE(layers == print.print_layers().size());
            CHECK(u32(195310) == layers); // the header's layer count, after the previews
            CHECK(data[layer_table] == 0xA1);
            CHECK(data[image_table] == 0xA2);
            CHECK(resin_table == image_table + 1 + 8 * layers * parts);
            CHECK(data[resin_table] == 0xA3);
            CHECK(u32(resin_table + 1) == 1);
            const uint32_t content = resin_table + 13;
            // Layer records follow the tables, then the partitions, each decoding to half the image.
            for (uint32_t i = 0; i < layers; ++i) {
                CHECK(u32(layer_table + 1 + 8 * i) == content + 66 * i);
                CHECK(u32(layer_table + 5 + 8 * i) == 66);
                CHECK(data[content + 66 * i + 64] == 0x0D);
            }
            uint32_t address = content + 66 * layers;
            for (uint32_t k = 0; k < layers * parts; ++k) {
                const uint32_t at = u32(image_table + 1 + 8 * k), size = u32(image_table + 5 + 8 * k);
                CHECK(at == address);
                REQUIRE(size > 2);
                CHECK(goo5_decode(std::vector<uint8_t>(data.begin() + at, data.begin() + at + size - 2)).size() == 120 * 160);
                address += size;
            }
            // The resin record, then the MD5 of everything before it.
            CHECK(u32(resin_table + 5) == address);
            CHECK(u32(resin_table + 9) == 270);
            CHECK(data[address] == 0x66);
            REQUIRE(address + 270 + 32 == data.size());
            CHECK(std::string(data.end() - 32, data.end()) == goo5_checksum(std::vector<uint8_t>(data.begin(), data.end() - 32)));
        }
        else if (format == slafCXDLPV4) {
            auto u32  = [&data](size_t at) { return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24; };
            auto be32 = [&data](size_t at) { return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | uint32_t(data[at + 3]); };
            CHECK(be32(0) == 9);
            CHECK(std::string(data.begin() + 4, data.begin() + 13) == std::string("CXSW3DV2\0", 9));
            CHECK((data[13] << 8 | data[14]) == 4);
            // The printer model is stored with its terminating zero, then the little-endian header.
            const size_t h = 19 + be32(15);
            CHECK(data[h - 1] == 0);
            CHECK((data[h] | data[h + 1] << 8) == 240);
            CHECK((data[h + 2] | data[h + 3] << 8) == 160);
            const uint32_t layers = u32(h + 36);
            REQUIRE(layers == print.print_layers().size());
            // Previews 120 and 300, each a 32-byte record pointing at the image right after it.
            const uint32_t small = u32(h + 28), large = u32(h + 40);
            CHECK(small == h + 80);
            CHECK(u32(small) == 120);
            CHECK(u32(small + 8) == small + 32);
            CHECK(large == small + 32 + u32(small + 12));
            CHECK(u32(large) == 300);
            const uint32_t params = u32(h + 52);
            CHECK(params == large + 32 + u32(large + 12));
            CHECK(u32(h + 56) == 68);
            CHECK(u32(h + 68) == 0); // not encrypted
            CHECK(u32(h + 72) == params + 68);
            CHECK(u32(h + 76) == 76);
            const uint32_t table = u32(h + 32);
            CHECK(table == params + 68 + 76);
            // Each layer's entry points at a 44-byte record followed by its run-length data, which decodes
            // into a full image; the layers follow each other, and a big-endian checksum ends the file.
            uint32_t address = table + 40 * layers;
            for (uint32_t i = 0; i < layers; ++i) {
                const size_t def = table + 40 * i;
                CHECK(u32(def + 12) == address);
                REQUIRE(u32(def + 16) > 44);
                const std::vector<uint8_t> rle(data.begin() + address + 44, data.begin() + address + u32(def + 16));
                CHECK(ctb_decode(rle).size() == 240 * 160);
                CHECK(u32(def + 28) > 0); // the cube's area
                address += u32(def + 16);
            }
            REQUIRE(address + 4 == data.size());
            CHECK(be32(address) == cxdlpv4_checksum(std::vector<uint8_t>(data.begin(), data.begin() + address)));
        }
        else if (format == slafCXDLP) {
            auto be32 = [&data](size_t at) { return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | uint32_t(data[at + 3]); };
            auto be16 = [&data](size_t at) { return uint16_t(data[at] << 8 | data[at + 1]); };
            CHECK(be32(0) == 9);
            CHECK(std::string(data.begin() + 4, data.begin() + 13) == std::string("CXSW3DV2\0", 9));
            CHECK(be16(13) == 3);
            // No Creality code in the default printer model, so the model name is stored as is.
            const uint32_t model_len = be32(15);
            size_t         at        = 19 + model_len;
            const uint16_t layers    = be16(at);
            CHECK(layers == print.print_layers().size());
            CHECK(be16(at + 2) == 240);
            CHECK(be16(at + 4) == 160);
            at += 6 + 64;
            // Three RGB565 previews, each followed by a line break.
            for (size_t size : {116, 290, 290}) {
                at += size * size * 2;
                CHECK(data[at] == 0x0D);
                CHECK(data[at + 1] == 0x0A);
                at += 2;
            }
            // Display width, height and layer height as UTF-16BE text.
            auto text = [&]() {
                const uint32_t n = be32(at);
                std::string    t;
                for (uint32_t i = 0; i < n; i += 2)
                    t += char(data[at + 4 + i + 1]);
                at += 4 + n;
                return t;
            };
            CHECK(text() == "60");
            CHECK(text() == "40");
            CHECK(text() == "0.05");
            at += 11 * 2;
            at += 4 * layers;
            CHECK(data[at] == 0x0D);
            at += 2;
            // Version 3 slicer information: software and material names, 20 bytes of settings, a line break.
            at += 4 + be32(at);
            at += 4 + be32(at);
            at += 20;
            CHECK(data[at] == 0x0D);
            at += 2;
            size_t lines_total = 0;
            for (uint16_t i = 0; i < layers; ++i) {
                const uint32_t count = be32(at + 4);
                lines_total += count;
                at += 8 + 6 * count;
                REQUIRE(data[at] == 0x0D);
                at += 2;
            }
            CHECK(lines_total > 0);
            CHECK(be32(at) == 9);
            CHECK(std::string(data.begin() + at + 4, data.begin() + at + 13) == std::string("CXSW3DV2\0", 9));
            at += 13;
            // CRC-32 of everything before it, started at 0 and not inverted.
            REQUIRE(at + 4 == data.size());
            uint32_t crc = 0;
            for (size_t i = 0; i < at; ++i) {
                crc ^= data[i];
                for (int k = 0; k < 8; ++k)
                    crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
            }
            CHECK(be32(at) == crc);
        }
        else {
            CHECK(std::string(data.begin(), data.begin() + 4) == "V3.0");
            // The header is 195477 bytes, as Elegoo's spec gives it, and stores where the layers start.
            auto be32 = [&data](size_t at) { return uint32_t(data[at]) << 24 | uint32_t(data[at + 1]) << 16 | uint32_t(data[at + 2]) << 8 | uint32_t(data[at + 3]); };
            CHECK(be32(195470) == 195477);
            // The first layer record: pause, 15 floats, light PWM and a delimiter, then the data length
            // and the run-length data, which starts with its magic.
            CHECK(be32(195477 + 66) > 2);
            CHECK(data[195477 + 70] == 0x55);
            // The file ends in the magic after three zero bytes.
            CHECK(std::vector<uint8_t>(data.end() - 8, data.end()) == std::vector<uint8_t>({0x07, 0, 0, 0, 0x44, 0x4C, 0x50, 0}));
        }
    }
    boost::filesystem::remove_all(dir);
}

TEST_CASE("Resin print estimate times MSLA layers by their motion", "[sla_archive]")
{
    Model model;
    model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)))->add_instance();
    model.objects.front()->instances.front()->set_offset(Vec3d(20., 20., 0.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("supports_enable", new ConfigOptionBool(false));
    config.set_key_value("pad_enable", new ConfigOptionBool(false));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.05));
    config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));
    config.set_key_value("exposure_time", new ConfigOptionFloat(2.));
    config.set_key_value("initial_exposure_time", new ConfigOptionFloat(30.));
    config.set_key_value("bottom_layer_count", new ConfigOptionInt(4));
    config.set_key_value("lift_distance", new ConfigOptionFloat(6.));
    config.set_key_value("lift_speed", new ConfigOptionFloat(120.));
    config.set_key_value("bottom_lift_distance", new ConfigOptionFloat(8.));
    config.set_key_value("bottom_lift_speed", new ConfigOptionFloat(60.));
    config.set_key_value("retract_speed", new ConfigOptionFloat(240.));
    config.set_key_value("wait_before_exposure", new ConfigOptionFloat(1.));
    config.set_key_value("bottle_volume", new ConfigOptionFloat(1000.));
    config.set_key_value("bottle_weight", new ConfigOptionFloat(1.1));
    config.set_key_value("bottle_cost", new ConfigOptionFloat(30.));

    config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(slafGOO));
    SLAPrint print;
    print.apply(model, config);
    print.process();
    const size_t layers = print.print_layers().size();
    REQUIRE(layers > 4);

    // Bottom layer: 30 s exposure + 1 s wait + 8 mm up at 60 mm/min + 8 mm down at 240 mm/min = 41 s.
    // Normal layer: 2 s + 1 s + 6 mm at 120 mm/min + 6 mm at 240 mm/min = 7.5 s.
    const SLAPrintEstimate goo = sla_print_estimate(print);
    CHECK(std::abs(goo.time_s - (4 * 41. + double(layers - 4) * 7.5)) < 1.);
    CHECK(goo.time_s == double(msla_print_settings(print, layers).print_time_s));
    // A 10 x 10 x 2 mm cube is 0.2 ml, 1.1 g/ml and 0.03 per ml.
    CHECK(std::abs(goo.volume_ml - 0.2) < 0.02);
    CHECK(std::abs(goo.weight_g - goo.volume_ml * 1.1) < 1e-3);
    CHECK(std::abs(goo.cost - goo.volume_ml * 0.03) < 1e-4);

    // The cached estimate follows a price change, which re-runs no step.
    SLAPrintEstimateCache cache;
    CHECK(cache.get(print).cost == goo.cost);
    config.set_key_value("bottle_cost", new ConfigOptionFloat(60.));
    print.apply(model, config);
    print.process();
    CHECK(cache.get(print).cost == sla_print_estimate(print).cost);
    CHECK(std::abs(cache.get(print).cost - 2. * goo.cost) < 1e-4);
    CHECK(cache.get(print).time_s == goo.time_s);

    // SL1 tilts instead of lifting, so it keeps the engine's own estimate.
    config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(slafSL1));
    print.apply(model, config);
    print.process();
    CHECK(sla_print_estimate(print).time_s == print.print_statistics().estimated_print_time);
}

TEST_CASE("Two-stage motion and waits reach the formats that store them", "[sla_archive]")
{
    Model model;
    model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)))->add_instance();
    model.objects.front()->instances.front()->set_offset(Vec3d(20., 20., 0.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("supports_enable", new ConfigOptionBool(false));
    config.set_key_value("pad_enable", new ConfigOptionBool(false));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));
    config.set_key_value("bottom_layer_count", new ConfigOptionInt(2));
    config.set_key_value("lift_distance", new ConfigOptionFloat(2.));
    config.set_key_value("lift_speed", new ConfigOptionFloat(60.));
    config.set_key_value("lift_distance2", new ConfigOptionFloat(4.));
    config.set_key_value("lift_speed2", new ConfigOptionFloat(240.));
    config.set_key_value("bottom_lift_distance", new ConfigOptionFloat(3.));
    config.set_key_value("bottom_lift_speed", new ConfigOptionFloat(60.));
    config.set_key_value("bottom_lift_distance2", new ConfigOptionFloat(5.));
    config.set_key_value("bottom_lift_speed2", new ConfigOptionFloat(120.));
    config.set_key_value("retract_speed", new ConfigOptionFloat(240.));
    config.set_key_value("retract_distance2", new ConfigOptionFloat(1.));
    config.set_key_value("retract_speed2", new ConfigOptionFloat(60.));
    config.set_key_value("wait_before_exposure", new ConfigOptionFloat(1.));
    config.set_key_value("wait_after_exposure", new ConfigOptionFloat(2.));
    config.set_key_value("wait_after_lift", new ConfigOptionFloat(0.5));

    SLAPrint print;
    auto settings = [&](SLAArchiveFormat format) {
        config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(format));
        print.apply(model, config);
        print.process();
        return msla_print_settings(print, print.print_layers().size());
    };

    const MSLAPrintSettings goo = settings(slafGOO);
    CHECK(goo.lift1(false) == Catch::Approx(2.f));
    CHECK(goo.lift2(false) == Catch::Approx(4.f));
    CHECK(goo.retract2(false) == Catch::Approx(1.f));
    CHECK(goo.retract1(false) == Catch::Approx(5.f));
    // 1 + 2 + 0.5 s of waits; 2 mm at 60, 4 mm at 240, 5 mm at 240 and 1 mm at 60 mm/min.
    CHECK(goo.off_time_s(false) == Catch::Approx(3.5f + 2.f + 1.f + 1.25f + 1.f));
    // Bottom: 3 mm at 60, 5 mm at 120, 7 mm at 240 and 1 mm at 60 mm/min.
    CHECK(goo.off_time_s(true) == Catch::Approx(3.5f + 3.f + 2.5f + 1.75f + 1.f));

    // CXDLPv4 keeps both stages and the waits, as GOO does.
    const MSLAPrintSettings cxdlpv4 = settings(slafCXDLPV4);
    CHECK(cxdlpv4.lift2(false) == Catch::Approx(4.f));
    CHECK(cxdlpv4.retract2(false) == Catch::Approx(1.f));
    CHECK(cxdlpv4.off_time_s(false) == Catch::Approx(goo.off_time_s(false)));

    // So does encrypted CTB.
    const MSLAPrintSettings ctbe = settings(slafCTBE5);
    CHECK(ctbe.lift2(false) == Catch::Approx(4.f));
    CHECK(ctbe.retract2(false) == Catch::Approx(1.f));
    CHECK(ctbe.off_time_s(false) == Catch::Approx(goo.off_time_s(false)));

    // A format without a second stage lifts the whole way at the first speed, and CTB keeps the waits in its
    // light-off delay.
    const MSLAPrintSettings ctb = settings(slafCTB);
    CHECK(ctb.lift1(false) == Catch::Approx(6.f));
    CHECK(ctb.lift2(false) == 0.f);
    CHECK(ctb.retract2(false) == 0.f);
    CHECK(ctb.off_time_s(false) == Catch::Approx(3.5f + 6.f + 1.5f));

    // Anycubic files have no place for the waits after exposure and lift.
    const MSLAPrintSettings pwmx = settings(slafPWMX);
    CHECK(pwmx.lift1(true) == Catch::Approx(8.f));
    CHECK(pwmx.off_time_s(true) == Catch::Approx(1.f + 8.f + 2.f));
}

TEST_CASE("A Formlabs printer gets the plate's models as a 3MF for PreForm", "[sla_archive]")
{
    Model model;
    ModelObject *object = model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)));
    object->add_instance()->set_offset(Vec3d(20., 20., 0.));
    object->add_instance()->set_offset(Vec3d(40., 20., 0.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("supports_enable", new ConfigOptionBool(false));
    config.set_key_value("pad_enable", new ConfigOptionBool(false));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.05));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(80, 0), Vec2d(80, 40), Vec2d(0, 40)}));
    config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(slafPreForm));

    SLAPrint print;
    print.apply(model, config);
    print.process();
    REQUIRE(!print.print_layers().empty());

    const auto dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    boost::filesystem::create_directories(dir);
    const std::string path = (dir / ("cube" + sla_archive_extension(slafPreForm))).string();
    print.export_print(path, {});

    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    REQUIRE(open_zip_reader(&zip, path));
    auto entry = [&zip](const char *name) {
        size_t      size = 0;
        void       *data = mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0);
        std::string out  = data != nullptr ? std::string(static_cast<const char *>(data), size) : std::string();
        mz_free(data);
        return out;
    };
    const std::string types = entry("[Content_Types].xml");
    const std::string rels  = entry("_rels/.rels");
    const std::string xml   = entry("3D/3dmodel.model");
    close_zip_reader(&zip);
    CHECK(types.find("Extension=\"model\"") != std::string::npos);
    CHECK(rels.find("Target=\"/3D/3dmodel.model\"") != std::string::npos);

    auto count = [&xml](const std::string &what) {
        size_t n = 0;
        for (size_t at = xml.find(what); at != std::string::npos; at = xml.find(what, at + 1))
            ++n;
        return n;
    };
    // One object per instance, each a closed cube of 8 vertices and 12 triangles, without supports.
    CHECK(count("<object ") == 2);
    CHECK(count("<item ") == 2);
    CHECK(count("<vertex ") == 16);
    CHECK(count("<triangle ") == 24);
    CHECK(xml.find("unit=\"millimeter\"") != std::string::npos);

    // The instances keep their places on the plate.
    double min_x = 1e9, max_x = -1e9;
    for (size_t at = xml.find(" x=\""); at != std::string::npos; at = xml.find(" x=\"", at + 1)) {
        const double x = std::stod(xml.substr(at + 4));
        min_x          = std::min(min_x, x);
        max_x          = std::max(max_x, x);
    }
    CHECK(std::abs((max_x - min_x) - 30.) < 1e-3);
}

TEST_CASE("Every plate prints in its own coordinates", "[sla_archive]")
{
    // The plater lays plates out side by side: a cube on a later plate sits at that plate's origin plus
    // its place on the plate.
    const Vec3d plate_origin(216., -180., 0.);
    auto slice = [](const Vec3d &origin, SLAArchiveFormat format) {
        Model model;
        model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)))->add_instance()->set_offset(origin + Vec3d(20., 20., 0.));

        DynamicPrintConfig config;
        config.apply(SLAFullPrintConfig::defaults());
        config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
        config.set_key_value("supports_enable", new ConfigOptionBool(false));
        config.set_key_value("pad_enable", new ConfigOptionBool(false));
        config.set_key_value("layer_height", new ConfigOptionFloat(0.05));
        config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
        config.set_key_value("display_width", new ConfigOptionFloat(60.));
        config.set_key_value("display_height", new ConfigOptionFloat(40.));
        config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
        config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
        config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));
        config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(format));

        auto print = std::make_unique<SLAPrint>();
        // Nothing is sliced yet, so there is nothing to invalidate.
        CHECK_FALSE(print->set_plate_origin(origin));
        CHECK(print->plate_origin() == origin);
        print->apply(model, config);
        print->process();
        REQUIRE(print->finished());
        return print;
    };
    auto bounds = [](const SLAPrint &print) {
        BoundingBox bb;
        for (const SLAPrint::PrintLayer &layer : print.print_layers())
            for (const ExPolygon &island : layer.transformed_slices())
                bb.merge(get_extents(island.contour));
        return bb;
    };

    SECTION("The layers are where the first plate's are")
    {
        const std::unique_ptr<SLAPrint> first = slice(Vec3d::Zero(), slafSL1);
        const std::unique_ptr<SLAPrint> later = slice(plate_origin, slafSL1);
        const BoundingBox expected = bounds(*first);
        REQUIRE(expected.defined);
        const BoundingBox actual = bounds(*later);
        CHECK(actual.min == expected.min);
        CHECK(actual.max == expected.max);

        // Moving the plate redoes the layers; the same origin keeps them.
        CHECK_FALSE(later->set_plate_origin(plate_origin));
        CHECK(later->finished());
        CHECK(later->set_plate_origin(Vec3d::Zero()));
        CHECK_FALSE(later->finished());
    }

    SECTION("PreForm gets the models where they are on their plate")
    {
        const std::unique_ptr<SLAPrint> later = slice(plate_origin, slafPreForm);
        const auto dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
        boost::filesystem::create_directories(dir);
        const std::string path = (dir / ("cube" + sla_archive_extension(slafPreForm))).string();
        later->export_print(path, {});

        mz_zip_archive zip;
        mz_zip_zero_struct(&zip);
        REQUIRE(open_zip_reader(&zip, path));
        size_t      size = 0;
        void       *data = mz_zip_reader_extract_file_to_heap(&zip, "3D/3dmodel.model", &size, 0);
        const std::string xml = data != nullptr ? std::string(static_cast<const char *>(data), size) : std::string();
        mz_free(data);
        close_zip_reader(&zip);
        REQUIRE(!xml.empty());

        for (const char *axis : {" x=\"", " y=\""})
            for (size_t at = xml.find(axis); at != std::string::npos; at = xml.find(axis, at + 1)) {
                const double v = std::stod(xml.substr(at + 4));
                CHECK(v > -1e-3);
                CHECK(v < 40. + 1e-3);
            }
        boost::filesystem::remove_all(dir);
    }
}
