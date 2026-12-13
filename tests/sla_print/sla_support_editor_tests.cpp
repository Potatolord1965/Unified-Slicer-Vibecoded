#include <catch2/catch_test_macros.hpp>

#include <cstddef>

#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/SupportPoint.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {

DynamicPrintConfig resin_config()
{
    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.05));
    config.set_key_value("display_width", new ConfigOptionFloat(120.));
    config.set_key_value("display_height", new ConfigOptionFloat(68.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(480));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(272));
    config.set_key_value("printable_area", new ConfigOptionPoints({ Vec2d(0, 0), Vec2d(120, 0), Vec2d(120, 68), Vec2d(0, 68) }));
    return config;
}

// SLAPrint::is_step_done() takes object steps; the print's own steps are on its base.
bool rasterized(const SLAPrint &print)
{
    return static_cast<const PrintBaseWithState<SLAPrintStep, slapsCount> &>(print).is_step_done(slapsRasterize);
}

} // namespace

TEST_CASE("A resin support preview stops after the supports and the next slice continues", "[SLASupportEditor]")
{
    Model model;
    model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 5.)))->add_instance();
    model.objects.front()->instances.front()->set_offset(Vec3d(40., 30., 0.));
    const DynamicPrintConfig config = resin_config();

    SLAPrint print;
    print.apply(model, config);
    PrintBase::TaskParams preview;
    preview.to_object_step = int(slaposPad);
    print.set_task(preview);
    print.process();
    print.finalize();
    REQUIRE(print.support_preview_run());
    const SLAPrintObject &object = *print.objects().front();
    REQUIRE(object.is_step_done(slaposSupportTree));
    REQUIRE(object.is_step_done(slaposPad));
    REQUIRE_FALSE(rasterized(print));
    const size_t points = object.get_support_points().size();
    REQUIRE(points > 1);

    // The request is used up: the next run rasterizes, from the supports already there.
    print.process();
    CHECK_FALSE(print.support_preview_run());
    CHECK(rasterized(print));
    CHECK(object.get_support_points().size() == points);
}

TEST_CASE("Edited resin support tips replace the generated ones", "[SLASupportEditor]")
{
    Model model;
    ModelObject *cube = model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 5.)));
    cube->add_instance();
    cube->instances.front()->set_offset(Vec3d(40., 30., 0.));
    const DynamicPrintConfig config = resin_config();

    SLAPrint print;
    print.apply(model, config);
    print.process();
    const SLAPrintObject *object = print.objects().front();
    const size_t generated = object->get_support_points().size();
    REQUIRE(generated > 1);

    // As the support editor does: the generated tips, in object coordinates, minus one.
    const auto to_object = object->trafo().inverse().cast<float>();
    cube->sla_support_points = object->get_support_points();
    for (sla::SupportPoint &point : cube->sla_support_points)
        point.pos = to_object * point.pos;
    cube->sla_support_points.pop_back();
    cube->sla_points_status = sla::PointsStatus::UserModified;
    print.apply(model, config);
    object = print.objects().front();
    REQUIRE_FALSE(object->is_step_done(slaposSupportTree));
    print.process();
    CHECK(object->get_support_points().size() == generated - 1);

    // Back to generated tips.
    cube->sla_support_points.clear();
    cube->sla_points_status = sla::PointsStatus::NoPoints;
    print.apply(model, config);
    print.process();
    CHECK(print.objects().front()->get_support_points().size() == generated);
}
