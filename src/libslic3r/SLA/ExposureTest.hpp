#pragma once

#include <array>
#include <string>

#include "libslic3r/TriangleMesh.hpp"

namespace Slic3r { namespace sla {

// A resin exposure test: a plate with three rows of features, smallest on the left, each labelled with its
// size in millimetres (".3" is 0.3 mm). Pins and thin walls go missing when the exposure is too short; the
// narrow gaps between block pairs close up when it is too long. The right exposure keeps the thinnest pins
// and walls and the narrowest gaps open. A plate printed at its own exposure time, one of several in a test,
// carries that time in seconds along its back edge.
struct ExposureTest
{
    static constexpr std::array<double, 6> pin_diameters   = { 0.3, 0.4, 0.5, 0.6, 0.8, 1.0 };
    static constexpr std::array<double, 6> wall_widths     = { 0.2, 0.3, 0.4, 0.5, 0.6, 0.8 };
    static constexpr std::array<double, 6> gap_widths      = { 0.1, 0.15, 0.2, 0.3, 0.4, 0.5 };
    static constexpr double                base_x          = 40.;
    static constexpr double                base_y          = 24.;
    static constexpr double                base_height     = 1.5;
    static constexpr double                feature_height  = 4.; // above the base
    static constexpr double                label_height    = 0.4; // raised above the base

    // The test as one mesh, its base on z = 0 and its corner at the origin, labelled with the exposure time
    // in seconds unless it is 0.
    static indexed_triangle_set mesh(double exposure_s = 0.);

    // The exposure time as the plate shows it: at most two decimals, without trailing zeros ("2.25", "3").
    static std::string exposure_label(double exposure_s);
};

}} // namespace Slic3r::sla
