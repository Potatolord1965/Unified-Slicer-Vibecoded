#include "TrappedVolumes.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/SLA/Concurrency.hpp"
#include "libslic3r/SLA/Hollowing.hpp"

namespace Slic3r::sla {

namespace {

// Two slices of one wall differ by slivers; anything narrower than twice
// this is noise, not a gap resin can flow through.
const float NoiseWidth = scaled<float>(0.02);

double thickness(const std::vector<float> &heights, size_t i)
{
    if (heights.size() < 2)
        return 0.;
    return i == 0 ? heights[1] - heights[0] : heights[i] - heights[i - 1];
}

double layer_bottom(const std::vector<float> &heights, size_t i) { return heights[i] - 0.5 * thickness(heights, i); }
double layer_top(const std::vector<float> &heights, size_t i) { return heights[i] + 0.5 * thickness(heights, i); }

bool shares_area(const ExPolygon &a, const ExPolygon &b)
{
    return get_extents(a).overlap(get_extents(b)) && !opening_ex(intersection_ex(a, b), NoiseWidth).empty();
}

// Whether a holds any of the pieces, which were cut from a set of disjoint
// areas a belongs to.
bool holds_any(const ExPolygon &a, const ExPolygons &pieces)
{
    const BoundingBox bb = get_extents(a);
    return std::any_of(pieces.begin(), pieces.end(), [&](const ExPolygon &piece) {
        return bb.overlap(get_extents(piece)) && !intersection_ex(a, piece).empty();
    });
}

Polygons with(const ExPolygons &a, const ExPolygons &b)
{
    Polygons out = to_polygons(a);
    append(out, to_polygons(b));
    return out;
}

// A point well inside the largest of the areas, at least r from its edge
// where the area allows.
std::optional<Point> inner_point(const ExPolygons &areas, coord_t r)
{
    auto by_area = [](const ExPolygon &a, const ExPolygon &b) { return a.area() < b.area(); };
    if (areas.empty())
        return std::nullopt;
    const ExPolygon &largest = *std::max_element(areas.begin(), areas.end(), by_area);
    for (double f : {1., 0.5, 0.25}) {
        const ExPolygons shrunk = offset_ex(largest, -float(r * f));
        if (shrunk.empty())
            continue;
        const ExPolygon &inner = *std::max_element(shrunk.begin(), shrunk.end(), by_area);
        const Point      c     = inner.contour.centroid();
        return inner.contains(c) ? c : inner.contour.points.front();
    }
    const Point c = largest.contour.centroid();
    return largest.contains(c) ? c : largest.contour.points.front();
}

Polygon make_circle(const Point &c, coord_t r)
{
    constexpr int N = 32;
    Polygon circle;
    circle.points.reserve(N);
    for (int i = 0; i < N; ++i) {
        const double a = 2. * PI * i / N;
        circle.points.emplace_back(c.x() + coord_t(r * std::cos(a)), c.y() + coord_t(r * std::sin(a)));
    }
    return circle;
}

Point step(const Point &p, const Vec2d &dir, double dist)
{
    return Point(p.x() + coord_t(dir.x() * dist), p.y() + coord_t(dir.y() * dist));
}

// Straight down from the volume's lowest layer to where the hole runs free.
std::optional<DrainHole> hole_down(const TrappedVolume &v, const std::vector<ExPolygons> &slices,
                                   const std::vector<float> &heights, bool sealed_below, float radius, float max_wall)
{
    const size_t i0 = v.first_layer;
    const std::optional<Point> p = inner_point(v.layers.front(), scaled<coord_t>(radius));
    if (i0 == 0 || !p)
        return std::nullopt;

    const Polygon circle = make_circle(*p, scaled<coord_t>(radius));
    const double  z_in   = layer_bottom(heights, i0);
    std::optional<double> z_out;
    for (size_t k = i0; k-- > 0;) {
        if (opening_ex(intersection_ex(slices[k], Polygons{circle}), NoiseWidth).empty()) {
            z_out = layer_top(heights, k);
            break;
        }
        if (z_in - layer_bottom(heights, k) > max_wall)
            break;
        if (k == 0 && !sealed_below)
            z_out = layer_bottom(heights, 0);
    }
    if (!z_out)
        return std::nullopt;

    const Vec2d c = unscaled(*p);
    return DrainHole(Vec3f(float(c.x()), float(c.y()), float(*z_out - 1.)), Vec3f::UnitZ(), radius,
                     float(z_in - *z_out + 2.));
}

// Sideways through the thinnest wall just above the volume's floor.
std::optional<DrainHole> hole_sideways(const TrappedVolume &v, const std::vector<ExPolygons> &slices,
                                       const std::vector<float> &heights, float radius, float max_wall)
{
    const size_t i0      = v.first_layer;
    const size_t last    = i0 + v.layers.size() - 1;
    const double z_floor = layer_bottom(heights, i0);
    // Low, so that the hole opens the volume's lowest layers too.
    const double zc      = std::min(z_floor + 0.5 * radius, 0.5 * (z_floor + layer_top(heights, last)));
    size_t       ic      = i0;
    while (ic < last && layer_top(heights, ic) < zc)
        ++ic;

    const std::optional<Point> p = inner_point(v.layers[ic - i0], scaled<coord_t>(radius));
    if (!p)
        return std::nullopt;

    const ExPolygons &layer = slices[ic];
    const double      reach = get_extents(layer).size().cast<double>().norm() + scaled(1.);
    double            best_wall = std::numeric_limits<double>::max();
    std::optional<DrainHole> best;
    constexpr int     Directions = 16;
    for (int a = 0; a < Directions; ++a) {
        const Vec2d dir(std::cos(2. * PI * a / Directions), std::sin(2. * PI * a / Directions));
        Polyline    ray(*p, step(*p, dir, reach));
        double      entry = std::numeric_limits<double>::max(), exit = 0.;
        for (const Polyline &piece : intersection_pl(Polylines{ray}, layer)) {
            double t0 = (piece.first_point() - *p).cast<double>().dot(dir);
            double t1 = (piece.last_point() - *p).cast<double>().dot(dir);
            if (t0 > t1)
                std::swap(t0, t1);
            if (t0 < entry) {
                entry = t0;
                exit  = t1;
            }
        }
        if (entry == std::numeric_limits<double>::max())
            continue;
        const double wall = unscaled(exit - entry);
        if (wall > max_wall || wall >= best_wall)
            continue;
        // The wall must open to the vat, not into another closed space.
        const Point beyond = step(*p, dir, exit + scaled(0.1));
        if (std::any_of(layer.begin(), layer.end(), [&](const ExPolygon &ex) { return ex.contour.contains(beyond); }))
            continue;
        best_wall = wall;
        const Vec2d out = unscaled(*p) + dir * (unscaled(exit) + 1.);
        // From 1 mm outside to 2 mm inside, where the volume may lie further in on lower layers.
        best = DrainHole(Vec3f(float(out.x()), float(out.y()), float(zc)), Vec3f(float(-dir.x()), float(-dir.y()), 0.f), radius,
                         float(wall + 3.));
    }
    return best;
}

} // namespace

std::vector<TrappedVolume> find_trapped_volumes(const std::vector<ExPolygons> &slices,
                                                const std::vector<float>      &heights,
                                                bool                           sealed_below,
                                                double                         min_volume)
{
    const size_t n = slices.size();
    if (n == 0 || heights.size() != n)
        return {};

    // The empty space inside each layer's outlines.
    std::vector<ExPolygons> pockets(n);
    ccr::for_each(size_t(0), n, [&slices, &pockets](size_t i) {
        Polygons holes;
        for (const ExPolygon &ex : slices[i])
            for (Polygon hole : ex.holes) {
                hole.make_counter_clockwise();
                holes.emplace_back(std::move(hole));
            }
        if (!holes.empty())
            pockets[i] = opening_ex(diff_ex(holes, slices[i]), NoiseWidth);
    });

    // A pocket is trapped while nothing below lets resin in: the layer
    // below is solid or trapped all across it.
    std::vector<ExPolygons> trapped(n);
    for (size_t i = 0; i < n; ++i) {
        if (pockets[i].empty())
            continue;
        if (i == 0) {
            if (sealed_below)
                trapped[0] = std::move(pockets[0]);
            continue;
        }
        const ExPolygons vented = opening_ex(diff_ex(pockets[i], with(slices[i - 1], trapped[i - 1])), NoiseWidth);
        for (ExPolygon &pocket : pockets[i])
            if (!holds_any(pocket, vented))
                trapped[i].emplace_back(std::move(pocket));
    }

    // Join the trapped pockets that share area with the one below into volumes.
    struct Piece { size_t layer; size_t idx; };
    std::vector<Piece>               pieces;
    std::vector<std::vector<size_t>> ids(n);
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j < trapped[i].size(); ++j) {
            ids[i].push_back(pieces.size());
            pieces.push_back({i, j});
        }
    if (pieces.empty())
        return {};

    std::vector<size_t> parent(pieces.size());
    std::iota(parent.begin(), parent.end(), size_t(0));
    auto root = [&parent](size_t a) {
        while (parent[a] != a)
            a = parent[a] = parent[parent[a]];
        return a;
    };
    // The pairs that share area are found for each layer in parallel, then joined in the same order as one pass would.
    std::vector<std::vector<std::pair<size_t, size_t>>> links(n);
    ccr::for_each(size_t(1), n, [&](size_t i) {
        for (size_t a : ids[i])
            for (size_t b : ids[i - 1])
                if (shares_area(trapped[i][pieces[a].idx], trapped[i - 1][pieces[b].idx]))
                    links[i].emplace_back(a, b);
    });
    for (const std::vector<std::pair<size_t, size_t>> &layer : links)
        for (const auto &[a, b] : layer)
            parent[root(a)] = root(b);

    // A volume is open when resin can leave it upwards, through the layer
    // above or past the model's top. Bytes, not std::vector<bool>, as the layers set their pieces in parallel.
    std::vector<uint8_t> open(pieces.size(), 0);
    ccr::for_each(size_t(0), n, [&](size_t i) {
        if (trapped[i].empty())
            return;
        if (i + 1 == n) {
            for (size_t a : ids[i])
                open[a] = 1;
            return;
        }
        const ExPolygons free_above = opening_ex(diff_ex(trapped[i], with(slices[i + 1], trapped[i + 1])), NoiseWidth);
        for (size_t a : ids[i])
            open[a] = holds_any(trapped[i][pieces[a].idx], free_above);
    });

    std::map<size_t, TrappedVolume> by_root;
    std::map<size_t, size_t>        last_layer;
    for (size_t a = 0; a < pieces.size(); ++a) {
        const size_t   r     = root(a);
        const size_t   layer = pieces[a].layer;
        auto [it, added]     = by_root.try_emplace(r);
        TrappedVolume &v     = it->second;
        if (added) {
            v.sealed      = true;
            v.first_layer = layer;
            last_layer[r] = layer;
        }
        v.first_layer = std::min(v.first_layer, layer);
        last_layer[r] = std::max(last_layer[r], layer);
        v.sealed      = v.sealed && !open[a];
    }
    for (size_t a = 0; a < pieces.size(); ++a) {
        const size_t   r = root(a);
        TrappedVolume &v = by_root[r];
        v.layers.resize(last_layer[r] - v.first_layer + 1);
        const ExPolygon &area = trapped[pieces[a].layer][pieces[a].idx];
        v.volume += area.area() * SCALING_FACTOR * SCALING_FACTOR * thickness(heights, pieces[a].layer);
        v.layers[pieces[a].layer - v.first_layer].push_back(area);
    }

    std::vector<TrappedVolume> out;
    for (auto &[r, v] : by_root)
        if (v.volume >= min_volume)
            out.emplace_back(std::move(v));
    std::sort(out.begin(), out.end(), [](const TrappedVolume &a, const TrappedVolume &b) { return a.first_layer < b.first_layer; });
    return out;
}

void fill_trapped_volumes(std::vector<ExPolygons> &slices, const std::vector<TrappedVolume> &volumes)
{
    for (const TrappedVolume &v : volumes)
        for (size_t i = 0; i < v.layers.size() && v.first_layer + i < slices.size(); ++i)
            if (!v.layers[i].empty()) {
                // The volumes were found with noise taken off their edges.
                // Grown back, they close the gap; around them is solid anyway.
                ExPolygons &layer = slices[v.first_layer + i];
                layer             = union_ex(layer, offset_ex(v.layers[i], 2.f * NoiseWidth));
            }
}

std::vector<ExPolygons> find_islands(const std::vector<ExPolygons> &slices)
{
    std::vector<ExPolygons> islands(slices.size());
    // The first layer with any area rests on the build plate, however little of it
    // there is: a model standing on an edge starts with a sliver.
    size_t first = 0;
    while (first < slices.size() && slices[first].empty())
        ++first;
    if (first + 1 >= slices.size())
        return islands;
    // An area is held when it touches a held area below at all; the noise filter of
    // shares_area() would cut a sliver loose and call everything above it an island.
    // An area that is not held stays an island up to the layer where it joins the rest,
    // so that the preview shows the whole unsupported part, not only its lowest layer.
    ExPolygons held = slices[first];
    for (size_t i = first + 1; i < slices.size(); ++i) {
        ExPolygons held_here;
        for (const ExPolygon &ex : slices[i]) {
            const BoundingBox bb      = get_extents(ex);
            const bool        touches = std::any_of(held.begin(), held.end(), [&](const ExPolygon &below) {
                return bb.overlap(get_extents(below)) && !intersection_ex(ex, below).empty();
            });
            (touches ? held_here : islands[i]).push_back(ex);
        }
        held = std::move(held_here);
    }
    return islands;
}

DrainHoles place_drain_holes(const std::vector<TrappedVolume> &volumes,
                             const std::vector<ExPolygons>    &slices,
                             const std::vector<float>         &heights,
                             bool                              sealed_below,
                             float                             radius,
                             float                             max_wall)
{
    DrainHoles holes;
    if (slices.empty() || heights.size() != slices.size() || radius <= 0.f)
        return holes;
    for (const TrappedVolume &v : volumes) {
        if (v.layers.empty() || v.first_layer + v.layers.size() > slices.size())
            continue;
        std::optional<DrainHole> hole = hole_down(v, slices, heights, sealed_below, radius, max_wall);
        if (!hole)
            hole = hole_sideways(v, slices, heights, radius, max_wall);
        if (hole)
            holes.push_back(*hole);
    }
    return holes;
}

} // namespace Slic3r::sla
