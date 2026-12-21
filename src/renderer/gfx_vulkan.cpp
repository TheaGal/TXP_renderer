#if TXP_GFX_BACKEND_VULKAN

#include "gfx.h"

#include "gfx_vulkan_impl.h"

// vv Must be in this order vv
// clang-format off
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_core.h>
// clang-format on

#include "animation_frame_action/runtime_data_controls.h"
#include "btdatecheck.h"
#include "btlogger.h"
#include "bttimer_UNUSED.h"
#include "camera/camera_internal.h"
#include "gfx_vulkan/vk_image.h"
#include "material_organizer/material_organizer.h"
#include "render_object/render_model.h"
#include "renderer/types.h"

#include <cassert>
#include <limits>
#include <stdexcept>
#include <string>
#include <tracy/Tracy.hpp>


// class Graphics
TXP::Graphics::Graphics(std::string const& title,
                        Renderer_settings& settings,
                        Information_hook_struct info_hook_struct)
    : m_pimpl(std::make_unique<Impl>(title, settings, info_hook_struct))
{
    ZoneScoped;

    BT::Timer timer;
    timer.start_timer();

    m_pimpl->init_glfw_no_api();
    m_pimpl->init_window_props();
    m_pimpl->init_window();

    BT_INFOF("Initialized window in %.2fms", timer.calc_delta_time() * 1000);

    m_pimpl->init_vulkan_instance();
    m_pimpl->init_vulkan_window_surface();
    m_pimpl->init_vulkan_build_device();

    BT_INFOF("Initialized Vulkan device in %.2fms", timer.calc_delta_time() * 1000);

    m_pimpl->init_vulkan_create_memory_allocator();
    m_pimpl->select_vulkan_window_surface_format();
    m_pimpl->init_vulkan_build_swapchain();
    m_pimpl->init_vulkan_retrieve_queues();
    m_pimpl->init_vulkan_create_cmd_structures();
    m_pimpl->init_vulkan_create_sync_structures();
    m_pimpl->init_vulkan_create_query_pool();
    m_pimpl->init_vulkan_for_imgui();
    m_pimpl->init_vulkan_render_graph_resources();
    m_pimpl->init_vulkan_create_descriptors();

    BT_INFOF("Initialized Vulkan render structures in %.2fms", timer.calc_delta_time() * 1000);
}

TXP::Graphics::~Graphics()
{
    m_pimpl->destroy_texture_entries();
    m_pimpl->destroy_vulkan();
    m_pimpl->destroy_glfw();
}

void TXP::Graphics::request_load_settings()
{
    m_pimpl->request_load_settings();
}

void TXP::Graphics::load_texture_assets(std::string const& texture_asset_dir,
                                        std::vector<Texture_asset_create_info>&& texture_assets)
{   // Load textures.
    BT::Timer my_timer;
    my_timer.start_timer();

    m_pimpl->construct_ktx_vk_device_info();
    for (auto const& tex_asset : texture_assets)
    {
        m_pimpl->add_texture_entry(
            tex_asset.texture_name,
            m_pimpl->load_and_upload_texture(texture_asset_dir + tex_asset.ktx2_fname));
    }
    size_t total_texture_memory = m_pimpl->destruct_ktx_vk_device_info();

    constexpr uint32_t k_texture_memory_budget =
        // @HARDCODE: 1.5gb budget is based off HardwareUnboxed's video on 8gb vs 16gb VRAM GPU
        //            texture memory pool size performance difference.
        //            (@REF: https://www.youtube.com/watch?v=Zlzatw1E2vQ)  -Thea 2026/10/04
        1.5 * 1024 * 1024 * 1024;

    BT_INFOF("Loaded all %zu textures. Total VRAM: %.2fmb (%u%% of %umb budget)",
             texture_assets.size(),
             total_texture_memory / 1024.0 / 1024.0,
             100 * total_texture_memory / k_texture_memory_budget,
             k_texture_memory_budget / 1024 / 1024);

    if (total_texture_memory > k_texture_memory_budget)
    {
        BT_ERRORF(
            "Total texture VRAM exceeds the %.2fgb texture budget. Time to make a texture "
            "streaming system. Aborting.",
            k_texture_memory_budget / 1024.0 / 1024.0 / 1024.0);
        abort();
    }

    // Create "all textures" descriptor.
    // @NOTE: required before shaders are initialized!!! (order importance)
    m_pimpl->create_all_textures_descriptor();
    BT_TRACE("Created all-textures descriptor.");

    BT_INFOF("Loaded textures and descriptor sets in %.2fms", my_timer.calc_delta_time() * 1024.0);
}

void TXP::Graphics::load_material_palettes(
    std::vector<Material_asset_create_info>&& material_assets,
    std::vector<Material_palette_asset_create_info>&& material_palette_assets,
    Material_organizer& material_organizer)
{
    for (auto const& mat_pal_asset : material_palette_assets)
    {
        Material_palette new_mat_pal;
        new_mat_pal.emplace_materials(material_organizer, mat_pal_asset.materials);
        material_organizer.emplace_material_palette(mat_pal_asset.mat_set_name,
                                                    std::move(new_mat_pal));
    }
    BT_INFOF("Loaded all %zu material palettes.", material_palette_assets.size());
}

void TXP::Graphics::load_model_assets(std::string const& afa_asset_dir,
                                      std::vector<Model_asset_create_info>&& model_assets,
                                      Render_model_data_collection& render_model_data_collection,
                                      Material_organizer& material_organizer)
{
    ZoneScoped;

    // Load models.
    BT::Timer my_timer;
    my_timer.start_timer();

    for (auto const& mod_asset : model_assets)
    {
        load_model_from_disk(render_model_data_collection,
                             material_organizer,
                             mod_asset.model_name,
                             mod_asset.file_ext);
    }
    BT_TRACEF("Loaded all %zu models.", model_assets.size());

    render_model_data_collection.lock_in_number_of_static_models();
    size_t combined_model_size = m_pimpl->upload_model_entries_to_gpu(render_model_data_collection);
    BT_INFOF("Uploaded combined model GPU size: %.2fmb", combined_model_size / 1024.0 / 1024.0);

    // Upload all skins to GPU.
    size_t all_model_skins_size = m_pimpl->upload_model_skins_to_gpu(render_model_data_collection);
    BT_INFOF("Uploaded all model skins GPU size: %.2fmb", all_model_skins_size / 1024.0 / 1024.0);

    // Load animators and anim frame actions.
    size_t num_afas_loaded{ 0 };
    for (auto const& mod_asset : model_assets)
    {
        if (mod_asset.load_animator_template)
        {
            // @NOTE: animator template is lazy-loaded. No pre-loading at this time.

            if (mod_asset.load_anim_frame_action)
            {   // Pre-load in AFA.
                anim_frame_action::Bank::emplace(
                    mod_asset.model_name,
                    anim_frame_action::Runtime_data_controls{ afa_asset_dir + mod_asset.model_name +
                                                              ".btafa" });
                num_afas_loaded++;
            }
        }
        else if (mod_asset.load_anim_frame_action)
            throw std::runtime_error("Requires loading animator template if wanting to load AFA.");
    }

    BT_INFOF(
        "Loaded model assets (meshes, skins, animations, animators, and anim frame actions) in "
        "%.2fms",
        my_timer.calc_delta_time() * 1024.0);
}

void TXP::Graphics::build_deformed_combined_model(
        Render_model_data_collection& render_model_data_collection)
{
    m_pimpl->build_deformed_combined_model(render_model_data_collection);
}

void TXP::Graphics::create_joint_transforms_buffers(
        Render_model_data_collection& render_model_data_collection)
{
    m_pimpl->create_joint_transforms_buffers(render_model_data_collection);
}

void TXP::Graphics::poll_input_events()
{
    m_pimpl->poll_input_events();
}

void TXP::Graphics::lock_into_game_cam(Camera_internal& camera)
{
    // @HACK: At this point there are no camera states so force creation of one.
    camera.set_render_view_sizes({ {
        .width = 1,
        .height = 1,
    } });
    camera.set_controlling_camera(0);
    m_pimpl->lock_cursor_fn(true);
}

void TXP::Graphics::whole_window_single_render_view(
    std::vector<Render_view_size>& out_rend_view_sizes)
{
    ZoneScoped;

    m_pimpl->whole_window_single_render_view(out_rend_view_sizes);
}

void TXP::Graphics::build_imgui_contents(Camera_internal& camera,
                                         float_t delta_time,
                                         std::vector<Render_view_size>& out_rend_view_sizes)
{
    ZoneScoped;

    m_pimpl->build_imgui_contents(camera, delta_time, out_rend_view_sizes);
}

void TXP::Graphics::build_imgui_contents_perf_monitor()
{
    ZoneScoped;

    m_pimpl->build_imgui_contents_perf_monitor();
}

bool TXP::Graphics::check_render_view_sizes_changed(
    std::vector<Render_view_size> const& rend_view_sizes) const
{
    ZoneScoped;

    return m_pimpl->check_render_view_sizes_changed(rend_view_sizes);
}

void TXP::Graphics::set_render_view_sizes(std::vector<Render_view_size> const& rend_view_sizes)
{
    ZoneScoped;

    m_pimpl->set_render_view_sizes(rend_view_sizes);
}

void TXP::Graphics::set_render_view_camera(size_t render_view_idx,
                                           mat4 const camera_projection,
                                           mat4 const camera_view,
                                           vec3 const camera_position)
{
    m_pimpl->set_render_view_camera(render_view_idx,
                                    camera_projection,
                                    camera_view,
                                    camera_position);
}

void TXP::Graphics::set_directional_light(vec3 const direction,
                                          vec3 const color,
                                          float_t intensity,
                                          mat4 const main_cam_inv_proj_view,
                                          vec2 const main_cam_znear_zfar,
                                          vec4 const directional_shadow_splits,
                                          vec4 const directional_shadow_split_band_widths)
{
    m_pimpl->set_directional_light(direction,
                                   color,
                                   intensity,
                                   main_cam_inv_proj_view,
                                   main_cam_znear_zfar,
                                   directional_shadow_splits,
                                   directional_shadow_split_band_widths);
}

void TXP::Graphics::clear_point_light_list()
{
    m_pimpl->clear_point_light_list();
}

void TXP::Graphics::add_point_light(vec3 const origin, vec3 const color, float_t intensity)
{
    m_pimpl->add_point_light(origin, color, intensity);
}

void* TXP::Graphics::get_render_view(size_t rend_view_idx)
{
    return m_pimpl->get_render_view(rend_view_idx);
}

void TXP::Graphics::begin_profile_region(char const* const region_name)
{
    m_pimpl->begin_profile_region(region_name);
}

void TXP::Graphics::end_profile_region(char const* const region_name)
{
    m_pimpl->end_profile_region(region_name);
}

void TXP::Graphics::begin_rendering_shadows()
{
    ZoneScoped;

    auto* color_image{ m_pimpl->shadow_atlas_texture_image };
    auto* depth_image{ m_pimpl->shadow_atlas_depth_image };

    m_pimpl->begin_rendering(*color_image,
                             vec4{ std::numeric_limits<float_t>::max(),
                                   std::numeric_limits<float_t>::max(),
                                   std::numeric_limits<float_t>::max(),
                                   1 },
                             depth_image);
}

void TXP::Graphics::end_rendering_shadows()
{
    ZoneScoped;

    m_pimpl->end_rendering();
}

void TXP::Graphics::begin_rendering_render_view(size_t rend_view_idx)
{
    ZoneScoped;

    auto* color_image{ m_pimpl->render_views[rend_view_idx].color_image };
    auto* depth_image{ m_pimpl->render_views[rend_view_idx].depth_image };

    m_pimpl->begin_rendering(*color_image,
                             rend_view_idx == 0 ? vec4{ 0, 0, 0, 1 }
                                                : vec4{ 0.0882, 0.180, 0.119, 1 },
                             depth_image);
}

void TXP::Graphics::end_rendering_render_view(size_t /*rend_view_idx*/)
{
    ZoneScoped;

    m_pimpl->end_rendering();
}

void TXP::Graphics::begin_rendering_ui()
{
    ZoneScoped;

    m_pimpl->begin_rendering(*m_pimpl->ui_image, vec4{ 0, 0, 0, 0 }, nullptr);
}

void TXP::Graphics::end_rendering_ui()
{
    ZoneScoped;

    m_pimpl->end_rendering();
}

void TXP::Graphics::set_render_object_per_instance_data(
    Material_organizer const& material_organizer,
    std::vector<Render_object> const& rend_obj_list,
    std::vector<Render_object_model_mesh_reference> const& model_mesh_ref_list,
    size_t mod_mesh_ref_list_length)
{
    m_pimpl->set_render_object_per_instance_data(material_organizer,
                                                 rend_obj_list,
                                                 model_mesh_ref_list,
                                                 mod_mesh_ref_list_length);
}

bool TXP::Graphics::is_requesting_debug_atmospheric_scattering_slice_image_copy_next_frame() const
{
    return m_pimpl->is_requesting_debug_atmospheric_scattering_slice_image_copy_next_frame();
}

void TXP::Graphics::copy_atmospheric_scattering_lut_to_debug_slice_image()
{
    assert(m_pimpl->request_debug_atmospheric_scattering_slice_image_copy_next_frame);
    m_pimpl->request_debug_atmospheric_scattering_slice_image_copy_next_frame = false;

    // Copy from 3D texture to 2D texture array.
    m_pimpl->copy_image(m_pimpl->atmospheric_scattering_lut_image->get_image(),
                        m_pimpl->atmospheric_scattering_lut_image->get_extent(),
                        m_pimpl->debug_atmospheric_scattering_lut_image->get_image());

    // Transition image to imgui readable format.
    auto cmd{ m_pimpl->get_current_frame().graphics_queue_command_buffer.get() };
    Vk_Image::Image::transition_to(
        cmd,
        { { &m_pimpl->debug_atmospheric_scattering_lut_image->get_image(),
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } });
}

void TXP::Graphics::compute_light_culling()
{
    assert(false);
}

void TXP::Graphics::compute_shadow_culling()
{
    assert(false);
}

void TXP::Graphics::compute_opaque_geometry_culling()
{
    assert(false);
}

void TXP::Graphics::compute_transparent_geometry_culling()
{
    assert(false);
}

void TXP::Graphics::render_shadows()
{
    assert(false);
}

void TXP::Graphics::render_clouds()
{
    assert(false);
}

void TXP::Graphics::render_volumetric_light()
{
    assert(false);
}

void TXP::Graphics::render_particles()
{
    assert(false);
}

void TXP::Graphics::render_transparent_geometry()
{
    assert(false);
}

void TXP::Graphics::copy_main_image_to_swapchain()
{
    constexpr bool k_use_retina_dpi{ false };

    auto& main_image{ *m_pimpl->render_views.front().destination_image };

    if constexpr (k_use_retina_dpi)
    {
        m_pimpl->copy_image(main_image.get_image(),
                            main_image.get_extent(),
                            m_pimpl->get_current_swapchain_image());
    }
    else
    {
        auto const swapchain_extent{ m_pimpl->get_swapchain_extent() };
        m_pimpl->blit_image(main_image.get_image(),
                            main_image.get_extent(),
                            m_pimpl->get_current_swapchain_image(),
                            VkExtent3D{ swapchain_extent.width, swapchain_extent.height, 1 },
                            true);
    }
}

void TXP::Graphics::render_imgui()
{
    m_pimpl->render_imgui();
}

bool TXP::Graphics::start_next_frame()
{
    ZoneScoped;

    return m_pimpl->start_next_frame();
}

void TXP::Graphics::present_frame_to_screen()
{
    ZoneScoped;

    m_pimpl->present_frame_to_screen();
}

void TXP::Graphics::wait_until_gpu_idle()
{
    m_pimpl->wait_until_gpu_idle();
}

TXP::Graphics::Impl* TXP::Graphics::get_impl()
{
    return m_pimpl.get();
}

#endif // TXP_GFX_BACKEND_VULKAN
