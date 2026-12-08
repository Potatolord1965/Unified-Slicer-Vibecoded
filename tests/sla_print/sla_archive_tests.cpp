#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ios>
#include "libslic3r/Config.hpp"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>

#include "libslic3r/Format/ElegooGOO.hpp"
#include "libslic3r/Format/SLAArchiveFormats.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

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

TEST_CASE("Resin print files get their format's extension", "[sla_archive]")
{
    CHECK(sla_archive_fix_extension("cube.sl1", slafGOO) == "cube.goo");
    CHECK(sla_archive_fix_extension("cube.pwmx", slafPWMX) == "cube.pwmx");
    CHECK(sla_archive_fix_extension("cube.sl1s", slafSL1) == "cube.sl1s");
    CHECK(sla_archive_fix_extension("cube.goo", slafPWMO) == "cube.pwmo");
    CHECK(sla_archive_fix_extension("cube.sl1", slafPMSQ) == "cube.pmsq");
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
    config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));

    const auto dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    boost::filesystem::create_directories(dir);

    for (SLAArchiveFormat format : {slafSL1, slafPWMX, slafPMSQ, slafGOO}) {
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
