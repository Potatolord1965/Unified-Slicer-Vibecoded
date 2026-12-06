#pragma once

#include "GLModel.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace Slic3r {

class Print;

namespace GUI {

// The supports a Print generated, drawn as translucent 3D bodies in the Prepare view before the full slice
// (Plater::preview_supports()), split into clusters the person can remove, plus the edit mode of the support
// editor. The geometry is copied out of the print's support layers once, on the UI thread, so drawing and
// picking never read the Print the background worker may be changing.
class SupportPreview
{
public:
    enum class EditMode { None, Remove, Add };

    // A connected body of support (a column, or a whole tree) under one instance, in world coordinates.
    struct Cluster
    {
        ObjectID                                model_object_id;
        ObjectID                                model_instance_id;
        BoundingBoxf3                           box;
        // Top of each support layer the cluster has, with its footprint there (scaled XY).
        std::vector<std::pair<double, ExPolygons>> slices;
        std::unique_ptr<GLModel>                model;
    };

    // Copies the support layers of every object of `print`, split into clusters, for each instance. Call on the
    // UI thread while the background process is idle. Returns false, and holds no geometry, if the print has no
    // support. The edit mode is kept.
    bool build(const Print &print);
    // Drops the geometry; the edit mode is kept, so editing continues once the supports are rebuilt.
    void clear();
    bool empty() const { return m_clusters.empty(); }

    // True if `print` no longer matches what was built: another print (plate), objects added or removed, an
    // instance moved, or the support step invalidated. The UI thread calls this after Print::apply().
    bool is_stale(const Print &print) const;

    EditMode edit_mode() const { return m_edit_mode; }
    void     set_edit_mode(EditMode mode);
    // Side of the box an added support covers, in mm.
    float    add_size() const { return m_add_size; }
    void     set_add_size(float size) { m_add_size = size; }

    // The cluster the ray from `origin` along `direction` (world coordinates) meets first, or -1.
    int            hit(const Vec3d &origin, const Vec3d &direction) const;
    const Cluster &cluster(int idx) const { return m_clusters[size_t(idx)]; }
    // Returns true if the hovered cluster changed.
    bool           set_hovered(int idx);
    int            hovered() const { return m_hovered; }

    void render(const Transform3d &view_matrix, const Transform3d &projection_matrix);

private:
    struct Source
    {
        ObjectID object_id;
        Points   instance_shifts;
    };

    const Print          *m_print { nullptr };
    std::vector<Source>   m_sources;
    std::vector<Cluster>  m_clusters;
    int                   m_hovered { -1 };
    EditMode              m_edit_mode { EditMode::None };
    float                 m_add_size { 4.f };
};

} // namespace GUI
} // namespace Slic3r
