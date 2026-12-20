#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Format/SLAArchiveFormats.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;

namespace {
// The thickness of each layer from the tops sla_variable_layer_tops() returns.
std::vector<double> thicknesses(const std::vector<coord_t> &tops)
{
    std::vector<double> out;
    coord_t below = 0;
    for (coord_t top : tops) {
        out.push_back(unscaled(top - below));
        below = top;
    }
    return out;
}

// A 4 mm tall object at the plate: 0.1 mm layers in its lower half, 0.05 mm in its upper half.
SLALayerHeightObject half_fine_object()
{
    return {0., 4., {0., 0.1, 2., 0.1, 2., 0.05, 4., 0.05}};
}
} // namespace

TEST_CASE("Resin variable layers follow the profile up to the top", "[sla_variable_layers]")
{
    const std::vector<coord_t> tops = sla_variable_layer_tops(0.1, 0.1, 0.025, 0.1, {half_fine_object()});
    const std::vector<double>  t    = thicknesses(tops);
    // 20 layers of 0.1 mm to 2 mm, then 40 of 0.05 mm to 4 mm.
    REQUIRE(tops.size() == 60);
    for (size_t i = 0; i < 20; ++i)
        CHECK(t[i] == Catch::Approx(0.1));
    for (size_t i = 20; i < 60; ++i)
        CHECK(t[i] == Catch::Approx(0.05));
    CHECK(unscaled(tops.back()) == Catch::Approx(4.));
}

TEST_CASE("Resin variable layers interpolate the profile and keep to the limits", "[sla_variable_layers]")
{
    SECTION("between two points the height is interpolated") {
        const std::vector<coord_t> tops = sla_variable_layer_tops(0.05, 0.05, 0.025, 0.1, {{0., 10., {0., 0.1, 10., 0.02}}});
        const std::vector<double>  t    = thicknesses(tops);
        // Thinner going up, never below the minimum.
        for (size_t i = 2; i < t.size(); ++i)
            CHECK(t[i] <= t[i - 1] + EPSILON);
        CHECK(t.back() == Catch::Approx(0.025));
    }
    SECTION("a profile beyond the limits is clamped") {
        const std::vector<double> t = thicknesses(sla_variable_layer_tops(0.05, 0.05, 0.025, 0.1, {{0., 2., {0., 0.3, 2., 0.3}}}));
        for (size_t i = 1; i < t.size(); ++i)
            CHECK(t[i] == Catch::Approx(0.1));
    }
    SECTION("the limits never exclude the uniform layer height") {
        const std::vector<double> t = thicknesses(sla_variable_layer_tops(0.05, 0.05, 0.06, 0.08, {{0., 2., {0., 0.01, 2., 0.01}}}));
        for (size_t i = 1; i < t.size(); ++i)
            CHECK(t[i] == Catch::Approx(0.05));
    }
}

TEST_CASE("Resin objects share the thinnest layers where they overlap", "[sla_variable_layers]")
{
    // A 2 mm object without a profile beside the half-fine one, and a 1 mm one lifted 5 mm on supports.
    const SLALayerHeightObject plain{0., 2., {}};
    const SLALayerHeightObject lifted{5., 1., {0., 0.025, 1., 0.025}};
    const std::vector<coord_t> tops = sla_variable_layer_tops(0.1, 0.1, 0.025, 0.1, {half_fine_object(), plain, lifted});
    for (size_t i = 1; i < tops.size(); ++i) {
        const double z = unscaled(tops[i - 1]);
        const double t = unscaled(tops[i] - tops[i - 1]);
        if (z < 2. - EPSILON)
            CHECK(t == Catch::Approx(0.1)); // the uniform height of both
        else if (z < 4. - EPSILON)
            CHECK(t == Catch::Approx(0.05)); // the half-fine object alone
        else if (z < 5. - EPSILON)
            CHECK(t == Catch::Approx(0.1)); // only supports
        else if (z < 6. - EPSILON)
            CHECK(t == Catch::Approx(0.025)); // the lifted object
    }
    CHECK(unscaled(tops.back()) >= 6. - EPSILON);
}

namespace {
// A 4 mm tall cube with the half-fine profile, on its own or with variable layer height off.
SLAPrint &print_cube(SLAPrint &print, Model &model, SLAArchiveFormat format, bool variable)
{
    ModelObject *object = model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 4.)));
    object->add_instance()->set_offset(Vec3d(20., 15., 0.));
    object->config.set_key_value("supports_enable", new ConfigOptionBool(false));
    object->config.set_key_value("pad_enable", new ConfigOptionBool(false));
    object->layer_height_profile.set(half_fine_object().profile);

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(format));
    config.set_key_value("sla_variable_layer_height", new ConfigOptionBool(variable));
    config.set_key_value("sla_min_layer_height", new ConfigOptionFloat(0.025));
    config.set_key_value("sla_max_layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("initial_layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("bottom_layer_count", new ConfigOptionInt(3));
    config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));
    print.apply(model, config);
    print.process();
    return print;
}
} // namespace

TEST_CASE("Resin print files that store layer heights print at variable heights", "[sla_variable_layers]")
{
    for (SLAArchiveFormat format : {slafGOO, slafGOO5, slafCTB, slafCTBE4, slafCTBE5}) {
        SLAPrint print;
        Model    model;
        print_cube(print, model, format, true);

        REQUIRE(!print.variable_layer_tops().empty());
        const std::vector<SLAPrint::PrintLayer> &layers = print.print_layers();
        REQUIRE(layers.size() == 60);
        CHECK(unscaled(layers[19].level()) == Catch::Approx(2.));
        CHECK(unscaled(layers[20].level()) == Catch::Approx(2.05));
        CHECK(unscaled(layers.back().level()) == Catch::Approx(4.));

        // The print file gets each layer's own height.
        const MSLAPrintSettings s = msla_print_settings(print, print.raster_layer_count());
        CHECK(s.has_layer_settings());
        CHECK_FALSE(s.has_layer_exposures());
        CHECK(s.layer_z(0) == Catch::Approx(0.1));
        CHECK(s.layer_z(20) == Catch::Approx(2.05));
        CHECK(s.layer_z(59) == Catch::Approx(4.));
    }
}

TEST_CASE("Resin prints keep the uniform layer height unless variable layer height can be printed", "[sla_variable_layers]")
{
    SECTION("variable layer height is off") {
        SLAPrint print;
        Model    model;
        print_cube(print, model, slafGOO, false);
        CHECK(print.variable_layer_tops().empty());
        CHECK(print.print_layers().size() == 40);
        CHECK_FALSE(msla_print_settings(print, print.raster_layer_count()).has_layer_settings());
    }
    SECTION("the print file stores one layer height") {
        for (SLAArchiveFormat format : {slafSL1, slafPWMX, slafCXDLP, slafCXDLPV4, slafPM4N}) {
            SLAPrint print;
            Model    model;
            print_cube(print, model, format, true);
            CHECK(print.variable_layer_tops().empty());
            CHECK(print.print_layers().size() == 40);
        }
    }
}
