#include "ExposureTest.hpp"

#include <cstddef>
#include <string>

#include "libslic3r/LocalesUtils.hpp"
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

// Seven-segment digits, bit 0 to 6 for segments a (top) to g (middle), clockwise from the top.
constexpr unsigned char digit_segments[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

constexpr double glyph_w   = 1.2;  // a digit's width
constexpr double glyph_h   = 2.2;  // and height
constexpr double stroke    = 0.35; // thick enough to print at any exposure worth testing
constexpr double spacing   = 0.35; // between glyphs
constexpr double dot_w     = stroke;

// The text without its leading zero, as resin slicers label sizes: 0.15 becomes ".15".
// The labels are printed on the plate, so they always use a decimal point, whatever the user's locale.
std::string size_label(double mm)
{
    const std::string s = float_to_string_decimal_point(mm);
    return s.rfind("0.", 0) == 0 ? s.substr(1) : s;
}

double label_width(const std::string &text)
{
    double w = 0.;
    for (char c : text)
        w += (c == '.' ? dot_w : glyph_w) + spacing;
    return text.empty() ? 0. : w - spacing;
}

// Adds the text, centred on x, its bottom at y, raised from z to z + h.
void add_label(indexed_triangle_set &out, const std::string &text, double x_centre, double y, double z, double h)
{
    double x = x_centre - label_width(text) / 2.;
    for (char c : text) {
        if (c == '.') {
            add_box(out, x, y, z, dot_w, stroke, h);
            x += dot_w + spacing;
            continue;
        }
        if (c < '0' || c > '9')
            continue;
        const unsigned char seg  = digit_segments[c - '0'];
        const double        mid  = y + (glyph_h - stroke) / 2.;
        const double        half = (glyph_h + stroke) / 2.; // a vertical segment's length, overlapping its ends
        if (seg & 0x01) add_box(out, x, y + glyph_h - stroke, z, glyph_w, stroke, h);  // a
        if (seg & 0x02) add_box(out, x + glyph_w - stroke, mid, z, stroke, half, h);   // b
        if (seg & 0x04) add_box(out, x + glyph_w - stroke, y, z, stroke, half, h);     // c
        if (seg & 0x08) add_box(out, x, y, z, glyph_w, stroke, h);                     // d
        if (seg & 0x10) add_box(out, x, y, z, stroke, half, h);                        // e
        if (seg & 0x20) add_box(out, x, mid, z, stroke, half, h);                      // f
        if (seg & 0x40) add_box(out, x, mid, z, glyph_w, stroke, h);                   // g
        x += glyph_w + spacing;
    }
}

} // namespace

std::string ExposureTest::exposure_label(double exposure_s)
{
    std::string s = float_to_string_decimal_point(exposure_s, 2);
    s.erase(s.find_last_not_of('0') + 1);
    if (!s.empty() && s.back() == '.')
        s.pop_back();
    return s;
}

indexed_triangle_set ExposureTest::mesh(double exposure_s)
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

    // Each feature's size in front of it, raised from the base like the features.
    constexpr double label_z = base_height - sink;
    constexpr double label_h = label_height + sink;
    for (size_t i = 0; i < pin_diameters.size(); ++i)
        add_label(out, size_label(pin_diameters[i]), x_first + pitch * double(i), 0.6, label_z, label_h);
    for (size_t i = 0; i < wall_widths.size(); ++i)
        add_label(out, size_label(wall_widths[i]), x_first + pitch * double(i), 4.95, label_z, label_h);
    for (size_t i = 0; i < gap_widths.size(); ++i)
        add_label(out, size_label(gap_widths[i]), x_first + pitch * double(i), 13.3, label_z, label_h);
    // The plate's exposure time, centred behind the gap row.
    if (exposure_s > 0.)
        add_label(out, exposure_label(exposure_s), base_x / 2., 21.2, label_z, label_h);
    return out;
}

}} // namespace Slic3r::sla
