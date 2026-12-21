#include "txp_renderer/renderer.h"

#include "animation_frame_action/_dev_animation_frame_action_editor.h"
#include "animation_frame_action/runtime_data_controls.h"
#include "btdatecheck.h"
#include "btservice_finder.h"
#include "bttimer_UNUSED.h"
#include "camera/camera_internal.h"
#include "debug/debug_render_job_internal.h"
#include "editor_content/editor_content.h"
#include "entt/entity/registry.hpp"
#include "gfx.h"
#include "material_organizer/material_organizer.h"
#include "mutex_wrapper/mutex_wrapper.h"
#include "render_object/animator_template.h"
#include "render_object/render_model.h"
#include "render_object/render_object.h"
#include "render_object/skeletal_animator.h"
#include "renderer/types.h"
#include "shader/shader_atmospheric_scattering.h"
#include "shader/shader_basic_diffuse.h"
#include "shader/shader_clouds.h"
#include "shader/shader_debug_color_grad_line.h"
#include "shader/shader_debug_color_wireframe.h"
#include "shader/shader_directional_light_shadow.h"
#include "shader/shader_gradient.h"
#include "shader/shader_pbr.h"
#include "shader/shader_postprocess.h"
#include "shader/shader_skinned_model.h"
#include "shader/shader_sprite.h"
#include "shader/shader_volumetric_fog_per_depth_slice.h"
#include "shader/shader_volumetric_fog_propagation.h"
#include "shader_creation/shader_creation.h"
#include "txp_renderer/animator/skeletal_animator.h"
#include "txp_renderer/light/light.h"
#include "txp_renderer/types.h"
#include "txp_renderer/ui/ui_state.h"

#include <atomic>
#include <cassert>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tracy/Tracy.hpp>
#include <unordered_map>


namespace TXP
{

// struct Renderer::Impl
struct Renderer::Impl
{
    Impl(entt::registry& ecs_registry,
         UI_state& ui_state,
         bool const is_editor_mode,
         std::string const& title,
         std::string const& texture_asset_dir,
         std::string const& shader_asset_dir,
         std::string const& font_asset_dir,
         std::string const& model_asset_dir,
         std::string const& ui_asset_dir,
         std::string const& afa_asset_dir,
         std::string const& animator_asset_dir,
         std::function<void(bool)>&& set_play_flag_fn,
         std::function<bool()>&& get_play_flag_fn,
         std::function<void(bool)>&& set_dev_anim_editor_view_fn)
        : ecs_registry(ecs_registry)
        , ui_state(ui_state)
        , is_editor_mode(is_editor_mode)
        , anim_template_bank(animator_asset_dir)
        , title(title)
        , texture_asset_dir(texture_asset_dir)
        , shader_asset_dir(shader_asset_dir)
        , font_asset_dir(font_asset_dir)
        , model_asset_dir(model_asset_dir)
        , ui_asset_dir(ui_asset_dir)
        , afa_asset_dir(afa_asset_dir)
        , set_play_flag_fn(std::move(set_play_flag_fn))
        , get_play_flag_fn(std::move(get_play_flag_fn))
        , set_dev_anim_editor_view_fn(std::move(set_dev_anim_editor_view_fn))
    {
        report_gpu_perf_results_fn = [this](GPU_performance_results results) {
            report_gpu_perf_results(results);
        };
    }

    ~Impl()
    {
        // Wait until GPU is idle before destruction.
        graphics->wait_until_gpu_idle();
    }

    entt::registry& ecs_registry;
    UI_state& ui_state;

    bool is_editor_mode;

    Animator_template_bank anim_template_bank;

    Hitcapsule_group_overlap_solver hitcapsule_solver;  // Just needs to be created and stored somewhere.  -Thea 2026/04/05

    std::string title;
    Renderer_settings settings;

    std::string texture_asset_dir;
    std::string shader_asset_dir;
    std::string font_asset_dir;
    std::string model_asset_dir;
    std::string ui_asset_dir;
    std::string afa_asset_dir;

    std::function<void(bool)> set_play_flag_fn;
    std::function<bool()> get_play_flag_fn;
    std::function<void(bool)> set_dev_anim_editor_view_fn;
    std::function<void(GPU_performance_results)> report_gpu_perf_results_fn;

    /// Able to register assets until assets are starting to be loaded into the GPU.
    std::atomic_bool asset_reg_window_open{ true };

    BT::Mutex_wrapper<std::vector<Texture_asset_create_info>> texture_assets;
    BT::Mutex_wrapper<std::vector<Material_asset_create_info>> material_assets;
    BT::Mutex_wrapper<std::vector<Material_palette_asset_create_info>> material_palette_assets;
    BT::Mutex_wrapper<std::vector<Model_asset_create_info>> model_assets;

    /// Built renderer.
    std::unique_ptr<Graphics> graphics;

    /// Material information tracker.
    Material_organizer material_organizer;

    /// Loaded information of model assets.
    Render_model_data_collection render_model_data_collection;

    /// Shaders.
    std::unique_ptr<Shader::Shader_gradient> shad_gradient;
    std::unique_ptr<Shader::Shader_skinned_model> shad_skinned_model;
    std::unique_ptr<Shader::Shader_directional_light_shadow> shad_directional_light_shadow;
    std::unique_ptr<Shader::Shader_basic_diffuse> shad_basic_diffuse;
    std::unique_ptr<Shader::Shader_pbr> shad_pbr;
    std::unique_ptr<Shader::Shader_debug_color_grad_line> shad_debug_color_grad_line;
    std::unique_ptr<Shader::Shader_debug_color_wireframe> shad_debug_color_wireframe;
    std::unique_ptr<Shader::Shader_clouds> shad_clouds;
    std::unique_ptr<Shader::Shader_volumetric_fog_per_depth_slice> shad_volumetric_fog_per_depth_slice;
    std::unique_ptr<Shader::Shader_volumetric_fog_propagation> shad_volumetric_fog_propagation;
    std::unique_ptr<Shader::Shader_atmospheric_scattering> shad_atmospheric_scattering;
    std::unique_ptr<Shader::Shader_sprite> shad_sprite;
    std::unique_ptr<Shader::Shader_postprocess> shad_postprocess;

    /// List of render objects.
    std::vector<Render_object> render_object_list;

    /// Reference list of model meshes.
    std::vector<Render_object_model_mesh_reference> model_mesh_ref_list;

    /// Flag for renderer to start shutdown process.
    std::atomic_bool shutdown_flag{ false };

    /// Camera for renderer and any other threads that desire to access it.
    Camera_internal camera;

    /// Public-facing camera interface.
    Camera public_external_camera;

    /// Flag for disabling deformed render models.
    std::atomic_bool allow_deformed_render_models{ true };

    /// Internal current config of allowing deformed render models.
    bool internal_allowing_deformed_render_models{ allow_deformed_render_models };

    /// Debug stats' performance times.
    Performance_time_map_t perf_time_map;

    /// Performance stats for most recent GPU measurement.
    GPU_performance_results gpu_perf_results;


    // ---- Functions ------------------------------------------------------------------------------

    void process_render_object_changes()
    {
        ZoneScoped;

        // @TODO: process this once per tick (e.g. 1/60th second) (i.e. at the same rate as the
        //        simulation loop)

        auto& m{ *this };  // @HACK
        auto& g{ *m.graphics };

        bool appended_render_object{ false };
        bool removed_render_object{ false };
        bool deformed_model_count_changed{ false };

        // Mark all as stale.
        for (auto& rend_obj : m.render_object_list)
        {
            rend_obj.is_stale = true;
        }

        // Get all render obj configs.
        auto rend_obj_cfg_view = m.ecs_registry.view<TXP::component::Render_object_config>();

        // Check for a config switch.
        if (m.internal_allowing_deformed_render_models != m.allow_deformed_render_models.load())
        {
            // Switch configuration; let all rend objs go stale for this tick.
            m.internal_allowing_deformed_render_models =
                !m.internal_allowing_deformed_render_models;
        }
        else
        {   // Add new render objects and mark existing render objects as non-stale.
            for (auto ecs_entity : rend_obj_cfg_view)
            {
                auto& rend_obj_cfg =
                    rend_obj_cfg_view.get<component::Render_object_config>(ecs_entity);
                auto& rend_owned_data = rend_obj_cfg.renderer_owned_data;

                if (rend_owned_data.pool_key == k_pool_key_process_flag)
                {   // Need to create new render object.
                    rend_owned_data.pool_key = m.render_object_list.size();

                    bool const use_sub_mesh_idx{ !rend_obj_cfg.sub_mesh_name.empty() };

                    uint16_t new_render_model_idx{ (uint16_t)-1 };
                    uint16_t new_sub_mesh_idx{ (uint16_t)-1 };
                    vec3 new_sub_mesh_origin_position = GLM_VEC3_ZERO_INIT;

                    if (m.internal_allowing_deformed_render_models && rend_obj_cfg.is_deformed)
                    {   // Create new deformed model.
                        auto static_model_data_set_idx =
                            m.render_model_data_collection.get_static_model_data_set_idx(
                                rend_obj_cfg.model_name);

                        new_render_model_idx =
                            m.render_model_data_collection
                                .create_deformed_model_from_static_model_data_set(
                                    rend_obj_cfg.model_name);

                        // Get sub mesh index (if applicable).
                        if (use_sub_mesh_idx)
                        {
                            auto const& static_model{
                                m.render_model_data_collection.get_static_model_data_set(
                                    static_model_data_set_idx)
                            };
                            new_sub_mesh_idx =
                                static_model.get_mesh_idx(rend_obj_cfg.sub_mesh_name);

                            if (rend_obj_cfg.sub_mesh_zero_origin_position)
                            {
                                glm_vec3_copy(
                                    const_cast<float_t*>(
                                        static_model.meshes[new_sub_mesh_idx].origin_pos.raw),
                                    new_sub_mesh_origin_position);
                            }
                        }

                        // Add animator.
                        bool has_root_motion_tag{
                            m.ecs_registry.any_of<component::Animator_root_motion>(ecs_entity)
                        };

                        if (m.ecs_registry.any_of<component_internal::Model_animator>(ecs_entity))
                            m.ecs_registry.erase<component_internal::Model_animator>(ecs_entity);

                        auto& skeletal_animator{
                            m.ecs_registry.emplace<component_internal::Model_animator>(
                                ecs_entity,
                                m.render_model_data_collection.get_deformed_model_anim_set(
                                    m.render_model_data_collection.get_deformed_model_anim_set_idx(
                                        rend_obj_cfg.model_name)),
                                m.render_model_data_collection.get_deformed_model_data_set(
                                    new_render_model_idx),
                                has_root_motion_tag)
                        };

                        BT::service_finder::find_service<Animator_template_bank>()
                            .load_animator_template_into_animator(skeletal_animator,
                                                                  rend_obj_cfg.model_name);

                        // Set first anim as default state-set.
                        assert(!skeletal_animator.get_animator_states().empty());
                        skeletal_animator.change_state_set(
                            { .anim_state_indices = { 0 }, .loop_final_state = true });

                        // Add anim frame action controller.
                        if (anim_frame_action::Bank::has(rend_obj_cfg.model_name))
                        {
                            auto& afa_ctrller_ref{ anim_frame_action::Bank::get(
                                rend_obj_cfg.model_name) };

                            skeletal_animator.configure_anim_frame_action_controls(
                                &afa_ctrller_ref,
                                m.ecs_registry.get<component::Entity_metadata>(ecs_entity).uuid,
                                component_internal::Model_animator::
                                    make_event_queue_create_list_from_anim_frame_action_controls(
                                        afa_ctrller_ref));

                            // Add hitcapsule set driver.
                            m.ecs_registry
                                .emplace_or_replace<component::Animator_driven_hitcapsule_set>(
                                    ecs_entity);
                        }

                        deformed_model_count_changed = true;
                    }
                    else
                    {
                        new_render_model_idx =
                            m.render_model_data_collection.get_static_model_data_set_idx(
                                rend_obj_cfg.model_name);

                        // Get sub mesh index (if applicable).
                        if (use_sub_mesh_idx)
                        {
                            auto const& static_model{
                                m.render_model_data_collection.get_static_model_data_set(
                                    new_render_model_idx)
                            };
                            new_sub_mesh_idx =
                                static_model.get_mesh_idx(rend_obj_cfg.sub_mesh_name);

                            if (rend_obj_cfg.sub_mesh_zero_origin_position)
                            {
                                glm_vec3_copy(
                                    const_cast<float_t*>(
                                        static_model.meshes[new_sub_mesh_idx].origin_pos.raw),
                                    new_sub_mesh_origin_position);
                            }
                        }
                    }
                    m.render_model_data_collection.report_one_user_added(new_render_model_idx);

                    m.render_object_list.emplace_back(Render_object{
                        .is_visible = rend_obj_cfg.is_visible,
                        .layer = Render_layer(rend_obj_cfg.render_layer),
                        .render_model_idx = new_render_model_idx,
                        .sub_mesh_idx = new_sub_mesh_idx,
                        .material_palette_idx = m.material_organizer.get_material_palette_idx(
                            !rend_obj_cfg.material_palette.empty()
                                ? rend_obj_cfg.material_palette
                                : rend_obj_cfg.model_name + "__default_material_palette_name__"),
                        .sub_mesh_zero_origin_position = rend_obj_cfg.sub_mesh_zero_origin_position,
                    });

                    glm_vec3_copy(new_sub_mesh_origin_position,
                                  m.render_object_list.back().sub_mesh_origin_position);

                    appended_render_object = true;
                }
                else
                {   // Mark as non-stale.
                    m.render_object_list[rend_owned_data.pool_key].is_stale = false;

                    // Update per-frame info.
                    m.render_object_list[rend_owned_data.pool_key].is_visible =
                        rend_obj_cfg.is_visible;
                }

                // Update transform.
                // @TODO: adding interpolation here (i.e. just copying both the a->b transforms).
                glm_mat4_copy(rend_obj_cfg.transform.raw,
                              m.render_object_list[rend_owned_data.pool_key].transform);
            }
        }

        // Delete stale render objects.
        std::unordered_map<int32_t, int32_t> old_to_new_idx_map;
        old_to_new_idx_map.reserve(rend_obj_cfg_view.size());
        int32_t num_non_stale_idxs{ 0 };

        for (auto i = static_cast<int32_t>(m.render_object_list.size()) - 1; i >= 0; i--)
        {
            if (m.render_object_list[i].is_stale)
            {
                bool is_model_unused;
                m.render_model_data_collection.report_one_user_removed(
                    m.render_object_list[i].render_model_idx,
                    is_model_unused);

                if (is_model_unused && m.render_object_list[i].is_animated())
                {
                    deformed_model_count_changed = true;
                    assert(false);  // @TODO: ensure that the model gets deleted as well. maybe make a `prune()` func in the render model data collection?
                }

                m.render_object_list.erase(m.render_object_list.begin() + i);
                removed_render_object = true;  // Why?? unused??

                // In case rend obj does exist still but just is going to be recreated.
                old_to_new_idx_map.emplace(i, k_pool_key_process_flag);
            }
            else
            {
                old_to_new_idx_map.emplace(i, num_non_stale_idxs);
                num_non_stale_idxs++;
            }
        }
        for (auto& elem : old_to_new_idx_map)
        {   // Flip since last loop was iterating backwards.
            auto& new_idx{ elem.second };
            if (new_idx != k_pool_key_process_flag)
                new_idx = (num_non_stale_idxs - 1 - new_idx);
        }

        // Apply new pool keys.
        for (auto ecs_entity : rend_obj_cfg_view)
        {
            auto& rend_obj_cfg =
                rend_obj_cfg_view.get<component::Render_object_config>(ecs_entity);

            if (rend_obj_cfg.renderer_owned_data.pool_key == k_pool_key_process_flag)
                // Already ready for recreation; skip.
                continue;

            rend_obj_cfg.renderer_owned_data.pool_key =
                old_to_new_idx_map.at(rend_obj_cfg.renderer_owned_data.pool_key);  // @THEA: this is failing for smoe reason when doing "play simulation"

            if (rend_obj_cfg.renderer_owned_data.pool_key == k_pool_key_process_flag)
            {   // Remove skeletal animator if still attached to render object.
                if (m.ecs_registry.any_of<component_internal::Model_animator>(ecs_entity))
                    m.ecs_registry.erase<component_internal::Model_animator>(ecs_entity);
            }
        }

        // Ensure that deformed models are created/removed.
        if (deformed_model_count_changed)
        {
            g.wait_until_gpu_idle();
            g.build_deformed_combined_model(m.render_model_data_collection);
            g.create_joint_transforms_buffers(m.render_model_data_collection);
            m.shad_skinned_model->build_combined_deformed_vertex_set_descriptor_set();
        }
    }

    void gather_lights()
    {
        ZoneScoped;

        for (auto const& [_, light] : ecs_registry.view<component::Directional_light>().each())
        {
            auto const& main_cam{ camera.get_calcd_cam_matrices().front() };

            mat4 inv_proj_view;
            glm_mat4_mul(const_cast<vec4*>(main_cam.projection),
                         const_cast<vec4*>(main_cam.view),
                         inv_proj_view);
            glm_mat4_inv(inv_proj_view, inv_proj_view);

            vec2 main_cam_znear_zfar;
            camera.get_main_cam_znear_zfar(main_cam_znear_zfar);

            graphics->set_directional_light(light.direction.raw,
                                            light.color.raw,
                                            light.intensity,
                                            inv_proj_view,
                                            main_cam_znear_zfar,
                                            vec4{ 4, 16, 64, 256 },
                                            vec4{ 1, 2, 4, 16 });
        }

        graphics->clear_point_light_list();
        for (auto const& [_, light] : ecs_registry.view<component::Point_light>().each())
        {
            graphics->add_point_light(light.origin.raw, light.color.raw, light.intensity);
        }
    }

    void report_gpu_perf_results(GPU_performance_results results)
    {
        float_t const total_dt = results.data.front().duration;
        perf_time_map[INTERNAL__DONOTUSE__PERF_TIME_TYPE_GPU_RENDER].add_sample(total_dt);

        gpu_perf_results = results;
    }
};


// class Renderer
Renderer::Renderer(entt::registry& ecs_registry,
                   UI_state& ui_state,
                   bool const is_editor_mode,
                   std::string const& title,
                   std::string const& texture_asset_dir,
                   std::string const& shader_asset_dir,
                   std::string const& font_asset_dir,
                   std::string const& model_asset_dir,
                   std::string const& ui_asset_dir,
                   std::string const& afa_asset_dir,
                   std::string const& animator_asset_dir,
                   std::function<void(bool)>&& set_play_flag_fn,
                   std::function<bool()>&& get_play_flag_fn,
                   std::function<void(bool)>&& set_dev_anim_editor_view_fn)
    : m_pimpl(std::make_unique<Impl>(ecs_registry,
                                     ui_state,
                                     is_editor_mode,
                                     title,
                                     texture_asset_dir,
                                     shader_asset_dir,
                                     font_asset_dir,
                                     model_asset_dir,
                                     ui_asset_dir,
                                     afa_asset_dir,
                                     animator_asset_dir,
                                     std::move(set_play_flag_fn),
                                     std::move(get_play_flag_fn),
                                     std::move(set_dev_anim_editor_view_fn)))
{   // Ensure only one instance.
    static std::atomic_bool s_init{ false };
    bool expect_init{ false };
    if (!s_init.compare_exchange_strong(expect_init, true))
    {
        throw std::runtime_error("Only one `TXP::Renderer` may be created.");
    }

    // Small setup of auxiliary systems.
    Shader_Creation::set_shader_directory(m_pimpl->shader_asset_dir);
    set_font_directory(m_pimpl->font_asset_dir);
    set_model_directory(m_pimpl->model_asset_dir);
    set_ui_directory(m_pimpl->ui_asset_dir);

    // Turn on play mode if not editor.
    if (!m_pimpl->is_editor_mode)
        m_pimpl->set_play_flag_fn(true);

    // Add self as service.
    BT_SERVICE_FINDER_ADD_SERVICE(Renderer, this);
}

Renderer::~Renderer() = default;  // for pimpl.


////////////////////////////////////////////////////////////////////////////////////////////////////
// Settings.

void Renderer::send_new_settings(Renderer_settings const& settings)
{
    auto& m{ *m_pimpl };
    m.settings = settings;
    m.graphics->request_load_settings();
}

Renderer_settings Renderer::get_current_settings() const
{
    return m_pimpl->settings;
}


////////////////////////////////////////////////////////////////////////////////////////////////////
// Render loop.
void Renderer::build()
{
    ZoneScoped;

    auto& m{ *m_pimpl };

    // Setup renderer.
    m.graphics = std::make_unique<Graphics>(
        m.title,
        m.settings,
        Information_hook_struct{
            .ui_state = m.ui_state,
            .set_play_flag_fn = m.set_play_flag_fn,
            .get_play_flag_fn = m.get_play_flag_fn,
            .set_dev_anim_editor_view_fn = m.set_dev_anim_editor_view_fn,
            .perf_time_map = m.perf_time_map,
            .gpu_perf_results = m.gpu_perf_results,
            .report_gpu_perf_results_fn = m.report_gpu_perf_results_fn,
        });
    auto& g{ *m.graphics };

    // Final add-ins internally before closing window.
    add_material("__debug_color_physics_standable_mesh",
                 "__debug_color_wireframe",
                 {
                     { "color", "0 1 0 0.25" },
                 });
    add_material_palette("__debug_color_physics_standable_mesh_mat_pal",
                         { "__debug_color_physics_standable_mesh" });

    add_material("__debug_color_physics_unstandable_mesh",
                 "__debug_color_wireframe",
                 {
                     { "color", "0 0 1 0.25" },
                 });
    add_material_palette("__debug_color_physics_unstandable_mesh_mat_pal",
                         { "__debug_color_physics_unstandable_mesh" });

    add_material("__debug_color_wireframe_selected_mesh",
                 "__debug_color_wireframe",
                 {
                     { "color", "1 0 1 0.25" },
                 });
    add_material_palette("__debug_color_wireframe_selected_mesh_mat_pal",
                         { "__debug_color_wireframe_selected_mesh" });

    // Close asset addition window.
    m.asset_reg_window_open = false;

    // Load textures.
    g.load_texture_assets(m.texture_asset_dir, std::move(*m.texture_assets.scoped_lock()));

    // Setup UI state links.
    set_ui_gfx_reference(g.get_impl());

    // Create shaders.
    // @TODO: @THINK: perhaps these shaders could be under an abstract class if there's a similar
    //                enough of an interface.
    m.shad_gradient = std::make_unique<Shader::Shader_gradient>(m.material_organizer, g.get_impl());
    m.shad_skinned_model =
        std::make_unique<Shader::Shader_skinned_model>(m.material_organizer,
                                                       m.render_model_data_collection,
                                                       g.get_impl());
    m.shad_directional_light_shadow =
        std::make_unique<Shader::Shader_directional_light_shadow>(m.material_organizer,
                                                                  m.render_model_data_collection,
                                                                  g.get_impl());
    m.shad_basic_diffuse =
        std::make_unique<Shader::Shader_basic_diffuse>(m.material_organizer,
                                                       m.render_model_data_collection,
                                                       g.get_impl());
    m.shad_pbr = std::make_unique<Shader::Shader_pbr>(m.material_organizer,
                                                      m.render_model_data_collection,
                                                      g.get_impl());
    m.shad_debug_color_grad_line =
        std::make_unique<Shader::Shader_debug_color_grad_line>(m.material_organizer,
                                                               m.render_model_data_collection,
                                                               g.get_impl());
    m.shad_debug_color_wireframe =
        std::make_unique<Shader::Shader_debug_color_wireframe>(m.material_organizer,
                                                               m.render_model_data_collection,
                                                               g.get_impl());
    m.shad_clouds = std::make_unique<Shader::Shader_clouds>(g.get_impl());
    m.shad_volumetric_fog_per_depth_slice =
        std::make_unique<Shader::Shader_volumetric_fog_per_depth_slice>(g.get_impl());
    m.shad_volumetric_fog_propagation =
        std::make_unique<Shader::Shader_volumetric_fog_propagation>(g.get_impl());
    m.shad_atmospheric_scattering =
        std::make_unique<Shader::Shader_atmospheric_scattering>(g.get_impl());
    m.shad_sprite =
        std::make_unique<Shader::Shader_sprite>(m.render_model_data_collection, g.get_impl());
    m.shad_postprocess = std::make_unique<Shader::Shader_postprocess>(g.get_impl());

    // Insert material params.
    auto material_assets{ m.material_assets.scoped_lock() };
    for (auto const& mat_asset : *material_assets)
    {   // Find shader.
        // clang-format off
        if      (mat_asset.shader_name == m.shad_gradient->k_name)               m.shad_gradient->make_material(mat_asset.material_name, mat_asset.shader_params);  // @THEA: remove this as a material
        else if (mat_asset.shader_name == m.shad_basic_diffuse->k_name)          m.shad_basic_diffuse->make_material(mat_asset.material_name, mat_asset.shader_params);
        else if (mat_asset.shader_name == m.shad_pbr->k_name)                    m.shad_pbr->make_material(mat_asset.material_name, mat_asset.shader_params);
        else if (mat_asset.shader_name == m.shad_debug_color_grad_line->k_name)  m.shad_debug_color_grad_line->make_material(mat_asset.material_name, mat_asset.shader_params);
        else if (mat_asset.shader_name == m.shad_debug_color_wireframe->k_name)  m.shad_debug_color_wireframe->make_material(mat_asset.material_name, mat_asset.shader_params);
        // @NOTE: excluding "shad_clouds" since it's not a material to be used with vertices. mmmm but then "shad_debug_color_grad_line" should be excluded too??????
        // @NOTE: excluding "shad_sprite" since it's not a material to be used with vertices. mmmm but then "shad_debug_color_grad_line" should be excluded too??????
        // @NOTE: excluding "shad_postprocess" since it's not a material to be used with vertices. mmmm but then "shad_debug_color_grad_line" should be excluded too??????
        else throw std::runtime_error("Unknown shader name");
        // clang-format on
    }

    // Organize material param collections into shaders.
    m.shad_gradient->organize_materials();
    m.shad_basic_diffuse->organize_materials();
    m.shad_pbr->organize_materials();
    m.shad_debug_color_grad_line->organize_materials();
    m.shad_debug_color_wireframe->organize_materials();

    // Load material palettes (aligns with meshes inside models to assign materials).
    g.load_material_palettes(std::move(*material_assets),
                             std::move(*m.material_palette_assets.scoped_lock()),
                             m.material_organizer);

    // Load models.
    anim_frame_action::Bank::set_anim_frame_action_directory(m.afa_asset_dir);
    g.load_model_assets(m.afa_asset_dir,
                        std::move(*m.model_assets.scoped_lock()),
                        m.render_model_data_collection,
                        m.material_organizer);

    // Init list of render objects.
    m.render_object_list.clear();
    m.model_mesh_ref_list.resize(65535);  // @NOTE: from per-instance data max entries.

    // Lock in focus into window if non-editor renderer.
    if (!m.is_editor_mode)
    {
        g.lock_into_game_cam(m.camera);
    }
}

void Renderer::shutdown_loop()
{
    m_pimpl->shutdown_flag.store(true);
}

bool Renderer::is_requesting_shutdown() const
{
    return m_pimpl->shutdown_flag.load();
}

void Renderer::poll_input_events()
{
    auto& m{ *m_pimpl };
    auto& g{ *m.graphics };

    g.poll_input_events();
}


#define GPU_BEGIN_PROFILE_GFX(__region_name)  g.begin_profile_region(__region_name)
#define GPU_END_PROFILE_GFX(__region_name)  g.end_profile_region(__region_name)

#if _WIN64
    #define GPU_BEGIN_PROFILE_COMPUTE(__region_name)  GPU_BEGIN_PROFILE_GFX(__region_name)
    #define GPU_END_PROFILE_COMPUTE(__region_name)  GPU_END_PROFILE_GFX(__region_name)
#elif __APPLE__
    #define GPU_BEGIN_PROFILE_COMPUTE(__region_name)  (void)0
    #define GPU_END_PROFILE_COMPUTE(__region_name)  (void)0
#else
    #error "Unknown, currently unsupported OS です"
#endif


void Renderer::render_one_frame(float_t delta_time, UI_state* ui_state)
{
    ZoneScoped;

    auto& m{ *m_pimpl };
    auto& g{ *m.graphics };

    BT::logger::notify_start_new_mainloop_iteration();

    m.process_render_object_changes();

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Update renderer-timed things.

    // Update debug render jobs.
    debug::tick_debug_render_jobs(delta_time);

    // Update development AFA editor.
    system::_dev_animation_frame_action_editor(m.ecs_registry);

    // Poll for input events.
    m.camera.update(delta_time);

    // Decide LDR rendering mode.
    enum Ldr_target
    {
        LDR_TARGET_SWAPCHAIN = 0,
        LDR_TARGET_IMGUI,
    };
    auto const ldr_target{ !m.is_editor_mode ? LDR_TARGET_SWAPCHAIN : LDR_TARGET_IMGUI };

    // Calculate render view(s).
    std::vector<Render_view_size> render_view_sizes;
    switch (ldr_target)
    {
    case LDR_TARGET_SWAPCHAIN:
        g.whole_window_single_render_view(render_view_sizes);

        if (m.settings.show_performance_monitor)
            g.build_imgui_contents_perf_monitor();

        break;

    case LDR_TARGET_IMGUI:
        g.build_imgui_contents(m.camera, delta_time, render_view_sizes);  // build imgui for this frame
        break;

    default:
        throw std::runtime_error("No valid LDR target.");
    }

    bool render_view_sizes_changed = g.check_render_view_sizes_changed(render_view_sizes);

    // Invalidate cache when sizes change.
    if (render_view_sizes_changed)
    {
        m.ui_state.invalidate_draw_cache();
        m.shad_clouds->signal_render_view_sizes_changed();
        m.shad_volumetric_fog_per_depth_slice->signal_render_view_sizes_changed();
        m.shad_volumetric_fog_propagation->signal_render_view_sizes_changed();
        m.shad_postprocess->signal_render_view_sizes_changed();
    }

    // Wait until can start rendering.
    bool frame_acquired{ false };

    if (!render_view_sizes_changed)
        frame_acquired = g.start_next_frame();

    // Set render view sizes.
    g.set_render_view_sizes(render_view_sizes);
    m.camera.set_render_view_sizes(render_view_sizes);

    // Avoid drawing with deleted GPU data or frame acquire failed.
    if (render_view_sizes_changed || !frame_acquired)
        return;

    // Update animators.
    GPU_BEGIN_PROFILE_COMPUTE("deformed models");

    for (auto&& [_, animator] : m.ecs_registry.view<component_internal::Model_animator>().each())
    {   // Tick animator.
        std::vector<mat4s> joint_matrices;
        animator.calc_anim_pose(TXP::RENDERER_TIMER_PROFILE,
                                animator.get_is_using_root_motion(),
                                joint_matrices);

        animator.progress_time(TXP::RENDERER_TIMER_PROFILE, delta_time);

        auto& def_mod{ animator.get_deformed_model() };

        // Update joint transform buffer.
        std::memcpy(def_mod.joint_transforms_buffer.get_p_mapped_data(),
                    joint_matrices.data(),
                    joint_matrices.size() * sizeof(mat4s));

        // Execute compute shader for corresponding deformed model,
        m.shad_skinned_model->compute(&def_mod);
    }

    GPU_END_PROFILE_COMPUTE("deformed models");

    // Populate render object model mesh references for organizing per-instance data.
    size_t cur_modmesh_ref_idx{ 0 };
    m.shad_gradient->allocate_per_instance_data_slots(m.render_object_list,
                                                      m.model_mesh_ref_list,
                                                      cur_modmesh_ref_idx);
    m.shad_directional_light_shadow->allocate_per_instance_data_slots(m.render_object_list,
                                                                      m.model_mesh_ref_list,
                                                                      cur_modmesh_ref_idx);
    m.shad_basic_diffuse->allocate_per_instance_data_slots(m.render_object_list,
                                                           m.model_mesh_ref_list,
                                                           cur_modmesh_ref_idx);
    m.shad_pbr->allocate_per_instance_data_slots(m.render_object_list,
                                                 m.model_mesh_ref_list,
                                                 cur_modmesh_ref_idx);
    m.shad_debug_color_grad_line->allocate_per_instance_data_slots(m.render_object_list,
                                                                   m.model_mesh_ref_list,
                                                                   cur_modmesh_ref_idx);
    m.shad_debug_color_wireframe->allocate_per_instance_data_slots(m.render_object_list,
                                                                   m.model_mesh_ref_list,
                                                                   cur_modmesh_ref_idx);

    // Set per-instance data from render objects.
    g.set_render_object_per_instance_data(m.material_organizer,
                                          m.render_object_list,
                                          m.model_mesh_ref_list,
                                          cur_modmesh_ref_idx);

    // Upload UI state and draw.
    if (m.ui_state.is_requesting_draw())
    {
        m.shad_sprite->upload_ui_state_data(m.ui_state);

        GPU_BEGIN_PROFILE_GFX("ui");

        g.begin_rendering_ui();
        m.shad_sprite->draw(m.ui_state, m.camera.get_main_cam_aspect());
        g.end_rendering_ui();

        GPU_END_PROFILE_GFX("ui");

        m.ui_state.validate_draw_cache();
    }

    m.camera.calc_cam_matrices();

    m.gather_lights();  // this recalculates CSM shadow matrices so it must be after camera update.  -thea 2026/11/18

    // Render for each render view.
    size_t render_view_idx{ 0 };
    for (auto const& cam_matrix : m.camera.get_calcd_cam_matrices())
    {
        bool is_main_cam_matrix{ render_view_idx == 0 };

        auto* render_view{ g.get_render_view(render_view_idx) };

        g.set_render_view_camera(render_view_idx,
                                 cam_matrix.projection,
                                 cam_matrix.view,
                                 cam_matrix.camera_position);

        Render_layer const render_layer_mask{ is_main_cam_matrix ? RENDER_LAYER_DEFAULT
                                                                 : RENDER_LAYER_ALL };

        if (is_main_cam_matrix)
        {
            // g.compute_light_culling();
            // g.compute_shadow_culling();
            // g.compute_opaque_geometry_culling();
            // g.compute_transparent_geometry_culling();

            // Render shadows.
            GPU_BEGIN_PROFILE_GFX("shadows");

            g.begin_rendering_shadows();
            for (size_t idx = 0;
                idx < m.shad_directional_light_shadow->get_num_shadow_atlas_entries_to_draw();
                idx++)
            {
                ZoneScopedN("render directional light shadows");
                m.shad_directional_light_shadow->draw(idx,
                                                      m.render_object_list,
                                                      m.model_mesh_ref_list,
                                                      RENDER_LAYER_SHADOW_CASTER);
            }
            g.end_rendering_shadows();

            GPU_END_PROFILE_GFX("shadows");

            // Copy atmospheric scattering LUT for debug view.
            if (g.is_requesting_debug_atmospheric_scattering_slice_image_copy_next_frame())
            {
                g.copy_atmospheric_scattering_lut_to_debug_slice_image();
            }
        }

        // if (is_main_cam_matrix)  // @TEMP: @TODO: when render view resizes, the descriptor set for this compute shader needs to get recreated.
        //     m.shad_gradient->compute(render_view);  // @TODO: this needs to get changed to image-type GENERAL before compute shader usage.

        // Render all graphics shaders.
        constexpr char const* k_render_view_region_names[]{
            "render view 0",
            "render view 1",
            "render view 2",
            "render view 3",
            "render view 4",
            "render view 5",
            "render view 6",
            "render view 7",
            "render view 8",
            "render view 9",
            "render view 10",
            "render view 11",
            "render view 12",
            "render view 13",
            "render view 14",
            "render view 15",
        };
        GPU_BEGIN_PROFILE_GFX(k_render_view_region_names[render_view_idx]);

        m.shad_directional_light_shadow->transition_result_to_gfx_shader_read();

        g.begin_rendering_render_view(render_view_idx);

        m.shad_basic_diffuse->draw(m.render_object_list,
                                   m.model_mesh_ref_list,
                                   render_view,
                                   render_layer_mask);
        m.shad_pbr->draw(m.render_object_list,
                         m.model_mesh_ref_list,
                         render_view,
                         is_main_cam_matrix ? Shader::Shader_pbr::LIGHTING_MODE_FULL
                                            : Shader::Shader_pbr::LIGHTING_MODE_BASIC_LIT,
                         render_layer_mask);

        bool const display_debug_draws{ !is_main_cam_matrix };
        if (display_debug_draws)
        {
            m.shad_debug_color_grad_line->draw(m.render_object_list,
                                               m.model_mesh_ref_list,
                                               render_view);
            m.shad_debug_color_wireframe->draw(m.render_object_list,
                                               m.model_mesh_ref_list,
                                               render_view,
                                               render_layer_mask);
        }

        g.end_rendering_render_view(render_view_idx);

        GPU_END_PROFILE_GFX(k_render_view_region_names[render_view_idx]);

        if (is_main_cam_matrix)
        {
            GPU_BEGIN_PROFILE_COMPUTE("clouds");
            m.shad_clouds->compute(m.camera, render_view);
            GPU_END_PROFILE_COMPUTE("clouds");

            GPU_BEGIN_PROFILE_COMPUTE("volumetric_fog_per_depth_slice");
            m.shad_volumetric_fog_per_depth_slice->compute(m.camera, render_view);
            GPU_END_PROFILE_COMPUTE("volumetric_fog_per_depth_slice");

            GPU_BEGIN_PROFILE_COMPUTE("volumetric_fog_propagation");
            m.shad_volumetric_fog_propagation->compute(m.camera, render_view);
            GPU_END_PROFILE_COMPUTE("volumetric_fog_propagation");

            GPU_BEGIN_PROFILE_COMPUTE("atmospheric_scattering");
            m.shad_atmospheric_scattering->compute(m.camera, render_view);
            GPU_END_PROFILE_COMPUTE("atmospheric_scattering");

            // g.render_volumetric_light();
        }

        // g.render_particles();
        // g.render_transparent_geometry();

        constexpr char const* k_postprocess_region_names[]{
            "postprocess 0",
            "postprocess 1",
            "postprocess 2",
            "postprocess 3",
            "postprocess 4",
            "postprocess 5",
            "postprocess 6",
            "postprocess 7",
            "postprocess 8",
            "postprocess 9",
            "postprocess 10",
            "postprocess 11",
            "postprocess 12",
            "postprocess 13",
            "postprocess 14",
            "postprocess 15",
        };
        GPU_BEGIN_PROFILE_COMPUTE(k_postprocess_region_names[render_view_idx]);

        bool const do_full_postprocess{ is_main_cam_matrix };
        m.shad_postprocess->compute(do_full_postprocess, m.camera, render_view);

        GPU_END_PROFILE_COMPUTE(k_postprocess_region_names[render_view_idx]);

        render_view_idx++;
    }
    if (render_view_idx == 0)
    {
        throw std::runtime_error("Main render view must exist.");
    }

    m.shad_postprocess->wait_until_completion();

    // Render to LDR target.
    switch (ldr_target)
    {
    case LDR_TARGET_SWAPCHAIN:
        GPU_BEGIN_PROFILE_GFX("copy to swapchain");
        g.copy_main_image_to_swapchain();
        GPU_END_PROFILE_GFX("copy to swapchain");

        if (m.settings.show_performance_monitor)
        {
            GPU_BEGIN_PROFILE_GFX("imgui");
            g.render_imgui();
            GPU_END_PROFILE_GFX("imgui");
        }
        break;

    case LDR_TARGET_IMGUI:
        GPU_BEGIN_PROFILE_GFX("imgui");
        g.render_imgui();
        GPU_END_PROFILE_GFX("imgui");
        break;

    default:
        throw std::runtime_error("No valid LDR target.");
    }

    g.present_frame_to_screen();
}


////////////////////////////////////////////////////////////////////////////////////////////////////
// Asset loading.

void Renderer::add_texture(std::string const& texture_name, std::string const& file_ext)
{
    if (!m_pimpl->asset_reg_window_open.load())
        throw std::runtime_error("Cannot load assets once asset loading stage has started.");

    if (file_ext != ".ktx2")
        throw std::runtime_error("Only .ktx2 file type for textures are allowed.");

    m_pimpl->texture_assets.scoped_lock()->emplace_back(texture_name, texture_name + ".ktx2");
}

void Renderer::add_material(std::string const& material_name,
                            std::string const& shader_name,
                            std::unordered_map<std::string, std::string> const& shader_params)
{
    if (!m_pimpl->asset_reg_window_open.load())
        throw std::runtime_error("Cannot load assets once asset loading stage has started.");

    m_pimpl->material_assets.scoped_lock()->emplace_back(material_name, shader_name, shader_params);
}

void Renderer::add_material_palette(std::string const& mat_set_name,
                                std::vector<std::string>&& materials)
{
    if (!m_pimpl->asset_reg_window_open.load())
        throw std::runtime_error("Cannot load assets once asset loading stage has started.");

    m_pimpl->material_palette_assets.scoped_lock()->emplace_back(mat_set_name,
                                                                 std::move(materials));
}

void Renderer::add_model(std::string const& model_name,
                         std::string const& file_ext,
                         bool load_animator_template,
                         bool load_anim_frame_action)
{
    if (!m_pimpl->asset_reg_window_open.load())
        throw std::runtime_error("Cannot load assets once asset loading stage has started.");

    m_pimpl->model_assets.scoped_lock()->emplace_back(model_name,
                                                      file_ext,
                                                      load_animator_template,
                                                      load_anim_frame_action);
}


////////////////////////////////////////////////////////////////////////////////////////////////////
// Animator controls.

void Renderer::advance_afa_sim_timer(float_t delta_time)
{
    ZoneScoped;

    component_internal::Model_animator::advance_sim_timer(delta_time);
}

std::optional<Skeletal_animator> Renderer::try_get_skeletal_animator(entt::entity ecs_entity)
{
    auto* animator = m_pimpl->ecs_registry.try_get<component_internal::Model_animator>(ecs_entity);

    if (!animator)
        return std::nullopt;  // Return failed optional.

    // Wrap internal animator.
    return Skeletal_animator{ animator };
}


////////////////////////////////////////////////////////////////////////////////////////////////////
// Model information.

auto Renderer::get_model_basic_data(std::string const& model_name) const -> Basic_model
{
    auto const& static_model_dat_set =
        m_pimpl->render_model_data_collection.get_static_model_data_set(
            m_pimpl->render_model_data_collection.get_static_model_data_set_idx(model_name));

    Basic_model basic_model;

    basic_model.vertices.reserve(static_model_dat_set.vertices.size());
    for (auto const& vert : static_model_dat_set.vertices)
    {
        basic_model.vertices.emplace_back();
        glm_vec3_copy(const_cast<TXP::Vertex&>(vert).position_vec3(),
                      basic_model.vertices.back().position);
    }

    for (auto const& mesh : static_model_dat_set.meshes)
    for (auto idx : mesh.indices)
    {
        basic_model.indices.emplace_back(idx);
    }
    basic_model.indices.shrink_to_fit();

    return basic_model;
}

Camera& Renderer::get_main_camera()
{
    return m_pimpl->public_external_camera;
}


////////////////////////////////////////////////////////////////////////////////////////////////////
// Debug special functions.

void Renderer::set_imgui_build_contents_callback(std::function<void()>&& callback)
{
    editor_content::set_imgui_build_contents_callback(std::move(callback));
}

void Renderer::set_imguizmo_enabled(bool flag)
{
    editor_content::set_imguizmo_enabled(flag);
}

void Renderer::add_to_imguizmo_manipulate(mat4 transform,
                                          std::function<void(mat4 const)>&& changed_callback)
{
    editor_content::add_to_imguizmo_manipulate(transform, std::move(changed_callback));
}

void Renderer::set_allow_deformed_render_models(bool allow)
{
    m_pimpl->allow_deformed_render_models.store(allow);
}

void Renderer::report_performance_time(Performance_time_type perf_time_type, float_t delta_time)
{
    assert(perf_time_type != INTERNAL__DONOTUSE__PERF_TIME_TYPE_GPU_RENDER);
    m_pimpl->perf_time_map[perf_time_type].add_sample(delta_time);
}

}  // namespace TXP
