#include "SupportSegments.hpp"

#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../ExtrusionEntity.hpp"
#include "../ExtrusionEntityCollection.hpp"
#include "../Layer.hpp"
#include "../LocalesUtils.hpp"
#include "../Point.hpp"
#include "../Print.hpp"
#include "../PrintConfig.hpp"
#include "../Slicing.hpp"
#include "../libslic3r.h"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// The area a support layer covers. The generators fill support_islands for most support types; where a layer
// has none, it is the area its extrusions cover.
ExPolygons layer_islands(const SupportLayer &layer)
{
    if (!layer.support_islands.empty())
        return layer.support_islands;
    return union_ex(layer.support_fills.polygons_covered_by_width(float(SCALED_EPSILON)));
}

} // namespace

SupportIslandGraph SupportIslandGraph::build(const PrintObject &object)
{
    SupportIslandGraph graph;
    // The raft lies under all of the object's support and would join it into one piece.
    const size_t raft_layers = object.slicing_parameters().raft_layers();
    size_t       idx         = 0;
    for (const SupportLayer *layer : object.support_layers()) {
        if (idx++ < raft_layers)
            continue;
        graph.layer_begin.push_back(graph.islands.size());
        for (ExPolygon &area : layer_islands(*layer)) {
            Island island;
            island.layer = graph.layers.size();
            island.bbox  = get_extents(area);
            island.area  = std::move(area);
            graph.islands.emplace_back(std::move(island));
        }
        graph.layers.push_back(layer);
        graph.print_z.push_back(layer->print_z);
        graph.height.push_back(layer->height);
    }
    graph.layer_begin.push_back(graph.islands.size());

    // Islands of consecutive layers that overlap are linked.
    for (size_t l = 1; l < graph.layers.size(); ++l)
        for (size_t i = graph.layer_begin[l]; i < graph.layer_begin[l + 1]; ++i)
            for (size_t j = graph.layer_begin[l - 1]; j < graph.layer_begin[l]; ++j) {
                Island &upper = graph.islands[i];
                Island &lower = graph.islands[j];
                if (upper.bbox.overlap(lower.bbox) && !intersection(upper.area, lower.area).empty()) {
                    upper.down.push_back(j);
                    lower.up.push_back(i);
                }
            }

    // An island continues the segment below it when it rests on that island alone and is its only island above.
    for (size_t i = 0; i < graph.islands.size(); ++i) {
        Island &island = graph.islands[i];
        if (island.down.size() == 1 && graph.islands[island.down.front()].up.size() == 1) {
            island.segment = graph.islands[island.down.front()].segment;
        } else {
            island.segment = graph.segments.size();
            graph.segments.emplace_back();
        }
        graph.segments[island.segment].push_back(i);
    }
    return graph;
}

std::vector<bool> SupportIslandGraph::removed_by(const std::vector<size_t> &seeds) const
{
    std::vector<bool> removed(islands.size(), false);
    for (size_t seed : seeds)
        if (seed < islands.size())
            removed[seed] = true;
    // Islands are ordered by layer, so everything below an island is decided before it.
    for (size_t i = 0; i < islands.size(); ++i) {
        const Island &island = islands[i];
        if (!removed[i] && !island.down.empty())
            removed[i] = std::all_of(island.down.begin(), island.down.end(), [&removed](size_t d) { return bool(removed[d]); });
    }
    return removed;
}

int SupportIslandGraph::find(double z, const Point &pt, coord_t max_distance) const
{
    if (layers.empty())
        return -1;
    size_t best_layer = 0;
    for (size_t l = 1; l < layers.size(); ++l)
        if (std::abs(print_z[l] - z) < std::abs(print_z[best_layer] - z))
            best_layer = l;
    if (std::abs(print_z[best_layer] - z) > std::max(height[best_layer], 0.05) + EPSILON)
        return -1;
    int    best   = -1;
    double best_d = double(max_distance);
    for (size_t i = layer_begin[best_layer]; i < layer_begin[best_layer + 1]; ++i) {
        const Island &island = islands[i];
        if (island.bbox.contains(pt) && island.area.contains(pt))
            return int(i);
        const double d = island.area.contour.distance_to(pt);
        if (d <= best_d) {
            best_d = d;
            best   = int(i);
        }
    }
    return best;
}

std::pair<double, Point> SupportIslandGraph::seed_of(size_t segment) const
{
    const Island &bottom = islands[segments[segment].front()];
    Point         pt     = bottom.bbox.center();
    if (!bottom.area.contains(pt))
        pt = bottom.area.contour.points.front();
    return { print_z[bottom.layer], pt };
}

// ---- the option value -------------------------------------------------------------------------------------
// Groups separated by '|'. A group is "m=" and the nine entries of the trafo's linear part, then one
// ";z,x,y" per seed, in mm.

namespace {

struct RemovalGroup
{
    double                          m[9] {};
    std::vector<SupportRemovalSeed> seeds;
};

void linear_of(const Transform3d &trafo, double (&m)[9])
{
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m[3 * r + c] = trafo.linear()(r, c);
}

bool same_linear(const double (&a)[9], const double (&b)[9])
{
    for (int i = 0; i < 9; ++i)
        if (std::abs(a[i] - b[i]) > 1e-4)
            return false;
    return true;
}

// The value is stored in projects and read on other threads and machines, so numbers always use '.'
// (',' also separates them): sscanf and snprintf follow the C locale, which the GUI sets to the user's.
std::vector<RemovalGroup> parse(const std::string &value)
{
    CNumericLocalesSetter     locales_setter;
    std::vector<RemovalGroup> groups;
    std::stringstream         groups_in(value);
    std::string               group_text;
    while (std::getline(groups_in, group_text, '|')) {
        std::stringstream parts(group_text);
        std::string       part;
        if (!std::getline(parts, part, ';'))
            continue;
        RemovalGroup group;
        if (std::sscanf(part.c_str(), "m=%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf,%lf", &group.m[0], &group.m[1], &group.m[2], &group.m[3],
                        &group.m[4], &group.m[5], &group.m[6], &group.m[7], &group.m[8]) != 9)
            continue;
        while (std::getline(parts, part, ';')) {
            SupportRemovalSeed seed;
            if (std::sscanf(part.c_str(), "%lf,%lf,%lf", &seed.print_z, &seed.pos.x(), &seed.pos.y()) == 3)
                group.seeds.push_back(seed);
        }
        if (!group.seeds.empty())
            groups.emplace_back(std::move(group));
    }
    return groups;
}

std::string format(const std::vector<RemovalGroup> &groups)
{
    CNumericLocalesSetter locales_setter;
    std::string           out;
    char        buf[256];
    for (const RemovalGroup &group : groups) {
        if (group.seeds.empty())
            continue;
        if (!out.empty())
            out += '|';
        std::snprintf(buf, sizeof(buf), "m=%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g", group.m[0], group.m[1], group.m[2], group.m[3],
                      group.m[4], group.m[5], group.m[6], group.m[7], group.m[8]);
        out += buf;
        for (const SupportRemovalSeed &seed : group.seeds) {
            std::snprintf(buf, sizeof(buf), ";%.3f,%.3f,%.3f", seed.print_z, seed.pos.x(), seed.pos.y());
            out += buf;
        }
    }
    return out;
}

} // namespace

std::string support_removals_append(const std::string &value, const Transform3d &trafo, const SupportRemovalSeed &seed)
{
    std::vector<RemovalGroup> groups = parse(value);
    double                    m[9];
    linear_of(trafo, m);
    auto it = std::find_if(groups.begin(), groups.end(), [&m](const RemovalGroup &group) { return same_linear(group.m, m); });
    if (it == groups.end()) {
        groups.emplace_back();
        std::copy(std::begin(m), std::end(m), std::begin(groups.back().m));
        it = groups.end() - 1;
    }
    it->seeds.push_back(seed);
    return format(groups);
}

std::vector<SupportRemovalSeed> support_removals_for(const std::string &value, const Transform3d &trafo)
{
    std::vector<SupportRemovalSeed> out;
    double                          m[9];
    linear_of(trafo, m);
    for (const RemovalGroup &group : parse(value))
        if (same_linear(group.m, m))
            out.insert(out.end(), group.seeds.begin(), group.seeds.end());
    return out;
}

std::string support_removals_filter(const std::string &value, const Transform3d &trafo,
                                    const std::function<bool(const SupportRemovalSeed &)> &drop)
{
    std::vector<RemovalGroup> groups = parse(value);
    double                    m[9];
    linear_of(trafo, m);
    for (RemovalGroup &group : groups)
        if (same_linear(group.m, m))
            group.seeds.erase(std::remove_if(group.seeds.begin(), group.seeds.end(), drop), group.seeds.end());
    return format(groups);
}

// ---- applying them ----------------------------------------------------------------------------------------

namespace {

// The island of [begin, end) an extrusion belongs to: the one its first point lies in, else the nearest.
size_t island_of(const SupportIslandGraph &graph, size_t begin, size_t end, const Point &pt)
{
    size_t best   = begin;
    double best_d = std::numeric_limits<double>::max();
    for (size_t i = begin; i < end; ++i) {
        const SupportIslandGraph::Island &island = graph.islands[i];
        if (island.bbox.contains(pt) && island.area.contains(pt))
            return i;
        const double d = island.area.contour.distance_to(pt);
        if (d < best_d) {
            best_d = d;
            best   = i;
        }
    }
    return best;
}

ExtrusionEntityCollection filter_extrusions(const ExtrusionEntityCollection &in, const std::function<bool(const ExtrusionEntity &)> &keep)
{
    ExtrusionEntityCollection out;
    out.no_sort = in.no_sort;
    // set_reverse() forbids reversing; can_reverse() reports it while sorting is allowed.
    if (!in.no_sort && !in.can_reverse())
        out.set_reverse();
    for (const ExtrusionEntity *entity : in.entities) {
        if (entity->is_collection()) {
            ExtrusionEntityCollection sub = filter_extrusions(*static_cast<const ExtrusionEntityCollection *>(entity), keep);
            if (!sub.entities.empty())
                out.append(std::move(sub));
        } else if (keep(*entity))
            out.append(*entity);
    }
    return out;
}

} // namespace

size_t apply_support_removals(PrintObject &object)
{
    const std::string &value = object.config().support_removed_segments.value;
    if (value.empty() || object.support_layers().empty())
        return 0;
    const std::vector<SupportRemovalSeed> seeds = support_removals_for(value, object.trafo());
    if (seeds.empty())
        return 0;

    const SupportIslandGraph graph       = SupportIslandGraph::build(object);
    const size_t             raft_layers = object.slicing_parameters().raft_layers();
    std::vector<size_t>      seed_islands;
    for (const SupportRemovalSeed &seed : seeds) {
        // Regenerated support can sit a little off the support the seed was taken from.
        const int island = graph.find(seed.print_z, Point::new_scale(seed.pos.x(), seed.pos.y()), scaled<coord_t>(2.));
        if (island >= 0)
            seed_islands.push_back(size_t(island));
    }
    if (seed_islands.empty())
        return 0;
    const std::vector<bool> removed = graph.removed_by(seed_islands);

    size_t count = 0;
    for (size_t l = 0; l < graph.layers.size(); ++l) {
        const size_t begin = graph.layer_begin[l], end = graph.layer_begin[l + 1];
        ExPolygons   kept, gone;
        for (size_t i = begin; i < end; ++i)
            (removed[i] ? gone : kept).push_back(graph.islands[i].area);
        if (gone.empty())
            continue;
        count += gone.size();
        // The graph leaves out the raft layers.
        SupportLayer *layer = object.support_layers()[raft_layers + l];
        layer->support_fills = filter_extrusions(layer->support_fills, [&](const ExtrusionEntity &entity) {
            return !removed[island_of(graph, begin, end, entity.first_point())];
        });
        if (!layer->support_islands.empty())
            layer->support_islands = std::move(kept);
        if (!layer->base_areas.empty())
            layer->base_areas = diff_ex(layer->base_areas, gone);
    }
    BOOST_LOG_TRIVIAL(info) << "support editor: removed " << count << " support islands of object " << object.model_object()->name;
    return count;
}

} // namespace Slic3r
