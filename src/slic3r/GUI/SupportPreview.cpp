#include <glad/gl.h>

#include "SupportPreview.hpp"

#include "3DScene.hpp"
#include "GLModel.hpp"
#include "GLShader.hpp"
#include "GUI_App.hpp"

#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/libslic3r.h"

#include <Eigen/Core>
#include <memory>
#include <utility>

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

} // namespace

bool SupportPreview::build(const Print &print)
{
    this->clear();
    for (const PrintObject *object : print.objects()) {
        m_sources.push_back({ object->id(), instance_shifts(*object) });
        if (object->support_layers().empty())
            continue;
        for (const Point &shift : m_sources.back().instance_shifts) {
            GLModel::Geometry geometry;
            geometry.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3N3 };
            for (const SupportLayer *layer : object->support_layers())
                for (const ExtrusionEntity *entity : layer->support_fills.entities)
                    _3DScene::extrusionentity_to_verts(entity, float(layer->print_z), shift, geometry);
            if (geometry.is_empty())
                continue;
            auto model = std::make_unique<GLModel>();
            model->init_from(std::move(geometry));
            m_models.emplace_back(std::move(model));
        }
    }
    if (m_models.empty()) {
        this->clear();
        return false;
    }
    m_print = &print;
    return true;
}

void SupportPreview::clear()
{
    m_print = nullptr;
    m_sources.clear();
    m_models.clear();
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

void SupportPreview::render(const Transform3d &view_matrix, const Transform3d &projection_matrix)
{
    if (m_models.empty())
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
    // Support green, as the paint gizmo's support preview, but lighter so the model stays readable through it.
    for (const std::unique_ptr<GLModel> &model : m_models) {
        model->set_color({ 0.f, 0.7f, 0.f, 0.6f });
        model->render();
    }
    shader->stop_using();
    glsafe(::glDisable(GL_BLEND));
}

} // namespace GUI
} // namespace Slic3r
