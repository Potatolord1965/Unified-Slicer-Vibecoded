#include <glad/gl.h>

#include "SupportPreview.hpp"

#include "3DScene.hpp"
#include "GLModel.hpp"
#include "GLShader.hpp"
#include "GUI_App.hpp"

#include "libslic3r/Color.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/SLA/SupportPoint.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/Support/SupportSegments.hpp"
#include "libslic3r/Tesselate.hpp"
#include "libslic3r/libslic3r.h"

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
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

// A support island as a solid slab from `bottom` to `top`: walls and a top face (the bottom is hidden by the
// layer below, or faces the model or the bed).
void add_slab(const ExPolygon &area, const Point &shift, float bottom, float top, GLModel::Geometry &geometry)
{
    // Coarser than the extrusions; the drawing only has to show the shape.
    for (const ExPolygon &simple : area.simplify(scaled<double>(0.05))) {
        std::vector<const Polygon *> polygons { &simple.contour };
        for (const Polygon &hole : simple.holes)
            polygons.push_back(&hole);
        for (const Polygon *polygon : polygons) {
            const Points &pts = polygon->points;
            for (size_t i = 0; i < pts.size(); ++i) {
                const Vec2d a = unscaled(Point(pts[i] + shift));
                const Vec2d b = unscaled(Point(pts[(i + 1) % pts.size()] + shift));
                const Vec2d d = b - a;
                if (d.squaredNorm() < EPSILON)
                    continue;
                // Contours run counter-clockwise and holes clockwise, so this points out of the solid.
                const Vec3f        normal = Vec3d(d.y(), -d.x(), 0.).normalized().cast<float>();
                const unsigned int base   = unsigned(geometry.vertices_count());
                geometry.add_vertex(Vec3f(float(a.x()), float(a.y()), bottom), normal);
                geometry.add_vertex(Vec3f(float(b.x()), float(b.y()), bottom), normal);
                geometry.add_vertex(Vec3f(float(b.x()), float(b.y()), top), normal);
                geometry.add_vertex(Vec3f(float(a.x()), float(a.y()), top), normal);
                geometry.add_triangle(base, base + 1, base + 2);
                geometry.add_triangle(base, base + 2, base + 3);
            }
        }
        const std::vector<Vec3d> cap = triangulate_expolygon_3d(simple, coordf_t(top));
        const Vec2d              offset = unscaled(shift);
        const Vec3f              up(0.f, 0.f, 1.f);
        for (size_t i = 0; i + 2 < cap.size(); i += 3) {
            const unsigned int base = unsigned(geometry.vertices_count());
            for (size_t j = 0; j < 3; ++j)
                geometry.add_vertex(Vec3f(float(cap[i + j].x() + offset.x()), float(cap[i + j].y() + offset.y()), top), up);
            geometry.add_triangle(base, base + 1, base + 2);
        }
    }
}

} // namespace

bool SupportPreview::build(const Print &print)
{
    this->clear();
    for (const PrintObject *object : print.objects()) {
        ObjectSupport support;
        support.print_object_id = object->id();
        support.model_object_id = object->model_object()->id();
        support.trafo           = object->trafo();
        support.instance_shifts = instance_shifts(*object);
        support.z_shift         = object->slicing_parameters().object_print_z_min;
        if (!object->support_layers().empty())
            support.graph = SupportIslandGraph::build(*object);
        m_objects.emplace_back(std::move(support));

        const ObjectSupport &added = m_objects.back();
        const SupportIslandGraph &graph = added.graph;
        for (size_t instance = 0; instance < added.instance_shifts.size(); ++instance)
            for (size_t s = 0; s < graph.segments.size(); ++s) {
                GLModel::Geometry geometry;
                geometry.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3N3 };
                for (size_t i : graph.segments[s]) {
                    const SupportIslandGraph::Island &island = graph.islands[i];
                    const double top = graph.print_z[island.layer] - added.z_shift;
                    add_slab(island.area, added.instance_shifts[instance], float(top - graph.height[island.layer]), float(top), geometry);
                }
                if (geometry.is_empty())
                    continue;
                Segment segment;
                segment.object   = m_objects.size() - 1;
                segment.instance = instance;
                segment.segment  = s;
                segment.model    = std::make_unique<GLModel>();
                segment.model->init_from(std::move(geometry));
                m_segments.emplace_back(std::move(segment));
            }
    }
    if (m_segments.empty()) {
        this->clear();
        return false;
    }
    m_highlighted.assign(m_segments.size(), false);
    m_print = &print;
    return true;
}

void SupportPreview::clear()
{
    m_print     = nullptr;
    m_sla_print = nullptr;
    m_hovered   = -1;
    m_objects.clear();
    m_segments.clear();
    m_highlighted.clear();
    m_tips.clear();
    m_sla_trees.clear();
}

bool SupportPreview::build_sla(const SLAPrint &print)
{
    this->clear();
    const double correction_z = print.relative_correction().z() > EPSILON ? print.relative_correction().z() : 1.;
    for (const SLAPrintObject *object : print.objects()) {
        const PrintStateBase::StateWithTimeStamp tree = object->step_state_with_timestamp(slaposSupportTree);
        if (tree.state != PrintStateBase::DONE)
            continue;
        m_sla_trees.emplace_back(object->model_object()->id(), tree.timestamp);
        const ModelObject &model_object = *object->model_object();
        // As the 3D scene draws the object: on its supports, raised by the elevation.
        const double       shift_z      = object->get_current_elevation() / correction_z;
        const auto         to_object    = object->trafo().inverse();
        const std::vector<sla::SupportPoint> &points = object->get_support_points();
        for (const SLAPrintObject::Instance &instance : object->instances()) {
            const auto it = std::find_if(model_object.instances.begin(), model_object.instances.end(),
                                         [&instance](const ModelInstance *mi) { return mi->id() == instance.instance_id; });
            if (it == model_object.instances.end())
                continue;
            const Transform3d world = (*it)->get_matrix();
            for (size_t i = 0; i < points.size(); ++i) {
                Tip tip;
                tip.model_object_id = model_object.id();
                tip.point           = i;
                tip.world           = world * (to_object * points[i].pos.cast<double>()) + Vec3d(0., 0., shift_z);
                tip.radius          = std::max(double(points[i].head_front_radius), 0.15);
                m_tips.emplace_back(tip);
            }
        }
    }
    if (m_tips.empty()) {
        this->clear();
        return false;
    }
    if (!m_tip_model) {
        m_tip_model = std::make_unique<GLModel>();
        m_tip_model->init_from(its_make_sphere(1., PI / 8.));
    }
    m_sla_print = &print;
    return true;
}

bool SupportPreview::is_stale(const SLAPrint &print) const
{
    if (m_sla_print != &print)
        return true;
    for (const auto &[id, timestamp] : m_sla_trees) {
        const SLAPrintObject *found = nullptr;
        for (const SLAPrintObject *object : print.objects())
            if (object->model_object()->id() == id)
                found = object;
        if (found == nullptr)
            return true;
        const PrintStateBase::StateWithTimeStamp tree = found->step_state_with_timestamp(slaposSupportTree);
        if (tree.state != PrintStateBase::DONE || tree.timestamp != timestamp)
            return true;
    }
    return false;
}

int SupportPreview::hit_tip(ObjectID model_object_id, const Vec3d &pt) const
{
    int    best       = -1;
    double best_score = std::numeric_limits<double>::max();
    for (size_t i = 0; i < m_tips.size(); ++i) {
        const Tip &tip = m_tips[i];
        if (tip.model_object_id != model_object_id)
            continue;
        // A tip below the point holds up something else.
        const double score = (tip.world.head<2>() - pt.head<2>()).norm() + 3. * std::max(0., pt.z() - tip.world.z() - 0.5);
        if (score < best_score) {
            best_score = score;
            best       = int(i);
        }
    }
    return best;
}

bool SupportPreview::is_stale(const Print &print) const
{
    if (m_print != &print || print.objects().size() != m_objects.size())
        return true;
    for (const ObjectSupport &support : m_objects) {
        const PrintObject *object = print.get_object(support.print_object_id);
        if (object == nullptr || !object->is_step_done(posSupportMaterial) || instance_shifts(*object) != support.instance_shifts)
            return true;
    }
    return false;
}

void SupportPreview::set_edit_mode(EditMode mode)
{
    m_edit_mode = mode;
    if (mode != EditMode::Remove)
        this->set_hovered(-1);
}

int SupportPreview::hit(const Vec3d &origin, const Vec3d &direction) const
{
    if (std::abs(direction.z()) < EPSILON)
        return -1;
    int    best   = -1;
    double best_t = std::numeric_limits<double>::max();
    for (size_t s = 0; s < m_segments.size(); ++s) {
        const Segment            &segment = m_segments[s];
        const ObjectSupport      &support = m_objects[segment.object];
        const SupportIslandGraph &graph   = support.graph;
        const Point              &shift   = support.instance_shifts[segment.instance];
        // Interface can't be removed by hand, so the ray passes through it to the support behind.
        if (graph.interface_only(segment.segment))
            continue;
        // The ray passes through a solid island where it crosses the island's top inside its area.
        for (size_t i : graph.segments[segment.segment]) {
            const SupportIslandGraph::Island &island = graph.islands[i];
            const double t = (graph.print_z[island.layer] - support.z_shift - origin.z()) / direction.z();
            if (t < 0. || t >= best_t)
                continue;
            const Vec3d p  = origin + t * direction;
            const Point pt(Point::new_scale(p.x(), p.y()) - shift);
            if (island.bbox.contains(pt) && island.area.contains(pt)) {
                best   = int(s);
                best_t = t;
            }
        }
    }
    return best;
}

bool SupportPreview::set_hovered(int segment)
{
    if (segment == m_hovered)
        return false;
    m_hovered = segment;
    std::fill(m_highlighted.begin(), m_highlighted.end(), false);
    if (segment >= 0 && !m_tips.empty())
        // Resin: the hovered tip, drawn in render().
        return true;
    if (segment >= 0) {
        // Removing a segment removes it and all it holds up, under every instance of the object.
        const Segment            &hovered = m_segments[size_t(segment)];
        const SupportIslandGraph &graph   = m_objects[hovered.object].graph;
        const std::vector<bool>   removed = graph.removed_by({ graph.segments[hovered.segment].front() });
        for (size_t s = 0; s < m_segments.size(); ++s)
            if (m_segments[s].object == hovered.object && removed[graph.segments[m_segments[s].segment].front()])
                m_highlighted[s] = true;
    }
    return true;
}

SupportPreview::Removal SupportPreview::removal_of(int segment) const
{
    const Segment       &picked  = m_segments[size_t(segment)];
    const ObjectSupport &support = m_objects[picked.object];
    const auto [print_z, pt]     = support.graph.seed_of(picked.segment);
    Removal removal;
    removal.model_object_id = support.model_object_id;
    removal.trafo           = support.trafo;
    removal.seed.print_z    = print_z;
    removal.seed.pos        = unscaled(pt);
    return removal;
}

std::vector<Vec3d> SupportPreview::print_points(ObjectID model_object_id, const Vec3d &point, Transform3d &trafo) const
{
    std::vector<Vec3d> out;
    for (const ObjectSupport &support : m_objects)
        if (support.model_object_id == model_object_id) {
            trafo = support.trafo;
            for (const Point &shift : support.instance_shifts) {
                const Vec2d pos = point.head<2>() - unscaled(shift);
                out.emplace_back(pos.x(), pos.y(), point.z() + support.z_shift);
            }
        }
    return out;
}

void SupportPreview::render(const Transform3d &view_matrix, const Transform3d &projection_matrix)
{
    if (!m_tips.empty() && m_tip_model) {
        GLShaderProgram *shader = wxGetApp().get_shader("gouraud_light");
        if (shader == nullptr)
            return;
        glsafe(::glEnable(GL_DEPTH_TEST));
        shader->start_using();
        shader->set_uniform("projection_matrix", projection_matrix);
        shader->set_uniform("emission_factor", 0.1f);
        for (size_t i = 0; i < m_tips.size(); ++i) {
            const Tip  &tip     = m_tips[i];
            const bool  hovered = int(i) == m_hovered && m_edit_mode == EditMode::Remove;
            const double r      = hovered ? 2. * tip.radius : tip.radius;
            const Transform3d model = Geometry::translation_transform(tip.world) * Geometry::scale_transform(r);
            const Transform3d view_model = view_matrix * model;
            shader->set_uniform("view_model_matrix", view_model);
            const Matrix3d view_normal_matrix = view_model.matrix().block(0, 0, 3, 3).inverse().transpose();
            shader->set_uniform("view_normal_matrix", view_normal_matrix);
            // The tips where the supports touch the model; what a click would remove in orange.
            m_tip_model->set_color(hovered ? ColorRGBA(1.f, 0.55f, 0.1f, 1.f) : ColorRGBA(0.1f, 0.5f, 1.f, 1.f));
            m_tip_model->render();
        }
        shader->stop_using();
        return;
    }
    if (m_segments.empty())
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
    for (size_t s = 0; s < m_segments.size(); ++s) {
        // Support green, as the paint gizmo's support preview, but see-through; what a click would remove in
        // orange.
        const bool highlighted = m_highlighted[s] && m_edit_mode == EditMode::Remove;
        m_segments[s].model->set_color(highlighted ? ColorRGBA(1.f, 0.55f, 0.1f, 0.85f) : ColorRGBA(0.f, 0.7f, 0.f, 0.6f));
        m_segments[s].model->render();
    }
    shader->stop_using();
    glsafe(::glDisable(GL_BLEND));
}

} // namespace GUI
} // namespace Slic3r
