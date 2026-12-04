#pragma once

#include "GLModel.hpp"

#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"

#include <memory>
#include <utility>
#include <vector>

namespace Slic3r {

class Print;

namespace GUI {

// The supports a Print generated, drawn as translucent 3D bodies in the Prepare view before the full slice
// (Plater::preview_supports()). The geometry is copied out of the print's support layers once, on the UI thread,
// so drawing never reads the Print the background worker may be changing.
class SupportPreview
{
public:
    // Copies the support layers of every object of `print` (with each instance's shift). Call on the UI thread
    // while the background process is idle. Returns false, and holds nothing, if the print has no support.
    bool build(const Print &print);
    void clear();
    bool empty() const { return m_models.empty(); }

    // True if `print` no longer matches what was built: another print (plate), objects added or removed, an
    // instance moved, or the support step invalidated. The UI thread calls this after Print::apply().
    bool is_stale(const Print &print) const;

    void render(const Transform3d &view_matrix, const Transform3d &projection_matrix);

private:
    struct Source
    {
        ObjectID object_id;
        Points   instance_shifts;
    };

    const Print                          *m_print { nullptr };
    std::vector<Source>                   m_sources;
    std::vector<std::unique_ptr<GLModel>> m_models;
};

} // namespace GUI
} // namespace Slic3r
