#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;

namespace {
// Slices 10 mm cubes, one per x position, as copies of one object or as separate objects.
std::vector<PrintStateBase::Warning> close_part_warnings(const std::vector<double> &xs, bool copies)
{
    Model model;
    ModelObject *object = nullptr;
    for (double x : xs) {
        if (object == nullptr || !copies) {
            object = model.add_object("cube", "", TriangleMesh(its_make_cube(10., 10., 2.)));
            object->config.set_key_value("supports_enable", new ConfigOptionBool(false));
            object->config.set_key_value("pad_enable", new ConfigOptionBool(false));
        }
        object->add_instance()->set_offset(Vec3d(x, 15., 0.));
    }

    DynamicPrintConfig config;
    config.apply(SLAFullPrintConfig::defaults());
    config.set_key_value("printer_technology", new ConfigOptionEnum<PrinterTechnology>(ptSLA));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("initial_layer_height", new ConfigOptionFloat(0.1));
    config.set_key_value("display_width", new ConfigOptionFloat(60.));
    config.set_key_value("display_height", new ConfigOptionFloat(40.));
    config.set_key_value("display_pixels_x", new ConfigOptionInt(240));
    config.set_key_value("display_pixels_y", new ConfigOptionInt(160));
    config.set_key_value("printable_area", new ConfigOptionPoints({Vec2d(0, 0), Vec2d(60, 0), Vec2d(60, 40), Vec2d(0, 40)}));

    SLAPrint print;
    print.apply(model, config);
    print.process();
    std::vector<PrintStateBase::Warning> out;
    for (const PrintStateBase::Warning &w : print.step_state_with_warnings(slapsMergeSlicesAndEval).warnings)
        if (w.message.find("cure together") != std::string::npos)
            out.push_back(w);
    return out;
}
} // namespace

TEST_CASE("Objects closer than the minimum gap get a warning", "[sla_close_parts]")
{
    // Cube edges 0.3 mm apart.
    const std::vector<PrintStateBase::Warning> warnings = close_part_warnings({10., 20.3}, false);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().level == PrintStateBase::WarningLevel::NON_CRITICAL);
    CHECK(warnings.front().message.find("from layer 1 up") != std::string::npos);
}

TEST_CASE("Copies of one object closer than the minimum gap are named by copy", "[sla_close_parts]")
{
    const std::vector<PrintStateBase::Warning> warnings = close_part_warnings({10., 20.2, 40.}, true);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().message.find("cube (copy 1) and cube (copy 2)") != std::string::npos);
}

TEST_CASE("Objects far enough apart get no warning", "[sla_close_parts]")
{
    CHECK(close_part_warnings({10., 21.}, false).empty());
    CHECK(close_part_warnings({10.}, false).empty());
}
