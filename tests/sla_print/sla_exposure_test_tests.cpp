#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/SLA/ExposureTest.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"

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
