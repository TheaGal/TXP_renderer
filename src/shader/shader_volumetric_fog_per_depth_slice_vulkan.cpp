#if TXP_GFX_BACKEND_VULKAN

// clang-format off
#include "shader_volumetric_fog_per_depth_slice.h"
// clang-format on

#include "btdatecheck.h"
#include "btglm.h"
#include "camera/camera_internal.h"
#include "renderer/gfx.h"
#include "renderer/gfx_vulkan/vk_buffer.h"
#include "renderer/gfx_vulkan/vk_image.h"
#include "renderer/gfx_vulkan_impl.h"
#include "shader/graphics_pipeline_config.h"
#include "vulkan/vulkan_core.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <tracy/Tracy.hpp>
#include <tracy/TracyVulkan.hpp>
#include <vector>


namespace TXP
{
namespace Shader
{

/// Struct for push constants.
struct Shader_volumetric_fog_per_depth_slice_push_constants
{
    mat4 inv_cam_projview;
    vec3 cam_position;
    float_t cam_z_far;
    VkDeviceAddress lighting_data_dev_addr;
};


// struct Shader_volumetric_fog_per_depth_slice::Impl
struct Shader_volumetric_fog_per_depth_slice::Impl
{
    Impl(TXP::Graphics::Impl& graphics)
        : g(graphics)
        , device(g.gfx.device)
        , allocator(g.gfx.allocator)
    {
        ////////////////////////////////////////////////////////////////////////////////////////////
        // Descriptors.

        // Descriptor layouts.
        shader_pipeline.descriptor_layout = g.build_descriptor_layout(
            {
                { 0, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE } },
                { 1, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE } },
                { 2, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE } },
                { 3, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE } },
            },
            VK_SHADER_STAGE_COMPUTE_BIT,
            0);

        // Defer building descriptors.
        shader_pipeline.is_descriptor_set_valid = false;

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Pipeline.

        // Create pipeline.
        auto pipeline_config =
            make_compute_pipeline_config(sizeof(Shader_volumetric_fog_per_depth_slice_push_constants),
                                         {
                                             shader_pipeline.descriptor_layout,
                                         });

        std::tie(shader_pipeline.pipeline_layout, shader_pipeline.pipeline) =
            build_compute_pipeline(k_name, &g, std::move(pipeline_config), thread_grp_sizes);
    }

    void build_descriptor()
    {
        g.wait_until_gpu_idle();

        auto& sp{ shader_pipeline };

        size_t const render_view_idx{ 0 };
        auto& render_view{ g.render_views[render_view_idx] };

        // Reallocate.
        sp.descriptor_set_images.clear();
        sp.descriptor_set_images.reserve(3);

        // Build descriptors.
        sp.descriptor_set_images.emplace_back(&g.atmospheric_scattering_lut_image->get_image());
        sp.descriptor_set_images.emplace_back(&render_view.depth_image->get_image());
        sp.descriptor_set_images.emplace_back(&g.shadow_atlas_texture_image->get_image());
        sp.descriptor_set_images.emplace_back(&g.volumetric_fog_per_depth_slice_image->get_image());

        sp.destination_image = &g.volumetric_fog_per_depth_slice_image->get_image();

        // Allocate needed descriptors.
        if (sp.descriptor_set == VK_NULL_HANDLE)
        {
            sp.descriptor_set = g.global_descriptor_allocator.allocate(sp.descriptor_layout);
        }

        // Write descriptors.
        std::vector<std::pair<VkImageView, VkDescriptorType>> const image_views_w_desc_type{
            { g.atmospheric_scattering_lut_image->get_image_view(),
              VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
            { render_view.depth_image->get_image_view(), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
            { g.shadow_atlas_texture_image->get_image_view(), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE },
            { g.volumetric_fog_per_depth_slice_image->get_image_view(),
              VK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
        };

        std::vector<VkDescriptorImageInfo> desc_image_infos;
        desc_image_infos.reserve(image_views_w_desc_type.size());

        std::vector<VkWriteDescriptorSet> desc_image_writes;
        desc_image_writes.reserve(image_views_w_desc_type.size());

        for (uint32_t i = 0; i < image_views_w_desc_type.size(); i++)
        {
            desc_image_infos.emplace_back(VkDescriptorImageInfo{
                .imageView = image_views_w_desc_type[i].first,
                .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            });
            desc_image_writes.emplace_back(VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,

                .dstSet = sp.descriptor_set,
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType = image_views_w_desc_type[i].second,
                .pImageInfo = &desc_image_infos[i],
            });
        }

        vkUpdateDescriptorSets(device,
                               desc_image_writes.size(),
                               desc_image_writes.data(),
                               0,
                               nullptr);

        // Finished.
        sp.is_descriptor_set_valid = true;
    }


    TXP::Graphics::Impl& g;
    VkDevice device;
    VmaAllocator allocator;

    VkExtent3D thread_grp_sizes;

    vec3 cur_sun_direction;

    /// Shader pipeline info for this shader.
    struct Shader_pipeline
    {
        VkPipeline pipeline;
        VkPipelineLayout pipeline_layout;
        VkDescriptorSet descriptor_set{ VK_NULL_HANDLE };
        VkDescriptorSetLayout descriptor_layout;

        std::vector<Vk_Image::Image*> descriptor_set_images;
        Vk_Image::Image* destination_image;

        bool is_descriptor_set_valid;
    } shader_pipeline;
};


// class Shader_volumetric_fog_per_depth_slice
Shader_volumetric_fog_per_depth_slice::Shader_volumetric_fog_per_depth_slice(void* graphics)
    : m_pimpl(std::make_unique<Impl>(*static_cast<TXP::Graphics::Impl*>(graphics)))
{
}

Shader_volumetric_fog_per_depth_slice::~Shader_volumetric_fog_per_depth_slice() = default;

void Shader_volumetric_fog_per_depth_slice::signal_render_view_sizes_changed()
{
    m_pimpl->shader_pipeline.is_descriptor_set_valid = false;
}

void Shader_volumetric_fog_per_depth_slice::compute(Camera_internal const& camera, void* render_view_param)
{
    ZoneScoped;

    auto& p{ *m_pimpl };

    auto& render_view{ *static_cast<Graphics::Impl::Render_view_data*>(render_view_param) };
    assert(render_view.render_view_idx == 0);

    if (!p.shader_pipeline.is_descriptor_set_valid)
    {
        p.build_descriptor();
    }

    auto& current_frame{ p.g.get_current_frame() };

    auto& gqcb{ current_frame.graphics_queue_command_buffer };
    auto cmd{ gqcb.get() };

    TracyVkZone(gqcb.get_tracy(), cmd, "Compute Shader_volumetric_fog_per_depth_slice");

    // Ready needed images for compute shader.
    std::vector<std::pair<Vk_Image::Image*, VkImageLayout>> image_transitions;
    image_transitions.reserve(p.shader_pipeline.descriptor_set_images.size());
    for (auto* desc_set_image : p.shader_pipeline.descriptor_set_images)
    {
        image_transitions.emplace_back(desc_set_image, VK_IMAGE_LAYOUT_GENERAL);
    }

    Vk_Image::Image::transition_to(cmd, std::move(image_transitions));

    // Bind.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.shader_pipeline.pipeline);
    vkCmdBindDescriptorSets(
        cmd,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        p.shader_pipeline.pipeline_layout,
        0,
        1, &p.shader_pipeline.descriptor_set,
        0, nullptr);

    rvec3 cam_position;
    camera.get_position(render_view.render_view_idx, cam_position);

    BT::date_deadline(2027, 1, 1);  // @TODO: make sure cam_position.y is >1e-3, also, do you like having a moving camera? it seems fine rn (2026/12/04), but how does it feel now? is it something you want to keep??

    vec2 cam_znear_zfar;
    camera.get_main_cam_znear_zfar(cam_znear_zfar);

    Shader_volumetric_fog_per_depth_slice_push_constants push_consts;

    glm_mat4_mul(
        const_cast<vec4*>(camera.get_calcd_cam_matrices()[render_view.render_view_idx].projection),
        const_cast<vec4*>(camera.get_calcd_cam_matrices()[render_view.render_view_idx].view),
        push_consts.inv_cam_projview);
    glm_mat4_inv(push_consts.inv_cam_projview, push_consts.inv_cam_projview);

    btglm_rvec3_to_vec3(cam_position, push_consts.cam_position);
    push_consts.cam_z_far = cam_znear_zfar[1];
    push_consts.lighting_data_dev_addr = current_frame.lighting_data_buffer.get_device_address();

    vkCmdPushConstants(cmd,
                       p.shader_pipeline.pipeline_layout,
                       VK_SHADER_STAGE_COMPUTE_BIT,
                       0,
                       sizeof(Shader_volumetric_fog_per_depth_slice_push_constants),
                       &push_consts);

    // Run.
    auto compute_extent{ p.g.volumetric_fog_per_depth_slice_image->get_extent() };

    cmd_compute_dispatch(cmd, compute_extent, p.thread_grp_sizes);
}

}  // namespace Shader
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
