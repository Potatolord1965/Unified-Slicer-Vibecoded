#include <glad/gl.h>

#include "SupportPreview.hpp"

#include "3DScene.hpp"
#include "GLModel.hpp"
#include "GLShader.hpp"
#include "GUI_App.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/libslic3r.h"

#include <Eigen/Core>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <numeric>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

namespace {

Points instance_shifts(const PrintObject &object)
{
    Points shifts;
    shifts.reserve(object.instances().size());
    for (const PrintInstance &instance : object.instances())
        shifts.emplace_back(instance.shift);
    return shifts;
}

// The area a support layer covers. The generators fill support_islands for most support types; where a layer
// has none, it is the area its extrusions cover.
ExPolygons layer_islands(const SupportLayer &layer)
{
    if (!layer.support_islands.empty())
        return layer.support_islands;
    return union_ex(layer.support_fills.polygons_covered_by_width(float(SCALED_EPSILON)));
}

struct UnionFind
{
    std::vector<size_t> parent;
    explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), size_t(0)); }
    size_t find(size_t i)
    {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    }
    void unite(size_t a, size_t b) { parent[find(a)] = find(b); }
};

// One object's support, split into connected clusters, in the object's print coordinates.
struct ObjectCluster
{
    std::vector<std::pair<double, ExPolygons>>  slices;
    std::vector<std::pair<double, const ExtrusionEntity *>> extrusions;
};

std::vector<ObjectCluster> object_clusters(const PrintObject &object, std::vector<ExtrusionEntityCollection> &flattened)
{
    struct Island
    {
        size_t      layer;
        ExPolygon   area;
        BoundingBox bbox;
    };
    std::vector<Island>              islands;
    std::vector<size_t>              layer_begin; // first island of each layer, plus the end
    std::vector<const SupportLayer*> layers;
    // The raft lies under all of the object's support and would join it into one cluster.
    const size_t raft_layers = object.slicing_parameters().raft_layers();
    size_t       idx         = 0;
    for (const SupportLayer *layer : object.support_layers()) {
        if (idx++ < raft_layers)
            continue;
        layers.push_back(layer);
        layer_begin.push_back(islands.size());
        for (ExPolygon &area : layer_islands(*layer)) {
            BoundingBox bbox = get_extents(area);
            islands.push_back({ layers.size() - 1, std::move(area), bbox });
        }
    }
    layer_begin.push_back(islands.size());

    // Islands of consecutive layers that overlap belong to the same cluster.
    UnionFind clusters(islands.size());
    for (size_t l = 1; l < layers.size(); ++l)
        for (size_t i = layer_begin[l]; i < layer_begin[l + 1]; ++i)
            for (size_t j = layer_begin[l - 1]; j < layer_begin[l]; ++j)
                if (islands[i].bbox.overlap(islands[j].bbox) && !intersection(islands[i].area, islands[j].area).empty())
                    clusters.unite(i, j);

    std::vector<int>           cluster_of_root(islands.size(), -1);
    std::vector<ObjectCluster> out;
    std::vector<int>           cluster_of_island(islands.size());
    for (size_t i = 0; i < islands.size(); ++i) {
        const size_t root = clusters.find(i);
        if (cluster_of_root[root] < 0) {
            cluster_of_root[root] = int(out.size());
            out.emplace_back();
        }
        cluster_of_island[i] = cluster_of_root[root];
        ObjectCluster &cluster = out[size_t(cluster_of_island[i])];
        const double   z       = layers[islands[i].layer]->print_z;
        if (cluster.slices.empty() || cluster.slices.back().first != z)
            cluster.slices.emplace_back(z, ExPolygons());
        cluster.slices.back().second.push_back(islands[i].area);
    }

    // Each extrusion goes to the cluster of the island it starts in, or of the nearest one.
    flattened.reserve(layers.size());
    for (size_t l = 0; l < layers.size(); ++l) {
        if (layer_begin[l] == layer_begin[l + 1])
            continue;
        flattened.emplace_back(layers[l]->support_fills.flatten());
        for (const ExtrusionEntity *entity : flattened.back().entities) {
            const Point start   = entity->first_point();
            size_t      best    = layer_begin[l];
            double      best_d2 = std::numeric_limits<double>::max();
            for (size_t i = layer_begin[l]; i < layer_begin[l + 1]; ++i) {
                if (islands[i].bbox.contains(start) && islands[i].area.contains(start)) {
                    best = i;
                    break;
                }
                const double d2 = (islands[i].bbox.center() - start).cast<double>().squaredNorm();
                if (d2 < best_d2) {
                    best_d2 = d2;
                    best    = i;
                }
            }
            out[size_t(cluster_of_island[best])].extrusions.emplace_back(layers[l]->print_z, entity);
        }
    }
    return out;
}

} // namespace

bool SupportPreview::build(const Print &print)
{
    this->clear();
    for (const PrintObject *object : print.objects()) {
        m_sources.push_back({ object->id(), instance_shifts(*object) });
        if (object->support_layers().empty())
            continue;
        std::vector<ExtrusionEntityCollection> flattened;
        const std::vector<ObjectCluster>       clusters = object_clusters(*object, flattened);
        // Prepare draws the model on the bed, also when a raft lifts it in the print; drop the support with it.
        const double z_shift = object->slicing_parameters().object_print_z_min;
        for (const PrintInstance &instance : object->instances()) {
            for (const ObjectCluster &source : clusters) {
                GLModel::Geometry geometry;
                geometry.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3N3 };
                for (const auto &[print_z, entity] : source.extrusions)
                    _3DScene::extrusionentity_to_verts(entity, float(print_z - z_shift), instance.shift, geometry);
                if (geometry.is_empty())
                    continue;
                Cluster cluster;
                cluster.model_object_id   = object->model_object()->id();
                cluster.model_instance_id = instance.model_instance->id();
                BoundingBox xy;
                for (const auto &[print_z, areas] : source.slices) {
                    ExPolygons shifted = areas;
                    for (ExPolygon &area : shifted)
                        area.translate(instance.shift);
                    xy.merge(get_extents(shifted));
                    cluster.slices.emplace_back(print_z - z_shift, std::move(shifted));
                }
                const double bottom = source.slices.front().first - z_shift - object->support_layers().front()->height;
                cluster.box   = BoundingBoxf3(Vec3d(unscale<double>(xy.min.x()), unscale<double>(xy.min.y()), bottom),
                                              Vec3d(unscale<double>(xy.max.x()), unscale<double>(xy.max.y()), source.slices.back().first - z_shift));
                cluster.model = std::make_unique<GLModel>();
                cluster.model->init_from(std::move(geometry));
                m_clusters.emplace_back(std::move(cluster));
            }
        }
    }
    if (m_clusters.empty()) {
        this->clear();
        return false;
    }
    m_print = &print;
    return true;
}

void SupportPreview::clear()
{
    m_print   = nullptr;
    m_hovered = -1;
    m_sources.clear();
    m_clusters.clear();
}

bool SupportPreview::is_stale(const Print &print) const
{
    if (m_print != &print || print.objects().size() != m_sources.size())
        return true;
    for (const Source &source : m_sources) {
        const PrintObject *object = print.get_object(source.object_id);
        if (object == nullptr || !object->is_step_done(posSupportMaterial) || instance_shifts(*object) != source.instance_shifts)
            return true;
    }
    return false;
}

void SupportPreview::set_edit_mode(EditMode mode)
{
    m_edit_mode = mode;
    if (mode != EditMode::Remove)
        m_hovered = -1;
}

int SupportPreview::hit(const Vec3d &origin, const Vec3d &direction) const
{
    if (std::abs(direction.z()) < EPSILON)
        return -1;
    int    best   = -1;
    double best_t = std::numeric_limits<double>::max();
    for (size_t c = 0; c < m_clusters.size(); ++c) {
        // The ray meets the top of each support layer of the cluster at most once.
        for (const auto &[print_z, areas] : m_clusters[c].slices) {
            const double t = (print_z - origin.z()) / direction.z();
            if (t < 0. || t >= best_t)
                continue;
            const Vec3d p  = origin + t * direction;
            const Point pt = Point::new_scale(p.x(), p.y());
            for (const ExPolygon &area : areas)
                if (area.contains(pt)) {
                    best   = int(c);
                    best_t = t;
                    break;
                }
        }
    }
    return best;
}

bool SupportPreview::set_hovered(int idx)
{
    if (idx == m_hovered)
        return false;
    m_hovered = idx;
    return true;
}

void SupportPreview::render(const Transform3d &view_matrix, const Transform3d &projection_matrix)
{
    if (m_clusters.empty())
        return;
    GLShaderProgram *shader = wxGetApp().get_shader("gouraud_light");
    if (shader == nullptr)
        return;

    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    glsafe(::glEnable(GL_DEPTH_TEST));
    shader->start_using();
    // The geometry is already in world coordinates.
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);
    const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
    shader->set_uniform("view_normal_matrix", view_normal_matrix);
    shader->set_uniform("emission_factor", 0.1f);
    for (size_t c = 0; c < m_clusters.size(); ++c) {
        // Support green, as the paint gizmo's support preview, but see-through; the cluster a click would
        // remove in orange.
        const bool hovered = int(c) == m_hovered && m_edit_mode == EditMode::Remove;
        m_clusters[c].model->set_color(hovered ? ColorRGBA(1.f, 0.55f, 0.1f, 0.85f) : ColorRGBA(0.f, 0.7f, 0.f, 0.6f));
        m_clusters[c].model->render();
    }
    shader->stop_using();
    glsafe(::glDisable(GL_BLEND));
}

} // namespace GUI
} // namespace Slic3r
