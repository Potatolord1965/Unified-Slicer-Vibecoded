// The layout and the default values follow UVtools' AnycubicZipFile.cs (Copyright (c) Tiago Conceição, sn4k3;
// AGPLv3).
#include "AnycubicZip.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <miniz.h>
#include "nlohmann/json.hpp"

#include "AnycubicSLA.hpp"
#include "SLAArchiveFormats.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLA/RasterBase.hpp"
#include "libslic3r/SLAPrint.hpp"
#include "libslic3r/Zipper.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r_version.h"

namespace Slic3r {

namespace {

using json = nlohmann::ordered_json;

// The previews: the printer's list, the second list and the cloud picture.
constexpr unsigned int PREVIEW_SIZES[3][2] = {{224, 168}, {336, 252}, {800, 600}};
constexpr char         DEFAULT_RESIN[]     = "default_resin";

struct AnycubicZipRasterEncoder
{
    sla::EncodedRaster operator()(const void *ptr, size_t w, size_t h, size_t num_components)
    {
        return sla::EncodedRaster(anycubic_encode_layer(static_cast<const uint8_t *>(ptr), w * h * num_components), "pw0Img");
    }
};

// value rounded to the given decimals, so the JSON holds 0.28 rather than the float's 0.2800000011920929.
double num(double value, int decimals = 4)
{
    const double scale = std::pow(10., decimals);
    return std::round(value * scale) / scale;
}

// A lift stage: its height and its lift and retract speeds in mm/s.
json stage(double height, double up_speed, double down_speed)
{
    return json{{"height", num(height)}, {"up_speed", num(up_speed)}, {"down_speed", num(down_speed)}};
}

// A resin entry of the machine settings: UVtools' defaults, or the print's exposure and motion when s is given.
json resin(const MSLAPrintSettings *s)
{
    json temperature_coefficients = json::array();
    for (const auto &[t, x, y] : {std::array<double, 3>{10, 184.27, 1675.80}, std::array<double, 3>{25, 197.78, 1803.20},
                                  std::array<double, 3>{35, 161.19, 1417.30}, std::array<double, 3>{45, 167.31, 1480.90},
                                  std::array<double, 3>{55, 166.76, 1474.10}})
        temperature_coefficients.push_back({{"temperature", t}, {"x_coefficient", x}, {"y_compensation", y}});

    json multi_state = {{"bott_0", stage(5, 2, 3)}, {"bott_1", stage(4, 3, 3)}, {"normal_0", stage(3, 2, 2)}, {"normal_1", stage(5, 6, 6)}};
    json slice_para  = {{"anti_count", 1},
                        {"blur_level", 0},
                        {"bott_layers", 4},
                        {"bott_off_time", 0},
                        {"bott_time", 30},
                        {"bott_wait_before_lift", 0},
                        {"bott_time_dual", 30},
                        {"exposure_time", 3},
                        {"wait_before_lift", 0},
                        {"gray_level", 0},
                        {"off_time", 0.5},
                        {"use_indivi_layerpara", 0},
                        {"use_random_erode", 0},
                        {"zthick", 0.05},
                        {"zup_height", 6},
                        {"zup_speed", 6},
                        {"zdown_speed", 6},
                        {"bott_wait_after_lift", 0},
                        {"wait_after_lift", 0}};
    bool two_stage = false;
    if (s != nullptr) {
        // Speeds are stored in mm/s. An unused second stage keeps the first stage's speeds, never zero.
        for (const bool bottom : {true, false}) {
            const double lift_speed    = s->lift1_speed(bottom) / 60.;
            const double retract_speed = s->retract_speed / 60.;
            const double lift2_speed   = s->lift2(bottom) > 0.f ? s->lift2_speed_of(bottom) / 60. : lift_speed;
            const double retract2      = s->retract2(bottom) > 0.f ? s->retract2_speed / 60. : retract_speed;
            multi_state[bottom ? "bott_0" : "normal_0"] = stage(s->lift1(bottom), lift_speed, retract_speed);
            multi_state[bottom ? "bott_1" : "normal_1"] = stage(s->lift2(bottom), lift2_speed, retract2);
            two_stage = two_stage || s->lift2(bottom) > 0.f || s->retract2(bottom) > 0.f;
        }
        slice_para["bott_layers"]           = s->bottom_layers;
        slice_para["bott_off_time"]         = num(s->wait_before_exposure, 2);
        slice_para["bott_time"]             = num(s->bottom_exposure_s, 2);
        slice_para["bott_wait_before_lift"] = num(s->wait_after_exposure, 2);
        slice_para["bott_time_dual"]        = num(s->bottom_exposure_s, 2);
        slice_para["exposure_time"]         = num(s->exposure_s, 2);
        slice_para["wait_before_lift"]      = num(s->wait_after_exposure, 2);
        slice_para["off_time"]              = num(s->wait_before_exposure, 2);
        slice_para["zthick"]                = num(s->layer_height_mm, 3);
        slice_para["zup_height"]            = num(s->lift1(false) + s->lift2(false), 3);
        slice_para["zup_speed"]             = num(s->lift1_speed(false) / 60.);
        slice_para["zdown_speed"]           = num(s->retract_speed / 60.);
        slice_para["bott_wait_after_lift"]  = num(s->wait_after_lift, 2);
        slice_para["wait_after_lift"]       = num(s->wait_after_lift, 2);
    }

    return json{{"version", "2"},
                {"property",
                 {{"version", "3"},
                  {"code", "10"},
                  {"currency", "€"},
                  {"price", 25},
                  {"type", "Standard resin"},
                  {"volume", 1000},
                  {"subfunc_code", 0},
                  {"density", 1.2},
                  {"target_temperature", 25},
                  {"film_name", "NFEP"},
                  {"name", DEFAULT_RESIN}}},
                {"depth_penetration_curve",
                 {{"zthick_min", 0.01},
                  {"zthick_max", 0.2},
                  {"light_intensity", 9000},
                  {"safety_coefficient", 1.6},
                  {"current_tempcurve_selector", 0},
                  {"temperature_coefficients", temperature_coefficients}}},
                {"slice_extpara",
                 {{"version", "3"},
                  {"multi_state_used", two_stage ? 1 : 0},
                  {"transition_layercount", 0},
                  {"transition_type", 0},
                  {"multi_state_paras", multi_state},
                  {"exposure_compensate", 0},
                  {"intelli_mode", 0},
                  {"max_acceleration", 2.0},
                  {"separate_support_exposure_delayed", 0},
                  {"material_scale_coeffs", json::array()},
                  {"material_scale_coeffs_mode", 0},
                  {"material_scale_xyz", {{"x", 1}, {"y", 1}, {"z", 1}}}}},
                {"slicepara", slice_para}};
}

json machine_settings(const std::string &name, const std::string &suffix, const MSLAPrintSettings &s)
{
    std::string picture = name;
    picture.erase(std::remove(picture.begin(), picture.end(), ' '), picture.end());
    const json color = json::array({0.0, 0.28, 0.39});
    return json{{"version", "3"},
                {"machine_type",
                 {{"version", "3"},
                  {"name", name},
                  {"key_suffix", suffix},
                  {"key_image_format", "pwszImg"},
                  {"res_x", s.res_x},
                  {"res_y", s.res_y},
                  {"xy_pixel", num(s.display_width_mm / float(s.res_x) * 1000.)},
                  {"xy_pixel_y", num(s.display_height_mm / float(s.res_y) * 1000.)},
                  {"rotate_z", 0},
                  {"max_samples", 16},
                  {"property", 119},
                  {"print_xsize", num(s.display_width_mm, 3)},
                  {"print_ysize", num(s.display_height_mm, 3)},
                  {"print_zsize", num(s.machine_z_mm, 3)},
                  {"max_file_version", 518},
                  {"prev_back_color", color},
                  {"prev_model_color", json::array({0.80, 0.80, 0.80})},
                  {"prev_supports_color", json::array({0.07, 0.93, 0.93})},
                  {"prev_image_size", json::array({PREVIEW_SIZES[0][0], PREVIEW_SIZES[0][1]})},
                  {"child_screen", json::array({{{"x", 0}, {"y", 0}, {"width", s.res_x}, {"height", s.res_y}}})},
                  {"prev2_back_color", json::array({0.08, 0.11, 0.16})},
                  {"prev2_image_size", json::array({PREVIEW_SIZES[1][0], PREVIEW_SIZES[1][1]})},
                  {"raster_segments_capacity", 0},
                  {"raster_antialiasing", 8},
                  {"cloudprev_back_color", color},
                  {"cloudprev_imag_size", json::array({PREVIEW_SIZES[2][0], PREVIEW_SIZES[2][1]})},
                  {"print_platform_zheights", json::array({0})}}},
                {"machine_extern",
                 {{"version", "3"},
                  {"alias", name},
                  {"picture", picture + ".png"},
                  {"cloud_property", 0},
                  {"device_cn_code", ""},
                  {"factory_resins", json::array({resin(nullptr)})},
                  {"user_resins", json::array({resin(&s)})},
                  {"active_resins", json::array({DEFAULT_RESIN})},
                  {"firmware_calc_print_time", 1},
                  {"firmware_calc_print_time_paras",
                   {{"version", "2"},
                    {"MACHINE_AXIS_STEPS_PER_UNIT", json::array({100, 100, 3200, 94})},
                    {"MACHINE_BLOCK_BUFFER_SIZE", 32},
                    {"MACHINE_DEFAULT_ACCELERATION", 1000},
                    {"MACHINE_DEFAULT_MINSEGMENTTIME", 20000},
                    {"MACHINE_DEFAULT_XYJERK", 20},
                    {"MACHINE_DEFAULT_ZJERK", 0.2},
                    {"MACHINE_GENERATE_FRAME_TIME", 450},
                    {"MACHINE_MAX_ACCELERATION", json::array({1000, 1000, 160, 1000})},
                    {"MACHINE_MAX_FEEDRATE", json::array({200, 200, 20, 45})},
                    {"MACHINE_MAX_STEP_FREQUENCY", 256000},
                    {"MACHINE_MINIMUM_PLANNER_SPEED", 0.5},
                    {"MACHINE_NOR_LAYER_DOWN_HEIGHT_DIV", 0.25},
                    {"MACHINE_NOR_LAYER_DOWN_SPEED_DIV", 0.5},
                    {"MACHINE_NOR_LAYER_UP_HEIGHT_DIV", 0.25},
                    {"MACHINE_NOR_LAYER_UP_SPEED_DIV", 0.5},
                    {"MACHINE_STEP_MUL", 1},
                    {"MACHINE_TIME_COMPENSATE", 0},
                    {"MACHINE_TIM_PRES", 30},
                    {"MACHINE_TIM_RCC_CLK", 60},
                    {"FUNCTION", 1},
                    {"MACHINE_MODE_ACCELERATION", json::array({0, 0, 0, 0})},
                    {"LAYER_COMPENSATE", json::array({0, 0, 0, 0})},
                    {"HEIGHT_COMPENSATE", json::array({0, 0, 0, 0})},
                    {"TIMES_COMPENSATE", json::array({0, 0, 0, 0})}}},
                  {"firmware_calc_exp_time_paras",
                   {{"precision_range_branch", json::array({0, 5, 25})},
                    {"precision_per_volume", 5},
                    {"precision_coeff_value", json::array({0.024, 0.010, -0.200})},
                    {"energy_coeff", 0},
                    {"machine_exposure_ton", 0.40}}}}}};
}

std::string software_os()
{
#if defined(_WIN32)
    return "win-x64";
#elif defined(__APPLE__)
    return "osx";
#else
    return "linux-x64";
#endif
}

void add_json(Zipper &zipper, const std::string &name, const json &j)
{
    const std::string text = j.dump(2);
    zipper.add_entry(name, text.data(), text.size());
}

// Rounds to the 3 decimals UVtools keeps for heights.
float round_height(float h) { return float(num(h, 3)); }

} // namespace

bool anycubic_layer_bounds(const uint8_t *data, size_t size, size_t w, size_t &x0, size_t &y0, size_t &x1, size_t &y1)
{
    bool   lit   = false;
    size_t pixel = 0;
    for (size_t i = 0; i < size; ++i) {
        const uint8_t color = data[i] & 0xF0;
        size_t        len   = data[i] & 0x0F;
        if (color == 0 || color == 0xF0)
            len = (len << 8) | (i + 1 < size ? data[++i] : 0);
        if (color != 0 && len > 0) {
            const size_t first = pixel, last = pixel + len - 1;
            const size_t fy = first / w, ly = last / w;
            const size_t fx = fy == ly ? first % w : 0, lx = fy == ly ? last % w : w - 1;
            if (!lit) {
                x0 = fx, y0 = fy, x1 = lx, y1 = ly;
                lit = true;
            } else {
                x0 = std::min(x0, fx), x1 = std::max(x1, lx);
                y0 = std::min(y0, fy), y1 = std::max(y1, ly);
            }
        }
        pixel += len;
    }
    return lit;
}

std::unique_ptr<sla::RasterBase> AnycubicZipArchive::create_raster() const { return create_sla_display_raster(m_cfg); }

sla::RasterEncoder AnycubicZipArchive::get_encoder() const { return AnycubicZipRasterEncoder{}; }

void AnycubicZipArchive::apply(const SLAPrinterConfig &cfg)
{
    const auto diff = m_cfg.diff(cfg);
    if (!diff.empty()) {
        m_cfg.apply_only(cfg, diff);
        m_layers = {};
    }
}

Vec2ds AnycubicZipArchive::thumbnail_sizes() const
{
    Vec2ds sizes;
    for (const auto &size : PREVIEW_SIZES)
        sizes.emplace_back(size[0], size[1]);
    return sizes;
}

void AnycubicZipArchive::export_print(const std::string    &fname,
                                      const SLAPrint       &print,
                                      const ThumbnailsList &thumbnails,
                                      const std::string & /*projectname*/)
{
    const auto              layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings s           = msla_print_settings(print, layer_count);
    const auto             *model_opt   = print.full_print_config().option<ConfigOptionString>("printer_model");
    const std::string       machine     = model_opt != nullptr ? model_opt->value : std::string();
    const std::string       suffix      = sla_archive_extension(m_cfg.sla_archive_format.value).substr(1);
    const double            pixel_w     = s.display_width_mm / double(s.res_x);
    const double            pixel_h     = s.display_height_mm / double(s.res_y);
    const std::string       software    = std::string(SLIC3R_APP_NAME) + " " + SoftFever_VERSION;

    Zipper zipper(fname);
    for (size_t i = 0; i < std::size(PREVIEW_SIZES); ++i)
        for (const ThumbnailData &data : thumbnails) {
            if (!data.is_valid() || data.width != PREVIEW_SIZES[i][0] || data.height != PREVIEW_SIZES[i][1])
                continue;
            size_t png_size = 0;
            void  *png      = tdefl_write_image_to_png_file_in_memory_ex(data.pixels.data(), data.width, data.height, 4, &png_size,
                                                                         MZ_DEFAULT_LEVEL, 1);
            if (png != nullptr) {
                zipper.add_entry("preview_images/preview_" + std::to_string(i) + ".png", png, png_size);
                mz_free(png);
            }
            break;
        }

    add_json(zipper, "anycubic_photon_resins.pwsp", machine_settings(machine, suffix, s));

    // Each layer's height above the one below it, and the area and islands of its slices.
    std::vector<float>    thickness(layer_count), area(layer_count), max_area(layer_count);
    std::vector<uint32_t> objects(layer_count);
    for (uint32_t i = 0; i < layer_count; ++i) {
        thickness[i] = round_height(i == 0 ? s.layer_z(0) : s.layer_height_mm);
        if (i < print.print_layers().size())
            for (const ExPolygon &island : print.print_layers()[i].transformed_slices()) {
                const auto a = float(island.area() * SCALING_FACTOR * SCALING_FACTOR);
                area[i] += a;
                max_area[i] = std::max(max_area[i], a);
                ++objects[i];
            }
    }

    json  layers     = json::array();
    float min_height = 0.f;
    for (uint32_t i = 0; i < layer_count; ++i) {
        const bool bottom = s.is_bottom(i);
        layers.push_back({{"exposure_time", num(bottom ? s.bottom_exposure_s : s.exposure_s, 2)},
                          {"layer_index", i},
                          {"layer_minheight", num(round_height(min_height), 3)},
                          {"layer_thickness", num(thickness[i], 3)},
                          // Stage 1 only, as UVtools writes it; slicepara carries the summed two-stage lift.
                          {"zup_height", num(s.lift1(bottom), 3)},
                          {"zup_speed", num(s.lift1_speed(bottom) / 60.)}});
        min_height += thickness[i];
    }
    add_json(zipper, "layers_controller.conf", json{{"count", layer_count}, {"paras", layers}});

    add_json(zipper, "lcd_function.json",
             json{{"models_processed_info",
                   {{"models", json::array({{{"auto_support", 0},
                                             {"hollow", 0},
                                             {"makeronline_sourceid", -1},
                                             {"manual_support", 0},
                                             {"name", ""},
                                             {"punch", 0},
                                             {"source_from", 0}}})},
                    {"scene_models_from", 0},
                    {"slice_paras_process", 0},
                    {"software_version", software}}},
                  {"rerf_function",
                   {{"enable", false}, {"model_name", ""}, {"model_type", 1}, {"partition_exposure_array", json::array()}, {"partition_num", 0}}}});

    json estimate = {{"model_layers_count", layer_count},     {"cost", num(s.cost, 3)},
                     {"currency", "$"},                        {"print_time", s.print_time_s},
                     {"volume", num(s.volume_ml, 3)},          {"weight", num(s.weight_g, 3)}};
    json sub      = {{"model_layers_count", layer_count},     {"estimated_cost", estimate["cost"]},
                     {"estimated_cost_currency", "$"},         {"estimated_time", s.print_time_s},
                     {"estimated_volume", estimate["volume"]}, {"estimated_weight", estimate["weight"]}};
    estimate["sub_estimated_infos"] = json::array({sub});
    add_json(zipper, "print_info.json", estimate);

    add_json(zipper, "software_info.conf",
             json{{"mark", SLIC3R_APP_NAME}, {"opengl", "3.3-CoreProfile"}, {"os", software_os()}, {"version", SoftFever_VERSION}});

    // The layer images, and their lit bounds in mm from the display's centre for the scene.
    MSLABuffer scene_layers(false);
    float      sx0 = 0.f, sy0 = 0.f, sx1 = 0.f, sy1 = 0.f;
    bool       any = false;
    for (uint32_t i = 0; i < layer_count; ++i) {
        const auto *data = static_cast<const uint8_t *>(m_layers[i].data());
        zipper.add_entry("layer_images/layer_" + std::to_string(i) + ".pw0Img", data, m_layers[i].size());
        size_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        float  bx0 = 0.f, by0 = 0.f, bx1 = 0.f, by1 = 0.f;
        if (anycubic_layer_bounds(data, m_layers[i].size(), s.res_x, x0, y0, x1, y1)) {
            bx0 = float(num(x0 * pixel_w - s.display_width_mm / 2.));
            by0 = float(num(y0 * pixel_h - s.display_height_mm / 2.));
            bx1 = float(num((x1 + 1) * pixel_w - s.display_width_mm / 2.));
            by1 = float(num((y1 + 1) * pixel_h - s.display_height_mm / 2.));
            sx0 = any ? std::min(sx0, bx0) : bx0, sy0 = any ? std::min(sy0, by0) : by0;
            sx1 = any ? std::max(sx1, bx1) : bx1, sy1 = any ? std::max(sy1, by1) : by1;
            any = true;
        }
        scene_layers.f32(round_height(s.layer_z(i)));
        scene_layers.f32(float(num(area[i])));
        scene_layers.f32(bx0);
        scene_layers.f32(by0);
        scene_layers.f32(bx1);
        scene_layers.f32(by1);
        scene_layers.u32(objects[i]);
        scene_layers.f32(float(num(max_area[i])));
        for (int k = 0; k < 8; ++k)
            scene_layers.u32(0);
    }

    // Resin volume in slabs of about 0.2 mm, scaled so their sum gives the estimated volume.
    constexpr float BASE_STEP = 0.2f, RAW_TO_ML = 0.0011f;
    struct Slab { uint32_t layer; float z, thickness, raw; };
    std::vector<Slab> slabs;
    if (layer_count > 0) {
        const float first     = thickness[0] > 0.f ? thickness[0] : BASE_STEP / 2.f;
        const int   per_slab  = std::max(1, int(std::lround(BASE_STEP / first)));
        const int   top       = std::max(1, int(std::lround(BASE_STEP / 2.f / first)));
        const int   effective = std::max(1, int(layer_count) - top);
        float       z         = 0.f;
        for (int start = 0; start < effective;) {
            const int take = std::min(per_slab, effective - start);
            Slab      slab{uint32_t(std::max(0, start - 1)), round_height(z), 0.f, 0.f};
            for (int k = 0; k < take; ++k) {
                slab.thickness += thickness[start + k];
                slab.raw += area[start + k] * thickness[start + k];
            }
            z += slab.thickness;
            slab.thickness = round_height(slab.thickness);
            slabs.push_back(slab);
            start += take;
        }
        float raw_sum = 0.f;
        for (const Slab &slab : slabs)
            raw_sum += slab.raw;
        const float target = s.volume_ml > 0.f ? s.volume_ml / RAW_TO_ML : raw_sum;
        const float scale  = raw_sum > 0.f && std::isfinite(target / raw_sum) ? target / raw_sum : 1.f;
        for (Slab &slab : slabs)
            slab.raw = float(num(slab.raw * scale));
    }
    MSLABuffer volumes(false);
    volumes.u32(0x20251024);
    volumes.f32(BASE_STEP);
    volumes.u32(1);
    volumes.u32(uint32_t(slabs.size()));
    for (const Slab &slab : slabs) {
        volumes.u32(slab.layer);
        volumes.f32(slab.z);
        volumes.f32(slab.thickness);
        for (int k = 0; k < 8; ++k)
            volumes.u32(0);
        volumes.f32(slab.raw);
    }
    zipper.add_entry("calc_layer_volumes.data", volumes.data().data(), volumes.size());

    MSLABuffer scene(false);
    scene.text("ANYCUBIC-PWSZ", 16);
    scene.text(software, 64);
    scene.u32(3); // binary type: FPGA release
    scene.u32(1); // version
    scene.u32(0); // slice type
    scene.u32(0); // model unit: mm
    scene.f32(1.f);
    scene.u32(layer_count);
    scene.f32(sx0);
    scene.f32(sy0);
    scene.f32(0.f);
    scene.f32(sx1);
    scene.f32(sy1);
    scene.f32(layer_count > 0 ? round_height(s.layer_z(layer_count - 1)) : 0.f);
    scene.u32(0); // model status flags
    for (int k = 0; k < 64; ++k)
        scene.u32(0);
    scene.bytes("<---", 4);
    scene.u32(layer_count);
    scene.bytes(scene_layers.data().data(), scene_layers.size());
    scene.bytes("--->", 4);
    zipper.add_entry("scene.slice", scene.data().data(), scene.size());

    zipper.finalize();
}

} // namespace Slic3r
