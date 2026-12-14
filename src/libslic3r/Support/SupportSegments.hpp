#pragma once

// The support editor's view of generated support: each object's support split into segments (a tree branch
// between two forks, a column of normal support), and the segments the person removed. See
// docs/HLSD/support-preview.md.

#include "../BoundingBox.hpp"
#include "../ExPolygon.hpp"
#include "../Point.hpp"
#include "../libslic3r.h"

#include <cstddef>
#include <functional>
#include <utility>
#include <string>
#include <vector>

namespace Slic3r {

class PrintObject;
class SupportLayer;

// The connected pieces (islands) of each support layer above the raft, linked to the islands they overlap on
// the layers below and above. In the object's print coordinates, at the print Z the layers are printed at.
struct SupportIslandGraph
{
    struct Island
    {
        size_t              layer { 0 };
        ExPolygon           area;
        BoundingBox         bbox;
        std::vector<size_t> down;
        std::vector<size_t> up;
        size_t              segment { 0 };
    };

    std::vector<const SupportLayer *> layers;
    std::vector<double>               print_z;
    std::vector<double>               height;
    std::vector<Island>               islands;
    // Islands of layer l are [layer_begin[l], layer_begin[l + 1]).
    std::vector<size_t>               layer_begin;
    // Chains of islands, bottom to top, that neither fork nor join: a tree branch between two forks, or a column.
    std::vector<std::vector<size_t>>  segments;

    static SupportIslandGraph build(const PrintObject &object);

    // The islands removed when the person removes the segments starting at `seeds` (island indices): those
    // segments and every island above that rests only on removed islands. Removing a trunk removes its tree.
    std::vector<bool> removed_by(const std::vector<size_t> &seeds) const;

    // The island of the layer printed nearest to `print_z` (within one layer) that contains `pt`, or else the
    // one nearest to it within `max_distance`; -1 if none.
    int find(double print_z, const Point &pt, coord_t max_distance) const;

    // Where a removed segment is remembered: the bottom of segment `segment`, as print Z and a point inside it.
    std::pair<double, Point> seed_of(size_t segment) const;
};

// One removed segment, recorded by the bottom of the segment. Recorded per object orientation and scale (the
// object's trafo without its position): a seed taken under another trafo describes other geometry.
struct SupportRemovalSeed
{
    double print_z { 0. };
    Vec2d  pos { Vec2d::Zero() };
};

// The value of the object option "support_removed_segments": groups of seeds, each with the trafo they were
// recorded under. Unreadable parts are skipped.
std::string                     support_removals_append(const std::string &value, const Transform3d &trafo, const SupportRemovalSeed &seed);
std::vector<SupportRemovalSeed> support_removals_for(const std::string &value, const Transform3d &trafo);
// `value` without the seeds of `trafo` that `drop` selects.
std::string support_removals_filter(const std::string &value, const Transform3d &trafo,
                                    const std::function<bool(const SupportRemovalSeed &)> &drop);

// Cuts the removed segments out of the object's generated support: their extrusions and areas. Nothing else
// is regenerated, so the rest of the support is exactly as generated. Returns the number of islands removed.
size_t apply_support_removals(PrintObject &object);

} // namespace Slic3r
