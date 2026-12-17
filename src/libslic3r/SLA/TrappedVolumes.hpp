#pragma once

#include <cstddef>
#include <vector>

#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/SLA/Hollowing.hpp"

// Finds the places where a resin print traps liquid resin, and where it
// prints in mid-air. All functions take the model's slices from the build
// plate up (index 0 is the first layer) and the Z of each slice, in the
// coordinates of the sliced mesh.

namespace Slic3r::sla {

// A pocket of liquid resin that the print closes off from the vat while it
// is printed. While its open end faces the screen it pulls on the print at
// every lift (a suction cup). A sealed one also keeps the resin inside after
// printing.
struct TrappedVolume
{
    bool   sealed = false;
    double volume = 0.;      // mm^3
    size_t first_layer = 0;  // its layer closest to the build plate
    std::vector<ExPolygons> layers; // its area on each layer from first_layer up
};

// sealed_below: the first layer rests on the build plate or the pad, which
// closes any hole in it. Volumes smaller than min_volume (mm^3) are left out.
std::vector<TrappedVolume> find_trapped_volumes(const std::vector<ExPolygons> &slices,
                                                const std::vector<float>      &heights,
                                                bool                           sealed_below,
                                                double                         min_volume);

// Adds the volumes to the slices, so that they print solid.
void fill_trapped_volumes(std::vector<ExPolygons> &slices, const std::vector<TrappedVolume> &volumes);

// The areas of each layer that are not connected, through the layers below, to the
// first layer: each part that starts in mid-air, up to the layer where it joins the rest.
std::vector<ExPolygons> find_islands(const std::vector<ExPolygons> &slices);

// One drain hole of the given radius for each volume, at its lowest point:
// straight down when the model is open below, otherwise sideways through
// the thinnest wall just above its floor. A volume whose walls there are all thicker than
// max_wall gets no hole. The holes go from outside the model into the
// volume, in the form cut_drainholes() takes.
DrainHoles place_drain_holes(const std::vector<TrappedVolume> &volumes,
                             const std::vector<ExPolygons>    &slices,
                             const std::vector<float>         &heights,
                             bool                              sealed_below,
                             float                             radius,
                             float                             max_wall);

} // namespace Slic3r::sla
