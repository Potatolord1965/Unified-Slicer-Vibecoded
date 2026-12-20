#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/Hollowing.hpp"
#include "libslic3r/SLA/SupportPoint.hpp"
#include "libslic3r/SLA/TrappedVolumes.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;

namespace {

Polygon square(double x, double y, double size)
{
    return Polygon({Point(scaled(x), scaled(y)), Point(scaled(x + size), scaled(y)), Point(scaled(x + size), scaled(y + size)),
                    Point(scaled(x), scaled(y + size))});
}

// A 20 mm square block, 100 layers of 0.05 mm, with a 10 mm square hole
// from layer `from` up to (not including) layer `to`.
std::vector<ExPolygons> block(size_t from, size_t to)
{
    std::vector<ExPolygons> slices(100);
    for (size_t i = 0; i < slices.size(); ++i) {
        ExPolygon layer(square(0., 0., 20.));
        if (i >= from && i < to) {
            Polygon hole = square(5., 5., 10.);
            hole.reverse();
            layer.holes.push_back(hole);
        }
        slices[i] = {layer};
    }
    return slices;
}

std::vector<float> heights()
{
    std::vector<float> out;
    for (size_t i = 0; i < 100; ++i)
        out.push_back(0.025f + 0.05f * float(i));
    return out;
}

} // namespace

TEST_CASE("A closed box traps resin", "[sla_trapped]")
{
    for (bool sealed_below : {true, false}) {
        const std::vector<sla::TrappedVolume> volumes = sla::find_trapped_volumes(block(20, 80), heights(), sealed_below, 10.);
        REQUIRE(volumes.size() == 1);
        CHECK(volumes.front().sealed);
        CHECK(volumes.front().first_layer == 20);
        CHECK(volumes.front().layers.size() == 60);
        CHECK(volumes.front().volume == Catch::Approx(300.).epsilon(0.01));
    }
}

TEST_CASE("A cup open at the top is a suction cup", "[sla_trapped]")
{
    const std::vector<sla::TrappedVolume> volumes = sla::find_trapped_volumes(block(20, 100), heights(), true, 10.);
    REQUIRE(volumes.size() == 1);
    CHECK_FALSE(volumes.front().sealed);
    CHECK(volumes.front().volume == Catch::Approx(400.).epsilon(0.01));
}

TEST_CASE("A hole open towards the vat traps nothing", "[sla_trapped]")
{
    // A tube on supports, and a cup upside down on supports.
    CHECK(sla::find_trapped_volumes(block(0, 100), heights(), false, 10.).empty());
    CHECK(sla::find_trapped_volumes(block(0, 80), heights(), false, 10.).empty());
    // The same standing on the build plate.
    CHECK(sla::find_trapped_volumes(block(0, 100), heights(), true, 10.).size() == 1);
    CHECK(sla::find_trapped_volumes(block(0, 80), heights(), true, 10.).front().sealed);
}

TEST_CASE("Small pockets are left out", "[sla_trapped]")
{
    CHECK(sla::find_trapped_volumes(block(20, 80), heights(), true, 1000.).empty());
}

TEST_CASE("Drain holes open a closed box", "[sla_trapped]")
{
    for (bool sealed_below : {false, true}) {
        std::vector<ExPolygons>               slices  = block(20, 80);
        const std::vector<sla::TrappedVolume> volumes = sla::find_trapped_volumes(slices, heights(), sealed_below, 10.);
        const sla::DrainHoles                 holes   = sla::place_drain_holes(volumes, slices, heights(), sealed_below, 1.5f, 10.f);
        REQUIRE(holes.size() == 1);
        // Straight down on supports, sideways on the build plate.
        CHECK((holes.front().normal.z() == Catch::Approx(1.f)) != sealed_below);
        sla::cut_drainholes(slices, heights(), 0.f, holes, [] {});
        CHECK(sla::find_trapped_volumes(slices, heights(), sealed_below, 10.).empty());
    }
}

TEST_CASE("Filled pockets print solid", "[sla_trapped]")
{
    for (size_t to : {80, 100}) {
        std::vector<ExPolygons> slices = block(20, to);
        sla::fill_trapped_volumes(slices, sla::find_trapped_volumes(slices, heights(), true, 0.));
        CHECK(sla::find_trapped_volumes(slices, heights(), true, 0.).empty());
        REQUIRE(slices[50].size() == 1);
        CHECK(slices[50].front().holes.empty());
        CHECK(slices[50].front().area() * SCALING_FACTOR * SCALING_FACTOR == Catch::Approx(400.).epsilon(0.001));
    }
}

TEST_CASE("No drain hole through a wall thicker than the limit", "[sla_trapped]")
{
    const std::vector<ExPolygons>         slices  = block(20, 80);
    const std::vector<sla::TrappedVolume> volumes = sla::find_trapped_volumes(slices, heights(), true, 10.);
    // The walls are 5 mm thick, the floor 1 mm on the build plate.
    CHECK(sla::place_drain_holes(volumes, slices, heights(), true, 1.5f, 4.f).empty());
}

TEST_CASE("Areas resting on nothing are islands", "[sla_trapped]")
{
    std::vector<ExPolygons> slices(10);
    for (size_t i = 0; i < slices.size(); ++i) {
        slices[i] = {ExPolygon(square(0., 0., 5.))};
        if (i >= 5)
            slices[i].emplace_back(square(10., 0., 5.));
    }
    const std::vector<ExPolygons> islands = sla::find_islands(slices);
    for (size_t i = 0; i < islands.size(); ++i)
        CHECK(islands[i].size() == (i >= 5 ? 1u : 0u));
}

TEST_CASE("A hanging part is an island until it joins the rest", "[sla_trapped]")
{
    // A post on the plate, and a hook that starts in mid-air at layer 5 and
    // joins the post through an arm at layer 8.
    std::vector<ExPolygons> slices(12);
    for (size_t i = 0; i < slices.size(); ++i) {
        if (i == 8)
            slices[i] = {ExPolygon(Polygon({Point(0, 0), Point(scaled(15.), 0), Point(scaled(15.), scaled(5.)), Point(0, scaled(5.))}))};
        else if (i >= 5)
            slices[i] = {ExPolygon(square(0., 0., 5.)), ExPolygon(square(10., 0., 5.))};
        else
            slices[i] = {ExPolygon(square(0., 0., 5.))};
    }
    const std::vector<ExPolygons> islands = sla::find_islands(slices);
    for (size_t i = 0; i < islands.size(); ++i)
        CHECK(islands[i].size() == (i >= 5 && i < 8 ? 1u : 0u));
}

TEST_CASE("A model standing on a sliver has no islands", "[sla_trapped]")
{
    // An edge on the plate slices to a strip far thinner than slicing noise.
    std::vector<ExPolygons> slices(10);
    slices[0] = {ExPolygon(Polygon({Point(0, 0), Point(scaled(5.), 0), Point(scaled(5.), scaled(0.005)), Point(0, scaled(0.005))}))};
    for (size_t i = 1; i < slices.size(); ++i)
        slices[i] = {ExPolygon(square(0., 0., 5.))};
    for (const ExPolygons &layer : sla::find_islands(slices))
        CHECK(layer.empty());

    // Layers below the model's first are empty, not mid-air.
    slices.insert(slices.begin(), 2, ExPolygons{});
    for (const ExPolygons &layer : sla::find_islands(slices))
        CHECK(layer.empty());
}

TEST_CASE("A hollowed cube warns, then drains or fills", "[sla_trapped]")
{
    Model model;
    model.add_object("cube", "", TriangleMesh(its_make_cube(20., 20., 20.)))->add_instance();
    model.objects.front()->instances.front()->set_offset(Vec3d(20., 10., 0.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("supports_enable", new ConfigOptionBool(false));
    config.set_key_value("pad_enable", new ConfigOptionBool(false));
    config.set_key_value("hollowing_enable", new ConfigOptionBool(true));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));

    auto sealed_volume = [](const SLAPrintObject &po) {
        double volume = 0.;
        for (const sla::TrappedVolume &v : po.trapped_volumes())
            if (v.sealed)
                volume += v.volume;
        return volume;
    };
    auto total_volume = [](const SLAPrintObject &po) {
        double volume = 0.;
        for (const sla::TrappedVolume &v : po.trapped_volumes())
            volume += v.volume;
        return volume;
    };

    SLAPrint print;
    print.apply(model, config);
    print.process();
    REQUIRE(print.objects().size() == 1);
    const SLAPrintObject &po = *print.objects().front();
    REQUIRE(!po.get_slice_index().empty());
    // The 3 mm walls leave a 14 mm cube inside, its edges rounded.
    const double inside = sealed_volume(po);
    CHECK(inside > 1500.);
    CHECK(inside < 2800.);
    const auto warnings = po.step_state_with_warnings(slaposObjectSlice).warnings;
    CHECK(std::any_of(warnings.begin(), warnings.end(), [](const PrintStateBase::Warning &w) {
        return w.message.find("sealed hollows") != std::string::npos;
    }));
    CHECK(po.drain_holes().empty());
    const double undrilled = its_volume(po.get_mesh_to_print().its);

    config.set_key_value("hollowing_drain_holes", new ConfigOptionBool(true));
    print.apply(model, config);
    print.process();
    const SLAPrintObject &drained = *print.objects().front();
    CHECK_FALSE(drained.drain_holes().empty());
    CHECK(sealed_volume(drained) == 0.);
    CHECK(total_volume(drained) < 0.1 * inside);
    // The holes are drilled into the mesh shown and supported too.
    CHECK(its_volume(drained.get_mesh_to_print().its) < undrilled - 5.);

    // Supports stay on the outside, out of the hollow and the holes.
    config.set_key_value("supports_enable", new ConfigOptionBool(true));
    print.apply(model, config);
    print.process();
    const SLAPrintObject &supported = *print.objects().front();
    const BoundingBoxf3   bb        = supported.transformed_mesh().bounding_box();
    REQUIRE(!supported.get_support_points().empty());
    for (const sla::SupportPoint &sp : supported.get_support_points()) {
        const Vec3d  p    = sp.pos.cast<double>();
        const double edge = std::min((p - bb.min).minCoeff(), (bb.max - p).minCoeff());
        CHECK(edge < 1.);
    }
    config.set_key_value("supports_enable", new ConfigOptionBool(false));

    config.set_key_value("hollowing_drain_holes", new ConfigOptionBool(false));
    config.set_key_value("hollowing_fill_pockets", new ConfigOptionBool(true));
    print.apply(model, config);
    print.process();
    const SLAPrintObject &filled = *print.objects().front();
    CHECK(filled.trapped_volumes().empty());
    CHECK(filled.step_state_with_warnings(slaposObjectSlice).warnings.empty());
}

TEST_CASE("The infill lattice has columns, and beams every spacing", "[sla_trapped]")
{
    const ExPolygons interior = {ExPolygon(square(1., 1., 18.))};
    auto             area     = [](const ExPolygons &polys) {
        double a = 0.;
        for (const ExPolygon &p : polys)
            a += p.area();
        return a * SCALING_FACTOR * SCALING_FACTOR;
    };

    // Between the beams: a 1 mm column at each of the 3 x 3 nodes inside.
    const ExPolygons columns = sla::interior_lattice(interior, 2.5f, 5., 1.);
    CHECK(columns.size() == 9);
    CHECK(area(columns) == Catch::Approx(9.).epsilon(0.001));

    // On a beam layer: 3 beams each way across the interior, grown by the overlap, in one piece.
    const ExPolygons beams = sla::interior_lattice(interior, 10.2f, 5., 1.);
    REQUIRE(beams.size() == 1);
    CHECK(area(beams) == Catch::Approx(6. * 18.1 - 9.).epsilon(0.001));

    CHECK(sla::interior_lattice({}, 5.f, 5., 1.).empty());
}

TEST_CASE("A hollowed cube with infill drains through the lattice", "[sla_trapped]")
{
    Model model;
    model.add_object("cube", "", TriangleMesh(its_make_cube(20., 20., 20.)))->add_instance();
    model.objects.front()->instances.front()->set_offset(Vec3d(20., 10., 0.));

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("supports_enable", new ConfigOptionBool(false));
    config.set_key_value("pad_enable", new ConfigOptionBool(false));
    config.set_key_value("hollowing_enable", new ConfigOptionBool(true));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("display_orientation", new ConfigOptionEnum<SLADisplayOrientation>(sladoLandscape));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));

    auto trapped = [](const SLAPrintObject &po) {
        double volume = 0.;
        for (const sla::TrappedVolume &v : po.trapped_volumes())
            volume += v.volume;
        return volume;
    };
    auto cured = [](const SLAPrintObject &po) {
        double area = 0.;
        for (const SliceRecord &layer : po.get_slice_index())
            for (const ExPolygon &p : layer.get_slice(soModel))
                area += p.area();
        return area * SCALING_FACTOR * SCALING_FACTOR;
    };

    SLAPrint print;
    print.apply(model, config);
    print.process();
    REQUIRE(print.objects().size() == 1);
    const double hollow       = trapped(*print.objects().front());
    const double hollow_cured = cured(*print.objects().front());
    REQUIRE(hollow > 1500.);

    config.set_key_value("hollowing_infill", new ConfigOptionBool(true));
    config.set_key_value("hollowing_infill_spacing", new ConfigOptionFloat(4.));
    config.set_key_value("hollowing_infill_thickness", new ConfigOptionFloat(1.));
    print.apply(model, config);
    print.process();
    const SLAPrintObject &lattice = *print.objects().front();
    // The struts cure inside the hollow and take up some of its volume,
    // which stays one open pocket.
    CHECK(cured(lattice) > hollow_cured + 50.);
    CHECK(trapped(lattice) < hollow);
    CHECK(trapped(lattice) > 0.5 * hollow);
    CHECK(lattice.trapped_volumes().size() == 1);

    // One drain hole empties all of it.
    config.set_key_value("hollowing_drain_holes", new ConfigOptionBool(true));
    print.apply(model, config);
    print.process();
    const SLAPrintObject &drained = *print.objects().front();
    CHECK_FALSE(drained.drain_holes().empty());
    CHECK(trapped(drained) < 0.1 * hollow);

    // Off by default: turning hollowing off leaves no lattice either.
    config.set_key_value("hollowing_enable", new ConfigOptionBool(false));
    print.apply(model, config);
    print.process();
    CHECK(print.objects().front()->trapped_volumes().empty());
}
