#pragma once

#include "GLModel.hpp"

#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Support/SupportSegments.hpp"

#include <cstddef>
#include <memory>
#include <vector>

namespace Slic3r {

class Print;

namespace GUI {

// The supports a Print generated, drawn as solid 3D bodies in the Prepare view before the full slice
// (Plater::preview_supports()) and split into segments the person can remove: a tree branch between two forks,
// or a column of normal support. Also holds the support editor's mode. The geometry is copied out of the
// print's support layers once, on the UI thread, so drawing and picking never read the Print the background
// worker may be changing.
class SupportPreview
{
public:
    enum class EditMode { None, Remove, Add };

    // What removing a segment records on its object (see Support/SupportSegments.hpp).
    struct Removal
    {
        ObjectID           model_object_id;
        Transform3d        trafo { Transform3d::Identity() };
        SupportRemovalSeed seed;
    };

    // Copies the support of every object of `print`, for each instance. Call on the UI thread while the
    // background process is idle. Returns false, and holds no geometry, if the print has no support. The edit
    // mode is kept.
    bool build(const Print &print);
    // Drops the geometry; the edit mode is kept, so editing continues once the supports are rebuilt.
    void clear();
    bool empty() const { return m_segments.empty(); }

    // True if `print` no longer matches what was built: another print (plate), objects added or removed, an
    // instance moved, or the support step invalidated. The UI thread calls this after Print::apply().
    bool is_stale(const Print &print) const;

    EditMode edit_mode() const { return m_edit_mode; }
    void     set_edit_mode(EditMode mode);
    // Diameter of the area an added support covers, in mm.
    float    add_size() const { return m_add_size; }
    void     set_add_size(float size) { m_add_size = size; }

    // The segment the ray from `origin` along `direction` (world coordinates) meets first, or -1.
    int     hit(const Vec3d &origin, const Vec3d &direction) const;
    // Hovering a segment highlights everything removing it removes. Returns true if that changed.
    bool    set_hovered(int segment);
    int     hovered() const { return m_hovered; }
    Removal removal_of(int segment) const;
    // World point `point` in the print coordinates of object `model_object_id` (x, y in mm, print Z), once per
    // instance, with the trafo its removals are recorded under. Empty if the object has no support shown.
    std::vector<Vec3d> print_points(ObjectID model_object_id, const Vec3d &point, Transform3d &trafo) const;

    void render(const Transform3d &view_matrix, const Transform3d &projection_matrix);

private:
    struct ObjectSupport
    {
        ObjectID           print_object_id;
        ObjectID           model_object_id;
        Transform3d        trafo { Transform3d::Identity() };
        Points             instance_shifts;
        // Prepare draws the model on the bed, also when a raft lifts it in the print.
        double             z_shift { 0. };
        SupportIslandGraph graph;
    };
    // One segment of one object's support under one instance.
    struct Segment
    {
        size_t                   object { 0 };
        size_t                   instance { 0 };
        size_t                   segment { 0 };
        std::unique_ptr<GLModel> model;
    };

    const Print               *m_print { nullptr };
    std::vector<ObjectSupport> m_objects;
    std::vector<Segment>       m_segments;
    std::vector<bool>          m_highlighted;
    int                        m_hovered { -1 };
    EditMode                   m_edit_mode { EditMode::None };
    float                      m_add_size { 4.f };
};

} // namespace GUI
} // namespace Slic3r
