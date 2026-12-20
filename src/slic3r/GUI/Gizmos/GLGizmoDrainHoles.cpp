#include "GLGizmoDrainHoles.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/Hollowing.hpp"
#include "libslic3r/SLA/JobController.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLShader.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MeshUtils.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/SceneRaycaster.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "GLGizmoBase.hpp"
#include "GLGizmoUtils.hpp"
#include "GLGizmosCommon.hpp"

#include <glad/gl.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstddef>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

static const ColorRGBA HOLE_COLOR          = {0.7f, 0.7f, 0.7f, 1.f};
static const ColorRGBA HOLE_HOVER_COLOR    = {0.f, 1.f, 1.f, 1.f};
static const ColorRGBA HOLE_SELECTED_COLOR = {0.f, 0.5f, 0.5f, 1.f};
static const ColorRGBA INTERIOR_COLOR      = {0.95f, 0.6f, 0.2f, 1.f};

static constexpr float HOLE_DIAMETER_MIN = 1.f;
static constexpr float HOLE_DIAMETER_MAX = 10.f;
static constexpr float HOLE_DEPTH_MIN    = 1.f;
static constexpr float HOLE_DEPTH_MAX    = 20.f;

GLGizmoDrainHoles::GLGizmoDrainHoles(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id)
    : GLGizmoBase(parent, icon_filename, sprite_id)
{
    // A unit cylinder along +Z from 0 to 1, scaled and turned onto each hole.
    GLModel::Geometry cylinder = smooth_cylinder(24, 1.f, 1.f);
    m_cylinder.mesh_raycaster  = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(cylinder.get_as_indexed_triangle_set()));
    m_cylinder.model.init_from(std::move(cylinder));
}

GLGizmoDrainHoles::~GLGizmoDrainHoles()
{
    stop_hollow_preview();
}

bool GLGizmoDrainHoles::on_init()
{
    m_desc["hole_diameter"]   = _L("Hole diameter");
    m_desc["hole_depth"]      = _L("Hole depth");
    m_desc["remove"]          = _L("Remove");
    m_desc["remove_selected"] = _L("Selected");
    m_desc["remove_all"]      = _L("All");
    m_desc["hollow"]          = _L("Hollow this model");
    m_desc["thickness"]       = _L("Wall thickness");
    m_desc["quality"]         = _L("Accuracy");
    m_desc["closing"]         = _L("Closing distance");
    m_desc["show_hollow"]     = _L("Show the hollow");
    m_desc["section"]         = _L("Section");
    m_desc["computing"]       = _L("Computing the hollow...");
    m_desc["no_hollow"]       = _L("The walls are too thin for this wall thickness: nothing is hollowed.");
    // TRN Drain holes tool: shown when the model is not hollowed.
    m_desc["solid"]           = _L("Turn on hollowing to see the hollow. Holes also drain pockets in solid models.");

    m_shortcuts = {
        {_L("Left mouse button"), _L("Add hole or move it")},
        {_L("Right mouse button"), _L("Remove hole")},
        {_L("Delete"), _L("Remove selected holes")},
    };
    return true;
}

std::string GLGizmoDrainHoles::on_get_name() const
{
    if (!on_is_activable() && m_state == EState::Off)
        return _u8L("Drain holes") + ":\n" + _u8L("Please select single object.");
    return _u8L("Drain holes");
}

bool GLGizmoDrainHoles::on_is_selectable() const
{
    return wxGetApp().preset_bundle != nullptr && wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology() == ptSLA;
}

bool GLGizmoDrainHoles::on_is_activable() const
{
    return on_is_selectable() && m_parent.get_selection().is_single_full_instance();
}

CommonGizmosDataID GLGizmoDrainHoles::on_get_requirements() const
{
    return CommonGizmosDataID(int(CommonGizmosDataID::SelectionInfo) | int(CommonGizmosDataID::InstancesHider) |
                              int(CommonGizmosDataID::Raycaster) | int(CommonGizmosDataID::ObjectClipper));
}

ModelObject *GLGizmoDrainHoles::model_object() const
{
    return m_c != nullptr && m_c->selection_info() != nullptr ? m_c->selection_info()->model_object() : nullptr;
}

Transform3d GLGizmoDrainHoles::instance_matrix() const
{
    const ModelObject *mo   = model_object();
    const int          inst = m_c->selection_info()->get_active_instance();
    if (mo == nullptr || inst < 0 || size_t(inst) >= mo->instances.size())
        return Transform3d::Identity();
    return Geometry::translation_transform(m_c->selection_info()->get_sla_shift() * Vec3d::UnitZ()) * mo->instances[size_t(inst)]->get_matrix();
}

Transform3d GLGizmoDrainHoles::hole_matrix(const sla::DrainHole &hole) const
{
    // Holes are stored in object coordinates: pos on the surface, normal into the model, height the
    // depth into it. The slicer starts each hole sla::HoleStickOutLength outside the surface.
    const Transform3d trafo = instance_matrix();
    const Vec3d       pos   = trafo * hole.pos.cast<double>();
    const Vec3d       dir   = (trafo.linear().inverse().transpose() * hole.normal.cast<double>()).normalized();
    Vec3d    axis;
    double   angle = 0.;
    Matrix3d rotation;
    Geometry::rotation_from_two_vectors(Vec3d::UnitZ(), dir, axis, angle, &rotation);
    return Geometry::translation_transform(pos - dir * double(sla::HoleStickOutLength)) * Transform3d(rotation) *
           Geometry::scale_transform(Vec3d(hole.radius, hole.radius, double(hole.height + sla::HoleStickOutLength)));
}

bool GLGizmoDrainHoles::is_clipped(const sla::DrainHole &hole) const
{
    if (m_c->object_clipper()->get_position() == 0.)
        return false;
    return m_c->object_clipper()->get_clipping_plane()->is_point_clipped(instance_matrix() * hole.pos.cast<double>());
}

std::optional<GLGizmoDrainHoles::Hit> GLGizmoDrainHoles::unproject(const Vec2d &mouse_pos) const
{
    const ModelObject *mo = model_object();
    if (mo == nullptr)
        return std::nullopt;

    const Camera                     &camera     = wxGetApp().plater()->get_camera();
    const ClippingPlane              *clp        = m_c->object_clipper()->get_position() != 0. ? m_c->object_clipper()->get_clipping_plane() : nullptr;
    const std::vector<const MeshRaycaster *> raycasters = m_c->raycaster()->raycasters();
    const Transform3d                 trafo      = instance_matrix();

    std::optional<Hit> out;
    double             closest = std::numeric_limits<double>::max();
    size_t             part    = 0;
    for (const ModelVolume *mv : mo->volumes) {
        if (!mv->is_model_part())
            continue;
        if (part >= raycasters.size())
            break;
        const Transform3d volume_matrix = mv->get_matrix();
        Vec3f             hit, normal;
        if (raycasters[part++]->unproject_on_mesh(mouse_pos, trafo * volume_matrix, camera, hit, normal, clp)) {
            const double dist = (camera.get_position() - trafo * volume_matrix * hit.cast<double>()).norm();
            if (dist < closest) {
                closest = dist;
                out     = Hit{(volume_matrix * hit.cast<double>()).cast<float>(),
                              (volume_matrix.linear().inverse().transpose() * normal.cast<double>()).normalized().cast<float>()};
            }
        }
    }
    return out;
}

void GLGizmoDrainHoles::sync_selection()
{
    const ModelObject *mo = model_object();
    m_selected.resize(mo != nullptr ? mo->sla_drain_holes.size() : 0, false);
}

void GLGizmoDrainHoles::select_hole(int idx, bool add)
{
    if (!add)
        std::fill(m_selected.begin(), m_selected.end(), false);
    if (idx < 0 || size_t(idx) >= m_selected.size())
        return;
    m_selected[size_t(idx)] = true;
    // The sliders show the size of the hole just picked.
    const sla::DrainHole &hole = model_object()->sla_drain_holes[size_t(idx)];
    m_hole_diameter            = std::clamp(2.f * hole.radius, HOLE_DIAMETER_MIN, HOLE_DIAMETER_MAX);
    m_hole_depth               = std::clamp(hole.height, HOLE_DEPTH_MIN, HOLE_DEPTH_MAX);
}

void GLGizmoDrainHoles::schedule_reslice()
{
    wxGetApp().plater()->set_plater_dirty(true);
    m_parent.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
    m_parent.set_as_dirty();
}

void GLGizmoDrainHoles::data_changed(bool is_serializing)
{
    ModelObject *mo = model_object();
    if (m_state != On || mo == nullptr)
        return;
    if (mo->id() != m_old_mo_id) {
        m_selected.clear();
        m_old_mo_id = mo->id();
    }
    sync_selection();
    update_raycasters();
    // Undo and redo may change the object's hollowing settings.
    m_thickness        = float(hollow_settings().thickness);
    m_quality          = float(hollow_settings().quality);
    m_closing_distance = float(hollow_settings().closing_distance);
}

void GLGizmoDrainHoles::on_set_state()
{
    if (m_state == m_old_state)
        return;
    if (m_state == On) {
        const ConfigOption *diameter = hollowing_option("hollowing_hole_diameter");
        m_hole_diameter = std::clamp(diameter != nullptr ? float(diameter->getFloat()) : 3.f, HOLE_DIAMETER_MIN, HOLE_DIAMETER_MAX);
        m_old_mo_id     = ObjectID();
        wxGetApp().plater()->enter_gizmos_stack();
    } else {
        stop_hollow_preview();
        m_show_hollow = false;
        m_interior_model.reset();
        m_hollow_clipper.reset();
        m_outer_mesh    = {};
        m_interior_mesh = {};
        m_selected.clear();
        wxGetApp().plater()->leave_gizmos_stack();
    }
    m_old_state = m_state;
}

void GLGizmoDrainHoles::on_set_hover_id()
{
    if (m_hover_id >= int(m_selected.size()))
        m_hover_id = -1;
}

// Picking: one cylinder raycaster per hole, registered as a grabber so that hovering
// and dragging go through GLGizmoBase::use_grabbers.
void GLGizmoDrainHoles::update_raycasters()
{
    const size_t count = m_selected.size();
    if (count < m_grabbers.size()) {
        for (auto it = m_grabbers.begin() + count; it != m_grabbers.end(); ++it)
            if (it->picking_id >= 0)
                it->unregister_raycasters_for_picking();
        m_grabbers.erase(m_grabbers.begin() + count, m_grabbers.end());
    }
    while (m_grabbers.size() < count) {
        const int id = int(m_grabbers.size());
        Grabber  &g  = m_grabbers.emplace_back();
        g.register_raycasters_for_picking(id);
        g.raycasters[0] = m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, id, *m_cylinder.mesh_raycaster, Transform3d::Identity());
    }
}

void GLGizmoDrainHoles::on_register_raycasters_for_picking()
{
    sync_selection();
    update_raycasters();
}

void GLGizmoDrainHoles::on_unregister_raycasters_for_picking()
{
    m_parent.remove_raycasters_for_picking(SceneRaycaster::EType::Gizmo);
    m_grabbers.clear();
}

bool GLGizmoDrainHoles::on_mouse(const wxMouseEvent &mouse_event)
{
    const Vec2d mouse_pos(double(mouse_event.GetX()), double(mouse_event.GetY()));
    // With Ctrl down the view turns and pans as usual.
    const bool control_down = mouse_event.CmdDown();
    const bool on_hole      = m_hover_id != -1;

    if (mouse_event.LeftDown()) {
        if (!control_down && gizmo_event(SLAGizmoEventType::LeftDown, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), false))
            return true;
    } else if (mouse_event.RightDown()) {
        if (!control_down && gizmo_event(SLAGizmoEventType::RightDown, mouse_pos, false, false, false))
            return true;
    } else if (mouse_event.Dragging()) {
        // Objects are not moved while the tool is open, nor is the view turned by the click that placed a hole.
        if (m_parent.get_move_volume_id() != -1 || m_wait_for_up_event)
            return true;
    } else if (mouse_event.LeftUp() && m_wait_for_up_event) {
        m_wait_for_up_event = false;
        return true;
    }
    if (!control_down || on_hole || m_dragging)
        return use_grabbers(mouse_event);
    return false;
}

bool GLGizmoDrainHoles::gizmo_event(SLAGizmoEventType action, const Vec2d &mouse_position, bool shift_down, bool alt_down, bool control_down)
{
    ModelObject *mo = model_object();
    if (mo == nullptr)
        return false;

    if (action == SLAGizmoEventType::LeftDown) {
        // On a hole: GLGizmoBase::use_grabbers starts the move.
        if (m_hover_id != -1)
            return false;
        const std::optional<Hit> hit = unproject(mouse_position);
        if (!hit) {
            // A click next to the model clears the selection and turns the view.
            select_hole(-1, false);
            return false;
        }
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Add drain hole"));
        mo->sla_drain_holes.emplace_back(hit->pos, -hit->normal, 0.5f * m_hole_diameter, m_hole_depth);
        m_selected.push_back(false);
        select_hole(int(m_selected.size()) - 1, shift_down);
        update_raycasters();
        schedule_reslice();
        m_wait_for_up_event = true;
        return true;
    }

    if (action == SLAGizmoEventType::RightDown) {
        if (m_hover_id == -1)
            return false;
        select_hole(m_hover_id, false);
        delete_selected_holes();
        return true;
    }

    if (action == SLAGizmoEventType::Delete) {
        delete_selected_holes();
        return true;
    }

    if (action == SLAGizmoEventType::SelectAll) {
        std::fill(m_selected.begin(), m_selected.end(), true);
        return true;
    }
    return false;
}

void GLGizmoDrainHoles::delete_selected_holes()
{
    ModelObject *mo = model_object();
    if (mo == nullptr || std::none_of(m_selected.begin(), m_selected.end(), [](bool s) { return s; }))
        return;
    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Remove drain holes"));
    sla::DrainHoles kept;
    for (size_t i = 0; i < mo->sla_drain_holes.size(); ++i)
        if (i >= m_selected.size() || !m_selected[i])
            kept.emplace_back(mo->sla_drain_holes[i]);
    mo->sla_drain_holes = std::move(kept);
    m_selected.assign(mo->sla_drain_holes.size(), false);
    m_hover_id = -1;
    update_raycasters();
    schedule_reslice();
}

void GLGizmoDrainHoles::on_start_dragging()
{
    m_dragging_moved = false;
    m_hole_before_drag.reset();
    const ModelObject *mo = model_object();
    if (mo == nullptr || m_hover_id < 0 || size_t(m_hover_id) >= mo->sla_drain_holes.size())
        return;
    select_hole(m_hover_id, false);
    m_hole_before_drag = mo->sla_drain_holes[size_t(m_hover_id)];
}

void GLGizmoDrainHoles::on_dragging(const UpdateData &data)
{
    ModelObject *mo = model_object();
    if (mo == nullptr || !m_hole_before_drag || m_hover_id < 0 || size_t(m_hover_id) >= mo->sla_drain_holes.size())
        return;
    // The hole slides over the surface under the cursor.
    const std::optional<Hit> hit = unproject(data.mouse_pos.cast<double>());
    if (!hit)
        return;
    sla::DrainHole &hole = mo->sla_drain_holes[size_t(m_hover_id)];
    hole.pos             = hit->pos;
    hole.normal          = -hit->normal;
    m_dragging_moved     = true;
}

void GLGizmoDrainHoles::on_stop_dragging()
{
    ModelObject *mo = model_object();
    if (mo != nullptr && m_dragging_moved && m_hole_before_drag && m_hover_id >= 0 && size_t(m_hover_id) < mo->sla_drain_holes.size()) {
        // The snapshot keeps the hole where the move started.
        sla::DrainHole &hole  = mo->sla_drain_holes[size_t(m_hover_id)];
        const sla::DrainHole moved = hole;
        hole = *m_hole_before_drag;
        {
            Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Move drain hole"));
            hole = moved;
        }
        schedule_reslice();
    }
    m_hole_before_drag.reset();
    m_dragging_moved = false;
}

void GLGizmoDrainHoles::set_selected_size(float diameter, float depth)
{
    ModelObject *mo = model_object();
    if (mo == nullptr)
        return;
    for (size_t i = 0; i < mo->sla_drain_holes.size() && i < m_selected.size(); ++i)
        if (m_selected[i]) {
            mo->sla_drain_holes[i].radius = 0.5f * diameter;
            mo->sla_drain_holes[i].height = depth;
        }
}

const ConfigOption *GLGizmoDrainHoles::hollowing_option(const std::string &key) const
{
    if (const ModelObject *mo = model_object(); mo != nullptr && mo->config.has(key))
        return mo->config.option(key);
    if (wxGetApp().preset_bundle != nullptr)
        if (const ConfigOption *opt = wxGetApp().preset_bundle->sla_prints.get_edited_preset().config.option(key))
            return opt;
    const ConfigOptionDef *def = print_config_def.get(key);
    return def != nullptr ? def->default_value.get() : nullptr;
}

bool GLGizmoDrainHoles::hollowing_enabled() const
{
    const ConfigOption *opt = hollowing_option("hollowing_enable");
    return opt != nullptr && opt->getBool();
}

GLGizmoDrainHoles::HollowSettings GLGizmoDrainHoles::hollow_settings() const
{
    const auto value = [this](const char *key, double fallback) {
        const ConfigOption *opt = hollowing_option(key);
        return opt != nullptr ? opt->getFloat() : fallback;
    };
    return {value("hollowing_min_thickness", 3.), value("hollowing_quality", 0.5), value("hollowing_closing_distance", 2.)};
}

void GLGizmoDrainHoles::set_object_option(const std::string &key, ConfigOption *value)
{
    std::unique_ptr<ConfigOption> owned(value);
    ModelObject *mo = model_object();
    if (mo == nullptr)
        return;
    if (const ConfigOption *current = hollowing_option(key); current != nullptr && *current == *owned)
        return;
    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Change hollowing"));
    mo->config.set_key_value(key, owned.release());
    wxGetApp().obj_list()->update_and_show_object_settings_item();
    schedule_reslice();
}

// The hollow preview runs sla::generate_interior on the instance's mesh, as SLAPrint's hollowing step
// does, on a worker thread. The outer mesh and the interior are kept in world coordinates; a clipper
// cuts both, so the section shows the wall the slicer leaves.
void GLGizmoDrainHoles::start_hollow_preview()
{
    stop_hollow_preview();
    const ModelObject *mo   = model_object();
    const int          inst = m_c->selection_info()->get_active_instance();
    if (mo == nullptr || inst < 0 || size_t(inst) >= mo->instances.size())
        return;

    TriangleMesh mesh = mo->raw_mesh();
    mesh.transform(mo->instances[size_t(inst)]->get_matrix(), true);
    m_outer_mesh       = mesh.its;
    m_interior_mesh    = {};
    m_interior_model.reset();
    m_preview_settings = hollow_settings();
    m_preview_trafo    = mo->instances[size_t(inst)]->get_matrix();
    m_preview_mo_id    = mo->id();
    m_hollow_clipper.reset();
    m_hollow_ready     = false;

    sla::HollowingConfig cfg;
    cfg.min_thickness    = m_preview_settings.thickness;
    cfg.quality          = m_preview_settings.quality;
    cfg.closing_distance = m_preview_settings.closing_distance;

    m_cancel  = false;
    m_running = true;
    m_worker  = std::thread([this, mesh = std::move(mesh), cfg]() {
        std::optional<indexed_triangle_set> result;
        try {
            sla::JobController ctl;
            ctl.stopcondition = [this]() { return m_cancel.load(); };
            sla::InteriorPtr interior = sla::generate_interior(mesh, cfg, ctl);
            if (!m_cancel)
                result = interior ? sla::get_mesh(*interior) : indexed_triangle_set{};
        } catch (const std::exception &) {
            // A failed preview shows no hollow.
            result = indexed_triangle_set{};
        }
        if (result) {
            std::lock_guard<std::mutex> lock(m_result_mutex);
            m_result = std::move(result);
        }
        m_running = false;
    });
    m_parent.schedule_extra_frame(100);
}

void GLGizmoDrainHoles::stop_hollow_preview()
{
    m_cancel = true;
    if (m_worker.joinable())
        m_worker.join();
    m_running = false;
    std::lock_guard<std::mutex> lock(m_result_mutex);
    m_result.reset();
}

void GLGizmoDrainHoles::update_hollow_preview()
{
    const ModelObject *mo   = model_object();
    const int          inst = m_c->selection_info()->get_active_instance();
    if (!m_show_hollow || mo == nullptr || inst < 0 || size_t(inst) >= mo->instances.size())
        return;
    if (!hollowing_enabled()) {
        m_show_hollow = false;
        stop_hollow_preview();
        m_hollow_clipper.reset();
        m_interior_model.reset();
        return;
    }
    // Restart when the object, its placement or the hollowing settings changed.
    if (m_preview_mo_id != mo->id() || !m_preview_trafo.isApprox(mo->instances[size_t(inst)]->get_matrix()) ||
        !(m_preview_settings == hollow_settings())) {
        start_hollow_preview();
        return;
    }
    if (m_running) {
        m_parent.schedule_extra_frame(100);
        return;
    }
    std::optional<indexed_triangle_set> result;
    {
        std::lock_guard<std::mutex> lock(m_result_mutex);
        result = std::move(m_result);
        m_result.reset();
    }
    if (!result)
        return;
    if (m_worker.joinable())
        m_worker.join();
    m_hollow_ready  = true;
    m_interior_mesh = std::move(*result);
    m_interior_model.reset();
    m_hollow_clipper.reset();
    if (m_interior_mesh.empty())
        return;
    m_interior_model.init_from(m_interior_mesh);
    // MeshClipper keeps pointers to the meshes and caches its cut, so a new interior needs a new clipper.
    m_hollow_clipper = std::make_unique<MeshClipper>();
    m_hollow_clipper->set_behaviour(true, 0.);
    m_hollow_clipper->set_mesh(m_outer_mesh);
    m_hollow_clipper->set_negative_mesh(m_interior_mesh);
}

void GLGizmoDrainHoles::on_render()
{
    ModelObject     *mo        = model_object();
    const Selection &selection = m_parent.get_selection();
    if (mo == nullptr)
        return;
    // Another object was selected: close the tool.
    if (m_state == On && (selection.get_object_idx() < 0 || mo != selection.get_model()->objects[size_t(selection.get_object_idx())] ||
                          m_c->selection_info()->get_active_instance() != selection.get_instance_idx())) {
        m_parent.post_event(SimpleEvent(EVT_GLCANVAS_RESETGIZMOS));
        return;
    }
    sync_selection();
    update_raycasters();
    update_hollow_preview();

    glsafe(::glEnable(GL_BLEND));
    glsafe(::glEnable(GL_DEPTH_TEST));
    render_hollow();
    render_holes();
    glsafe(::glDisable(GL_BLEND));
}

void GLGizmoDrainHoles::render_holes()
{
    const ModelObject *mo = model_object();
    if (mo == nullptr || mo->sla_drain_holes.empty())
        return;
    GLShaderProgram *shader = wxGetApp().get_shader("gouraud_light");
    if (shader == nullptr)
        return;
    shader->start_using();
    ScopeGuard guard([shader]() { shader->stop_using(); });

    const Camera      &camera      = wxGetApp().plater()->get_camera();
    const Transform3d &view_matrix = camera.get_view_matrix();
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    shader->set_uniform("emission_factor", 0.5f);

    for (size_t i = 0; i < mo->sla_drain_holes.size(); ++i) {
        const sla::DrainHole &hole   = mo->sla_drain_holes[i];
        const Transform3d     matrix = hole_matrix(hole);
        const bool            clipped = is_clipped(hole);
        if (i < m_grabbers.size() && m_grabbers[i].raycasters[0]) {
            m_grabbers[i].raycasters[0]->set_transform(matrix);
            m_grabbers[i].raycasters[0]->set_active(!clipped);
        }
        if (clipped)
            continue;
        m_cylinder.model.set_color(int(i) == m_hover_id ? HOLE_HOVER_COLOR :
                                   i < m_selected.size() && m_selected[i] ? HOLE_SELECTED_COLOR : HOLE_COLOR);
        shader->set_uniform("view_model_matrix", view_matrix * matrix);
        const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3) * matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
        shader->set_uniform("view_normal_matrix", view_normal_matrix);
        m_cylinder.model.render();
    }
}

void GLGizmoDrainHoles::render_hollow()
{
    const bool cut = m_c->object_clipper()->get_position() != 0.;
    if (!m_show_hollow || !m_hollow_clipper || !m_interior_model.is_initialized()) {
        m_c->object_clipper()->render_cut();
        return;
    }
    const Transform3d shift = Geometry::translation_transform(m_c->selection_info()->get_sla_shift() * Vec3d::UnitZ());

    // The section: the outer mesh minus the interior, so the wall shows as a ring.
    if (cut) {
        m_hollow_clipper->set_plane(*m_c->object_clipper()->get_clipping_plane());
        m_hollow_clipper->set_transformation(Geometry::Transformation(shift));
        m_hollow_clipper->set_limiting_plane(ClippingPlane(Vec3d::UnitZ(), -SINKING_Z_THRESHOLD));
        m_hollow_clipper->render_cut({0.25f, 0.25f, 0.25f, 1.f});
        m_hollow_clipper->render_contour({1.f, 1.f, 1.f, 1.f});
    }

    // The interior's surface, cut by the same plane as the model.
    GLShaderProgram *shader = wxGetApp().get_shader("gouraud");
    if (shader == nullptr)
        return;
    std::array<float, 4> clipping_plane = {0.f, 0.f, 1.f, FLT_MAX};
    if (cut) {
        const ClippingPlane *clp = m_c->object_clipper()->get_clipping_plane();
        // ObjectClipper's normal points to the side that is cut away.
        for (size_t i = 0; i < 3; ++i)
            clipping_plane[i] = -float(clp->get_data()[i]);
        clipping_plane[3] = float(clp->get_data()[3]);
    }
    shader->start_using();
    ScopeGuard guard([shader]() { shader->stop_using(); });
    const Camera      &camera      = wxGetApp().plater()->get_camera();
    const Transform3d &view_matrix = camera.get_view_matrix();
    shader->set_uniform("z_range", std::array<float, 2>{-FLT_MAX, FLT_MAX});
    shader->set_uniform("clipping_plane", clipping_plane);
    shader->set_uniform("use_color_clip_plane", false);
    shader->set_uniform("is_outline", false);
    shader->set_uniform("slope.actived", false);
    shader->set_uniform("print_volume.type", -1);
    shader->set_uniform("extruder_printable_heights", std::array<float, 3>{0.f, 0.f, 0.f});
    shader->set_uniform("shadow_intensity", 0.f);
    shader->set_uniform("translucent_filament", false);
    shader->set_uniform("use_environment_tex", false);
    shader->set_uniform("view_model_matrix", view_matrix * shift);
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    shader->set_uniform("volume_world_matrix", shift);
    shader->set_uniform("view_normal_matrix", Matrix3d(view_matrix.matrix().block(0, 0, 3, 3)));
    // The interior is seen from inside the cavity, from its back.
    const GLboolean cull_face = ::glIsEnabled(GL_CULL_FACE);
    glsafe(::glDisable(GL_CULL_FACE));
    m_interior_model.set_color(INTERIOR_COLOR);
    m_interior_model.render();
    if (cull_face == GL_TRUE)
        glsafe(::glEnable(GL_CULL_FACE));
}

void GLGizmoDrainHoles::on_render_input_window(float x, float y, float bottom_limit)
{
    ModelObject *mo = model_object();
    if (mo == nullptr)
        return;

    static float last_y = 0.f;
    static float last_h = 0.f;

    const float win_h = ImGui::GetWindowHeight();
    y                 = std::min(y, bottom_limit - win_h);
    GizmoImguiSetNextWIndowPos(x, y, ImGuiCond_Always, 0.f, 0.f);

    const float f_scale = m_parent.get_scale();
    ImGuiWrapper::push_toolbar_style(f_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.f, 4.f * f_scale));
    GizmoImguiBegin(get_name(), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

    const float           space_size     = m_imgui->get_style_scaling() * 8;
    std::vector<wxString> text_list      = {m_desc["hole_diameter"], m_desc["hole_depth"], m_desc["thickness"], m_desc["quality"],
                                            m_desc["closing"], m_desc["section"], m_desc["remove"]};
    const float           caption_size   = m_imgui->find_widest_text(text_list) + space_size + ImGui::GetStyle().WindowPadding.x;
    const float           list_width     = m_imgui->scaled(10.f) + ImGui::GetStyle().ScrollbarSize + 2 * f_scale;
    const float           slider_width   = list_width - space_size;
    const float           drag_left      = caption_size + slider_width + space_size;
    const float           icon_width     = m_imgui->get_slider_icon_size().x;
    const float           wrap_width     = drag_left + 1.5f * icon_width;

    if (last_h != win_h || last_y != y) {
        // Another frame puts the window where it fits.
        m_imgui->set_requires_extra_frame();
        last_h = win_h;
        last_y = y;
    }

    // A slider with its input box. Returns true once an edit of either ends.
    const auto slider = [&](const wxString &label, const std::string &id, float *value, float min, float max, const char *format, bool *edited) {
        ImGui::AlignTextToFramePadding();
        m_imgui->text(label);
        ImGui::SameLine(caption_size);
        ImGui::PushItemWidth(slider_width);
        m_imgui->bbl_slider_float_style("##" + id, value, min, max, format, 1.f, true);
        ImGui::PopItemWidth();
        bool done = m_imgui->get_last_slider_status().deactivated_after_edit;
        *edited   = m_imgui->get_last_slider_status().edited;
        ImGui::SameLine(drag_left);
        ImGui::PushItemWidth(1.5f * icon_width);
        *edited |= ImGui::BBLDragFloat(("##" + id + "_input").c_str(), value, 0.05f, min, max, format);
        done |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::PopItemWidth();
        *value = std::clamp(*value, min, max);
        return done;
    };

    // Hole size: applies to the selected holes and to the next hole placed. The holes follow the
    // slider; one snapshot keeps the size they had before.
    bool edited = false;
    bool done   = slider(m_desc["hole_diameter"], "hole_diameter", &m_hole_diameter, HOLE_DIAMETER_MIN, HOLE_DIAMETER_MAX, "%.1f", &edited);
    bool edited_depth = false;
    done |= slider(m_desc["hole_depth"], "hole_depth", &m_hole_depth, HOLE_DEPTH_MIN, HOLE_DEPTH_MAX, "%.1f", &edited_depth);
    if (edited || edited_depth) {
        if (!m_holes_before_resize)
            m_holes_before_resize = mo->sla_drain_holes;
        set_selected_size(m_hole_diameter, m_hole_depth);
    }
    if (done && m_holes_before_resize) {
        const sla::DrainHoles holes_after = mo->sla_drain_holes;
        if (holes_after != *m_holes_before_resize) {
            mo->sla_drain_holes = *m_holes_before_resize;
            {
                Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Change drain hole size"));
                mo->sla_drain_holes = holes_after;
            }
            schedule_reslice();
        }
        m_holes_before_resize.reset();
    }

    ImGui::AlignTextToFramePadding();
    m_imgui->text(m_desc["remove"]);
    ImGui::SameLine(caption_size);
    const bool any_selected = std::any_of(m_selected.begin(), m_selected.end(), [](bool s) { return s; });
    m_imgui->disabled_begin(!any_selected);
    if (m_imgui->button(m_desc["remove_selected"]))
        delete_selected_holes();
    m_imgui->disabled_end();
    ImGui::SameLine();
    m_imgui->disabled_begin(mo->sla_drain_holes.empty());
    if (m_imgui->button(m_desc["remove_all"])) {
        std::fill(m_selected.begin(), m_selected.end(), true);
        delete_selected_holes();
    }
    m_imgui->disabled_end();

    ImGui::Separator();

    // Hollowing: the object's own settings, as in its settings list.
    bool hollow = hollowing_enabled();
    if (m_imgui->bbl_checkbox(m_desc["hollow"], hollow)) {
        set_object_option("hollowing_enable", new ConfigOptionBool(hollow));
        if (!hollow)
            m_show_hollow = false;
    }
    m_imgui->disabled_begin(!hollow);
    bool settings_edited = false;
    if (slider(m_desc["thickness"], "thickness", &m_thickness, 1.f, 10.f, "%.1f", &settings_edited))
        set_object_option("hollowing_min_thickness", new ConfigOptionFloat(m_thickness));
    if (slider(m_desc["quality"], "quality", &m_quality, 0.f, 1.f, "%.2f", &settings_edited))
        set_object_option("hollowing_quality", new ConfigOptionFloat(m_quality));
    if (slider(m_desc["closing"], "closing", &m_closing_distance, 0.f, 10.f, "%.1f", &settings_edited))
        set_object_option("hollowing_closing_distance", new ConfigOptionFloat(m_closing_distance));

    bool show_hollow = m_show_hollow;
    if (m_imgui->bbl_checkbox(m_desc["show_hollow"], show_hollow)) {
        m_show_hollow = show_hollow;
        if (m_show_hollow) {
            start_hollow_preview();
            // The hollow is inside: cut the model open.
            if (!m_parent.is_section_view_active())
                m_parent.set_section_view_ratio(0.5);
        } else {
            stop_hollow_preview();
            m_hollow_clipper.reset();
            m_interior_mesh = {};
            m_interior_model.reset();
        }
    }
    m_imgui->disabled_end();
    if (m_show_hollow && m_running) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGuiWrapper::COL_WARNING);
        m_imgui->text(m_desc["computing"]);
        ImGui::PopStyleColor();
    } else if (m_show_hollow && m_hollow_ready && m_interior_mesh.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGuiWrapper::COL_WARNING);
        m_imgui->text_wrapped(m_desc["no_hollow"], wrap_width);
        ImGui::PopStyleColor();
    }
    if (!hollow) {
        m_imgui->text_wrapped(m_desc["solid"], wrap_width);
    }

    float section = float(m_parent.get_section_view_ratio());
    bool  section_edited = false;
    slider(m_desc["section"], "section", &section, 0.f, 1.f, "%.2f", &section_edited);
    if (section_edited)
        m_parent.set_section_view_ratio(double(section));

    ImGui::Separator();
    GLGizmoUtils::render_tooltip_button(m_imgui, m_parent, m_shortcuts, x, y);
    ImGui::SameLine();
    GLGizmoUtils::begin_right_aligned_buttons({_L("Done")});
    if (m_imgui->button(_L("Done")))
        m_parent.reset_all_gizmos();

    GizmoImguiEnd();
    ImGui::PopStyleVar(1);
    ImGuiWrapper::pop_toolbar_style();
}

}} // namespace Slic3r::GUI
