#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Format/SLAArchiveFormats.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/ExposureTest.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"

#include "test_utils.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;

TEST_CASE("Resin exposure test has its features where they belong", "[sla_exposure_test]")
{
    using Test = sla::ExposureTest;
    const indexed_triangle_set its = Test::mesh();

    const BoundingBoxf3 bb = TriangleMesh(its).bounding_box();
    CHECK(bb.min.x() == Catch::Approx(0.));
    CHECK(bb.min.y() == Catch::Approx(0.));
    CHECK(bb.min.z() == Catch::Approx(0.));
    CHECK(bb.max.x() == Catch::Approx(Test::base_x));
    CHECK(bb.max.y() == Catch::Approx(Test::base_y));
    CHECK(bb.max.z() == Catch::Approx(Test::base_height + Test::feature_height));

    const std::vector<ExPolygons> slices = slice_mesh_ex(its, { 0.75f, 3.f, 5.f });
    // The base is one piece.
    CHECK(slices[0].size() == 1);
    // Every pin, wall and block stands apart, the narrowest gap included.
    CHECK(slices[1].size() == Test::pin_diameters.size() + Test::wall_widths.size() + 2 * Test::gap_widths.size());
    // The blocks are lower than the pins and walls.
    CHECK(slices[2].size() == Test::pin_diameters.size() + Test::wall_widths.size());
}

TEST_CASE("Resin exposure test labels each feature with its size", "[sla_exposure_test]")
{
    using Test = sla::ExposureTest;
    const indexed_triangle_set its = Test::mesh();
    const float label_z = float(Test::base_height + Test::label_height / 2.);
    const std::vector<ExPolygons> slices = slice_mesh_ex(its, { label_z });

    // Each digit and each dot is one piece, apart from its neighbours: ".3" is two, "1" one, ".15" three.
    const size_t pins_labels  = 5 * 2 + 1;     // .3 .4 .5 .6 .8 1
    const size_t walls_labels = 6 * 2;         // .2 .3 .4 .5 .6 .8
    const size_t gaps_labels  = 2 + 3 + 4 * 2; // .1 .15 .2 .3 .4 .5
    const size_t features     = Test::pin_diameters.size() + Test::wall_widths.size() + 2 * Test::gap_widths.size();
    CHECK(slices[0].size() == features + pins_labels + walls_labels + gaps_labels);
    // The labels stay on the base.
    const BoundingBox bb = get_extents(slices[0]);
    CHECK(bb.min.x() > 0);
    CHECK(double(bb.max.x()) * SCALING_FACTOR < Test::base_x);
    CHECK(bb.min.y() > 0);
}

TEST_CASE("Resin exposure test labels its plate with the exposure time", "[sla_exposure_test]")
{
    using Test = sla::ExposureTest;
    CHECK(Test::exposure_label(2.25) == "2.25");
    CHECK(Test::exposure_label(3.) == "3");
    CHECK(Test::exposure_label(0.5) == "0.5");
    CHECK(Test::exposure_label(1.999) == "2");
    {
        // The GUI runs with the user's numeric locale; the plate must still read 2.25, not 225.
        const size_t vertices = Test::mesh(2.25).vertices.size();
        ProcessCommaNumericLocale comma;
        if (comma.apply()) {
            CHECK(Test::exposure_label(2.25) == "2.25");
            CHECK(Test::exposure_label(3.) == "3");
            // The size labels on the plate too.
            CHECK(Test::mesh(2.25).vertices.size() == vertices);
        }
    }

    // The label adds islands on the base, and stays on it.
    const float label_z = float(Test::base_height + Test::label_height / 2.);
    const ExPolygons plain    = slice_mesh_ex(Test::mesh(), { label_z }).front();
    const ExPolygons labelled = slice_mesh_ex(Test::mesh(2.5), { label_z }).front();
    CHECK(labelled.size() > plain.size());
    const BoundingBox bb = get_extents(labelled);
    CHECK(double(bb.max.y()) * SCALING_FACTOR < Test::base_y);
}

namespace {
// Two 10 mm cubes side by side, the first with its own exposure time.
SLAPrint &print_two_cubes(SLAPrint &print, Model &model, SLAArchiveFormat format)
{
    for (int i = 0; i < 2; ++i) {
        ModelObject *object = model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)));
        object->add_instance()->set_offset(Vec3d(10. + 20. * i, 15., 0.));
        object->config.set_key_value("supports_enable", new ConfigOptionBool(false));
        object->config.set_key_value("pad_enable", new ConfigOptionBool(false));
    }
    model.objects.front()->config.set_key_value("exposure_time_override", new ConfigOptionFloat(2.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("sla_archive_format", new ConfigOptionEnum<SLAArchiveFormat>(format));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("initial_layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("exposure_time", new ConfigOptionFloat(3.));
    config.set_key_value("initial_exposure_time", new ConfigOptionFloat(30.));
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

TEST_CASE("Objects with their own exposure time print one after another at each height", "[sla_exposure_test]")
{
    SLAPrint print;
    Model    model;
    print_two_cubes(print, model, slafGOO);
    REQUIRE(sla_archive_stores_layer_exposures(slafGOO));

    const size_t print_layers = print.print_layers().size();
    REQUIRE(print_layers > 5);
    const std::vector<SLAPrint::RasterLayer> &raster = print.raster_layers();
    // The 3 bottom layers stay whole; every layer above is split in two.
    REQUIRE(raster.size() == 3 + 2 * (print_layers - 3));
    REQUIRE(print.raster_layer_count() == raster.size());
    for (size_t i = 0; i < 3; ++i) {
        CHECK(raster[i].print_layer == i);
        CHECK(raster[i].slices.empty());
    }
    for (size_t i = 3; i < raster.size(); i += 2) {
        CHECK(raster[i].print_layer == raster[i + 1].print_layer);
        // The shorter time first, each with only its own cube.
        CHECK(raster[i].exposure_s == Catch::Approx(2.));
        CHECK(raster[i + 1].exposure_s == 0.f);
        CHECK(raster[i].slices.size() == 1);
        CHECK(raster[i + 1].slices.size() == 1);
        CHECK(get_extents(raster[i].slices).max.x() < get_extents(raster[i + 1].slices).min.x());
    }

    const MSLAPrintSettings s = msla_print_settings(print, raster.size());
    REQUIRE(s.has_layer_exposures());
    CHECK(s.bottom_layers == 3);
    CHECK(s.exposure(0) == Catch::Approx(30.));
    CHECK(s.exposure(3) == Catch::Approx(2.));
    CHECK(s.exposure(4) == Catch::Approx(3.));
    CHECK(s.layer_z(3) == Catch::Approx(s.layer_z(4)));
    CHECK(s.layer_z(5) == Catch::Approx(s.layer_z(4) + 0.1));
    CHECK(s.layer_time_s(3) < s.layer_time_s(4));
}

TEST_CASE("The cached resin estimate counts the layers split by exposure", "[sla_exposure_test]")
{
    SLAPrint print;
    Model    model;
    print_two_cubes(print, model, slafGOO);
    SLAPrintEstimateCache cache;
    const double          before = cache.get(print).time_s;

    // A shorter exposure for the first object, merged but not rasterized yet, as the preview can see
    // it while the background process runs:
    // the layers are already split there, so the estimate must not change once rasterizing ends.
    model.objects.front()->config.set_key_value("exposure_time_override", new ConfigOptionFloat(1.));
    print.apply(model, print.full_print_config());
    PrintBase::TaskParams params;
    params.to_print_step = int(slapsMergeSlicesAndEval);
    print.set_task(params);
    print.process();
    print.finalize();
    REQUIRE_FALSE(print.raster_layers().empty());
    const double merged = cache.get(print).time_s;
    CHECK(merged == sla_print_estimate(print).time_s);
    CHECK(merged < before);

    print.set_task(PrintBase::TaskParams());
    print.process();
    CHECK(cache.get(print).time_s == sla_print_estimate(print).time_s);
    CHECK(cache.get(print).time_s == merged);
}

TEST_CASE("A print file with one exposure time prints every object at the material's", "[sla_exposure_test]")
{
    SLAPrint print;
    Model    model;
    print_two_cubes(print, model, slafSL1);
    REQUIRE_FALSE(sla_archive_stores_layer_exposures(slafSL1));

    CHECK(print.raster_layers().empty());
    CHECK(print.raster_layer_count() == print.print_layers().size());
    // The split by exposure, and so this warning, belongs to the merge step.
    const auto warnings = print.step_state_with_warnings(slapsMergeSlicesAndEval).warnings;
    CHECK(std::any_of(warnings.begin(), warnings.end(), [](const PrintStateBase::Warning &w) {
        return w.message.find("stores one exposure time") != std::string::npos;
    }));
    const MSLAPrintSettings s = msla_print_settings(print, print.raster_layer_count());
    CHECK_FALSE(s.has_layer_exposures());
    CHECK(s.exposure(5) == Catch::Approx(3.));
}
