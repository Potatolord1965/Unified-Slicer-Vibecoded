#include "ExposureTest.hpp"

#include <cstddef>

#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r { namespace sla {

namespace {

// Adds the mesh moved by (x, y, z).
void add_moved(indexed_triangle_set &out, indexed_triangle_set its, double x, double y, double z)
{
    const Vec3f offset{float(x), float(y), float(z)};
    for (Vec3f &v : its.vertices)
        v += offset;
    its_merge(out, its);
}

// Adds a box with its lower corner at (x, y, z).
void add_box(indexed_triangle_set &out, double x, double y, double z, double sx, double sy, double sz)
{
    add_moved(out, its_make_cube(sx, sy, sz), x, y, z);
}

} // namespace

indexed_triangle_set ExposureTest::mesh()
{
    // The features sink into the base, so that no face of theirs lies in the base's top face.
    constexpr double sink    = 0.5;
    constexpr double z0      = base_height - sink;
    constexpr double height  = feature_height + sink;
    constexpr double pitch   = 6.;   // between feature columns
    constexpr double x_first = 5.;   // centre of the first column
    constexpr double block_w = 2.2;  // each block of a gap pair
    constexpr double block_y = 4.;
    constexpr double block_h = 3. + sink;

    indexed_triangle_set out;
    add_box(out, 0., 0., 0., base_x, base_y, base_height);

    for (size_t i = 0; i < pin_diameters.size(); ++i) {
        // A fine facet angle, so the thinnest pins stay round at printer resolution.
        add_moved(out, its_make_cylinder(pin_diameters[i] / 2., height, 2. * PI / 64.), x_first + pitch * double(i), 4., z0);
    }
    for (size_t i = 0; i < wall_widths.size(); ++i)
        add_box(out, x_first + pitch * double(i) - wall_widths[i] / 2., 7.5, z0, wall_widths[i], 5., height);
    for (size_t i = 0; i < gap_widths.size(); ++i) {
        const double centre = x_first + pitch * double(i);
        add_box(out, centre - gap_widths[i] / 2. - block_w, 16., z0, block_w, block_y, block_h);
        add_box(out, centre + gap_widths[i] / 2., 16., z0, block_w, block_y, block_h);
    }
    return out;
}

}} // namespace Slic3r::sla
