#pragma once

#include "GLGizmoBase.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/SLA/Hollowing.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/MeshUtils.hpp"

#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wx/event.h>
#include <wx/string.h>

namespace Slic3r {

class ModelObject;

namespace GUI {

enum class CommonGizmosDataID;
enum class SLAGizmoEventType : unsigned char;

// Resin: places, moves and deletes the drain holes of a model by hand
// (ModelObject::sla_drain_holes), and previews the hollow the slicer cuts out
// of it with the object's hollowing settings.
class GLGizmoDrainHoles : public GLGizmoBase
{
public:
    GLGizmoDrainHoles(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id);
    ~GLGizmoDrainHoles() override;

    bool on_mouse(const wxMouseEvent &mouse_event) override;
    bool gizmo_event(SLAGizmoEventType action, const Vec2d &mouse_position, bool shift_down, bool alt_down, bool control_down);
    void data_changed(bool is_serializing) override;
    void delete_selected_holes();

    bool wants_enter_leave_snapshots() const override { return true; }
    std::string get_gizmo_entering_text() const override { return _u8L("Entering Drain holes"); }
    std::string get_gizmo_leaving_text() const override { return _u8L("Leaving Drain holes"); }

protected:
    bool on_init() override;
    std::string on_get_name() const override;
    bool on_is_activable() const override;
    bool on_is_selectable() const override;
    CommonGizmosDataID on_get_requirements() const override;
    void on_set_state() override;
    void on_set_hover_id() override;
    void on_start_dragging() override;
    void on_dragging(const UpdateData &data) override;
    void on_stop_dragging() override;
    void on_render() override;
    void on_render_input_window(float x, float y, float bottom_limit) override;
    void on_register_raycasters_for_picking() override;
    void on_unregister_raycasters_for_picking() override;

private:
    struct Hit
    {
        Vec3f pos;    // on the surface, object coordinates
        Vec3f normal; // out of the surface, object coordinates
    };

    // The interior the slicer would cut out, for the preview. Computed on a worker thread.
    struct HollowSettings
    {
        double thickness        = 0.;
        double quality          = 0.;
        double closing_distance = 0.;
        bool   operator==(const HollowSettings &rhs) const
        {
            return thickness == rhs.thickness && quality == rhs.quality && closing_distance == rhs.closing_distance;
        }
    };

    ModelObject *model_object() const;
    // Object to world, the resin elevation included.
    Transform3d  instance_matrix() const;
    std::optional<Hit> unproject(const Vec2d &mouse_pos) const;
    Transform3d  hole_matrix(const sla::DrainHole &hole) const;
    bool         is_clipped(const sla::DrainHole &hole) const;

    void select_hole(int idx, bool add);
    void sync_selection();
    void update_raycasters();
    void schedule_reslice();
    void set_selected_size(float diameter, float depth);

    // Hollowing settings of the selected object: its own, else the resin print profile's.
    const ConfigOption *hollowing_option(const std::string &key) const;
    bool                hollowing_enabled() const;
    HollowSettings      hollow_settings() const;
    void                set_object_option(const std::string &key, ConfigOption *value);

    void start_hollow_preview();
    void stop_hollow_preview();
    void update_hollow_preview();
    void render_holes();
    void render_hollow();

    std::vector<bool> m_selected;
    float             m_hole_diameter = 3.f;
    float             m_hole_depth    = 6.f;
    // The holes before a size slider edit, for its undo snapshot.
    std::optional<sla::DrainHoles> m_holes_before_resize;
    std::optional<sla::DrainHole>  m_hole_before_drag;
    bool              m_dragging_moved = false;
    bool              m_wait_for_up_event = false; // a hole was placed and the button is still down
    ObjectID          m_old_mo_id;
    EState            m_old_state = Off;

    float m_thickness        = 3.f;
    float m_quality          = 0.5f;
    float m_closing_distance = 2.f;

    PickingModel m_cylinder;

    bool                 m_show_hollow  = false;
    bool                 m_hollow_ready = false; // the worker's last result was taken
    // Preview state, read and written on the UI thread only.
    HollowSettings       m_preview_settings;
    Transform3d          m_preview_trafo = Transform3d::Identity();
    ObjectID             m_preview_mo_id;
    indexed_triangle_set m_outer_mesh;     // world coordinates, without the resin elevation
    indexed_triangle_set m_interior_mesh;  // the same
    GLModel              m_interior_model;
    std::unique_ptr<MeshClipper> m_hollow_clipper; // cuts the outer mesh minus the interior
    // Worker.
    std::thread          m_worker;
    std::atomic<bool>    m_cancel{false};
    std::atomic<bool>    m_running{false};
    std::mutex           m_result_mutex;
    std::optional<indexed_triangle_set> m_result;

    std::map<std::string, wxString>              m_desc;
    std::vector<std::pair<wxString, wxString>>   m_shortcuts;
};

} // namespace GUI
} // namespace Slic3r
