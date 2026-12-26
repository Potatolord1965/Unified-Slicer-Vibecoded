#include "SupportSegments.hpp"

#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../ExtrusionEntity.hpp"
#include "../ExtrusionEntityCollection.hpp"
#include "../Layer.hpp"
#include "../LocalesUtils.hpp"
#include "../Point.hpp"
#include "../Polygon.hpp"
#include "../Print.hpp"
#include "../PrintConfig.hpp"
#include "../Slicing.hpp"
#include "../libslic3r.h"
#include "SupportNeighbourClip.hpp"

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

void collect_interface(const ExtrusionEntityCollection &collection, Polygons &out)
{
    for (const ExtrusionEntity *entity : collection.entities)
        if (entity->is_collection())
            collect_interface(*static_cast<const ExtrusionEntityCollection *>(entity), out);
        else if (entity->role() == erSupportMaterialInterface)
            entity->polygons_covered_by_width(out, float(SCALED_EPSILON));
}

// Where a support layer prints interface, grown by `gap` to close the gaps between its lines.
ExPolygons interface_area(const SupportLayer &layer, float gap)
{
    Polygons covered;
    collect_interface(layer.support_fills, covered);
    return covered.empty() ? ExPolygons() : union_ex(expand(covered, gap));
}

// Half the widest gap between interface lines, and a little.
float interface_gap(const PrintObject &object)
{
    const PrintObjectConfig &config = object.config();
    return scaled<float>(0.5 * std::max(config.support_interface_spacing.value, config.support_bottom_interface_spacing.value) + 0.05);
}

} // namespace

SupportIslandGraph SupportIslandGraph::build(const PrintObject &object)
{
    SupportIslandGraph graph;
    // The raft lies under all of the object's support and would join it into one piece.
    const size_t raft_layers = object.slicing_parameters().raft_layers();
    const float  gap         = interface_gap(object);
    size_t       idx         = 0;
    for (const SupportLayer *layer : object.support_layers()) {
        if (idx++ < raft_layers)
            continue;
        graph.layer_begin.push_back(graph.islands.size());
        const ExPolygons interface_lines = interface_area(*layer, gap);
        for (ExPolygon &area : layer_islands(*layer)) {
            Island island;
            island.layer = graph.layers.size();
            island.bbox  = get_extents(area);
            // An island is interface when its interface lines cover nearly all of it.
            island.is_interface = !interface_lines.empty() &&
                                  Slic3r::area(intersection_ex(area, interface_lines)) >= 0.9 * area.area();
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

bool SupportIslandGraph::interface_only(size_t segment) const
{
    return std::all_of(segments[segment].begin(), segments[segment].end(), [this](size_t i) { return islands[i].is_interface; });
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

bool touches(const ExPolygon &area, const BoundingBox &bbox, const ExPolygons &other)
{
    for (const ExPolygon &o : other)
        if (get_extents(o).overlap(bbox) && !intersection_ex(area, o).empty())
            return true;
    return false;
}

} // namespace

std::vector<ExPolygons> SupportIslandGraph::orphaned_interface(const std::vector<bool> &removed) const
{
    const size_t n = layers.size();
    // Roofs rest on base, or on a roof below; floors hold base, or a floor above.
    std::vector<bool> roofs(islands.size(), false), floors(islands.size(), false);
    for (size_t i = 0; i < islands.size(); ++i) {
        const Island &island = islands[i];
        roofs[i] = island.is_interface && std::any_of(island.down.begin(), island.down.end(),
                                                     [&](size_t d) { return !islands[d].is_interface || roofs[d]; });
    }
    for (size_t i = islands.size(); i-- > 0;) {
        const Island &island = islands[i];
        floors[i] = island.is_interface && std::any_of(island.up.begin(), island.up.end(),
                                                      [&](size_t u) { return !islands[u].is_interface || floors[u]; });
    }

    std::vector<ExPolygons> kept(n), cut(n);
    for (size_t l = 0; l < n; ++l)
        for (size_t i = layer_begin[l]; i < layer_begin[l + 1]; ++i)
            if (!removed[i])
                kept[l].push_back(islands[i].area);

    // Interface this close to removed support stood on it, unless it is over kept support.
    const float reach = scaled<float>(1.);
    auto pass = [&](bool up) {
        std::vector<ExPolygons> lost(n);
        for (size_t l = 0; l < n; ++l)
            for (size_t i = layer_begin[l]; i < layer_begin[l + 1]; ++i)
                if (removed[i])
                    lost[l].push_back(islands[i].area);
        for (size_t k = 0; k < n; ++k) {
            const size_t l = up ? k : n - 1 - k;
            if (up ? l == 0 : l + 1 == n)
                continue;
            const size_t side = up ? l - 1 : l + 1;
            if (lost[side].empty())
                continue;
            const ExPolygons lost_side = offset_ex(lost[side], reach);
            ExPolygons       layer_cut;
            for (size_t i = layer_begin[l]; i < layer_begin[l + 1]; ++i) {
                const Island &island = islands[i];
                if (removed[i] || !(up ? roofs[i] && !floors[i] : floors[i] && !roofs[i]) || !touches(island.area, island.bbox, lost_side))
                    continue;
                ExPolygons island_cut = diff_ex(intersection_ex(island.area, lost_side), kept[side]);
                for (ExPolygon &piece : diff_ex(island.area, island_cut))
                    if (!touches(piece, get_extents(piece), kept[side]))
                        island_cut.emplace_back(std::move(piece));
                append(layer_cut, std::move(island_cut));
            }
            if (layer_cut.empty())
                continue;
            layer_cut = union_ex(layer_cut);
            kept[l]   = diff_ex(kept[l], layer_cut);
            append(lost[l], layer_cut);
            append(cut[l], std::move(layer_cut));
        }
    };
    pass(true);
    pass(false);
    for (ExPolygons &c : cut)
        if (!c.empty())
            c = union_ex(c);
    return cut;
}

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
        // Interface goes with the support under it; one removed by hand before that rule is ignored.
        if (island >= 0 && !graph.interface_only(graph.islands[size_t(island)].segment))
            seed_islands.push_back(size_t(island));
    }
    if (seed_islands.empty())
        return 0;
    const std::vector<bool>       removed = graph.removed_by(seed_islands);
    const std::vector<ExPolygons> orphans = graph.orphaned_interface(removed);

    size_t count = 0;
    for (size_t l = 0; l < graph.layers.size(); ++l) {
        const size_t begin = graph.layer_begin[l], end = graph.layer_begin[l + 1];
        ExPolygons   kept, gone;
        for (size_t i = begin; i < end; ++i)
            (removed[i] ? gone : kept).push_back(graph.islands[i].area);
        const ExPolygons &orphaned = orphans[l];
        if (gone.empty() && orphaned.empty())
            continue;
        count += gone.size();
        // The graph leaves out the raft layers.
        SupportLayer *layer = object.support_layers()[raft_layers + l];
        if (!gone.empty())
            layer->support_fills = filter_extrusions(layer->support_fills, [&](const ExtrusionEntity &entity) {
                return !removed[island_of(graph, begin, end, entity.first_point())];
            });
        clip_extrusions_out_of(layer->support_fills, orphaned, erSupportMaterialInterface);
        if (!layer->support_islands.empty())
            layer->support_islands = orphaned.empty() ? std::move(kept) : diff_ex(kept, orphaned);
        if (!layer->base_areas.empty()) {
            append(gone, orphaned);
            layer->base_areas = diff_ex(layer->base_areas, gone);
        }
    }
    BOOST_LOG_TRIVIAL(info) << "support editor: removed " << count << " support islands of object " << object.model_object()->name;
    return count;
}

} // namespace Slic3r
