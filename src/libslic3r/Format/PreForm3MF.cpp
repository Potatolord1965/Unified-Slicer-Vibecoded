#include "PreForm3MF.hpp"

#include <cstddef>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <string>

#include "SLAArchiveFormats.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Zipper.hpp"

namespace Slic3r {

std::unique_ptr<sla::RasterBase> PreForm3MFArchive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder PreForm3MFArchive::get_encoder() const { return sla::PNGRasterEncoder{}; }

void PreForm3MFArchive::export_print(const std::string &fname, const SLAPrint &print, const ThumbnailsList &, const std::string &)
{
    std::ostringstream model;
    model.imbue(std::locale::classic());
    model << std::setprecision(std::numeric_limits<float>::max_digits10);
    model << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
             "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">\n"
             " <resources>\n";
    size_t id = 0;
    for (const SLAPrintObject *po : print.objects()) {
        const ModelObject *mo = po->model_object();
        for (const SLAPrintObject::Instance &inst : po->instances()) {
            const ModelInstance *mi = nullptr;
            for (const ModelInstance *candidate : mo->instances)
                if (candidate->id() == inst.instance_id)
                    mi = candidate;
            if (mi == nullptr)
                continue;
            TriangleMesh mesh = mo->raw_mesh();
            // A mirroring instance turns the faces inside out unless their winding is fixed.
            mesh.transform(mi->get_matrix(), true);
            // Placed as on its plate, which the plater's scene shows at the plate's origin.
            const Vec3d &origin = print.plate_origin();
            mesh.translate(-float(origin.x()), -float(origin.y()), 0.f);
            const indexed_triangle_set &its = mesh.its;
            if (its.indices.empty())
                continue;
            model << "  <object id=\"" << ++id << "\" type=\"model\" name=\"" << xml_escape_double_quotes_attribute_value(mo->name) << "\">\n"
                  << "   <mesh>\n    <vertices>\n";
            for (const stl_vertex &v : its.vertices)
                model << "     <vertex x=\"" << v.x() << "\" y=\"" << v.y() << "\" z=\"" << v.z() << "\"/>\n";
            model << "    </vertices>\n    <triangles>\n";
            for (const stl_triangle_vertex_indices &t : its.indices)
                model << "     <triangle v1=\"" << t[0] << "\" v2=\"" << t[1] << "\" v3=\"" << t[2] << "\"/>\n";
            model << "    </triangles>\n   </mesh>\n  </object>\n";
        }
    }
    if (id == 0)
        throw Slic3r::RuntimeError(_u8L("There is nothing on the plate to open in PreForm."));
    model << " </resources>\n <build>\n";
    for (size_t i = 1; i <= id; ++i)
        model << "  <item objectid=\"" << i << "\"/>\n";
    model << " </build>\n</model>\n";

    Zipper zipper(fname);
    zipper.add_entry("[Content_Types].xml");
    zipper << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
              " <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
              " <Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>\n"
              "</Types>\n";
    zipper.add_entry("_rels/.rels");
    zipper << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
              " <Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n"
              "</Relationships>\n";
    zipper.add_entry("3D/3dmodel.model");
    zipper << model.str();
    zipper.finalize();
}

} // namespace Slic3r
