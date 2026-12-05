#if TXP_GFX_BACKEND_VULKAN

// clang-format off
#include "shader_atmospheric_scattering.h"
// clang-format on

#include "btdatecheck.h"
#include "btglm.h"
#include "camera/camera_internal.h"
#include "renderer/gfx.h"
#include "renderer/gfx_vulkan/vk_buffer.h"
#include "renderer/gfx_vulkan/vk_image.h"
#include "renderer/gfx_vulkan_impl.h"
#include "shader/shader_support.h"
#include "shader_creation/shader_creation.h"
#include "vulkan/vulkan_core.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <tracy/Tracy.hpp>
#include <tracy/TracyVulkan.hpp>
#include <vector>


namespace TXP
{
namespace Shader
{

/// Struct for push constants.
struct Shader_atmospheric_scattering_push_constants  // @TODO: move this to gfx_vulkan_impl!!!  @AMEND: what is this message????????
{
    vec3 cam_position;
    float_t cam_z_far;

    uint32_t lut_depth_slice_idx;
    float_t atmosphere_height;
    float_t atmosphere_color_strength;
    float_t sun_radius;

    vec3 sun_direction;
};


// struct Shader_atmospheric_scattering::Impl
struct Shader_atmospheric_scattering::Impl
{
    Impl(TXP::Graphics::Impl& graphics)
        : g(graphics)
        , device(g.gfx.device)
        , allocator(g.gfx.allocator)
    {
        Shader_Support::fetch_compute_shader_info(k_name,
                                                  compute_entry_point_name,
                                                  thread_grp_sizes.width,
                                                  thread_grp_sizes.height,
                                                  thread_grp_sizes.depth);

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Descriptors.

        // Descriptor layouts.
        shader_pipeline.descriptor_layout = g.build_descriptor_layout(
            {
                { 0, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE } },
            },
            VK_SHADER_STAGE_COMPUTE_BIT,
            0);

        // Defer building descriptors.
        shader_pipeline.is_descriptor_set_valid = false;

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Pipeline.

        VkResult err;

        // Create pipeline layout.
        VkPushConstantRange push_constant_range{ .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
                                                 .size = sizeof(Shader_atmospheric_scattering_push_constants) };
        VkPipelineLayoutCreateInfo pipeline_layout_info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext = nullptr,
            .setLayoutCount = 1,
            .pSetLayouts = &shader_pipeline.descriptor_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push_constant_range,
        };

        err = vkCreatePipelineLayout(device,
                                     &pipeline_layout_info,
                                     nullptr,
                                     &shader_pipeline.pipeline_layout);
        if (err)
            throw std::runtime_error("Failed to create pipeline layout.");

        // Create pipeline.
        VkShaderModule shader_module{ g.load_shader_module(
            Shader_Creation::get_shader_module_path(k_name)) };

        VkPipelineShaderStageCreateInfo stage_info{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = nullptr,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = shader_module,
            .pName = compute_entry_point_name.c_str(),
            // .pSpecializationInfo = nullptr,  // @RESEARCH: research this if you want!
        };

        VkComputePipelineCreateInfo compute_pipeline_info{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .stage = stage_info,
            .layout = shader_pipeline.pipeline_layout,
        };

        err = vkCreateComputePipelines(device,
                                       VK_NULL_HANDLE,
                                       1,
                                       &compute_pipeline_info,
                                       nullptr,
                                       &shader_pipeline.pipeline);
        if (err)
            throw std::runtime_error("Failed to create compute pipeline.");

        // Cleanup.
        vkDestroyShaderModule(device, shader_module, nullptr);
    }

    ~Impl()
    {
        vkDestroyPipelineLayout(device, shader_pipeline.pipeline_layout, nullptr);
        vkDestroyPipeline(device, shader_pipeline.pipeline, nullptr);
    }

    void build_descriptor()
    {
        g.wait_until_gpu_idle();

        auto& sp{ shader_pipeline };

        // Reallocate.
        sp.descriptor_set_images.clear();
        sp.descriptor_set_images.reserve(1);

        // Build descriptors.
        sp.descriptor_set_images.emplace_back(&g.atmospheric_scattering_lut_image.get_image());

        sp.destination_image = &g.atmospheric_scattering_lut_image.get_image();

        // Allocate needed descriptors.
        if (sp.descriptor_set == VK_NULL_HANDLE)
        {
            sp.descriptor_set = g.global_descriptor_allocator.allocate(sp.descriptor_layout);
        }

        // Write descriptors.
        std::vector<std::pair<VkImageView, VkDescriptorType>> const image_views_w_desc_type{
            { g.atmospheric_scattering_lut_image.get_image_view(), VK_DESCRIPTOR_TYPE_STORAGE_IMAGE },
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

    std::string compute_entry_point_name;
    VkExtent3D thread_grp_sizes;

    uint32_t cur_lut_depth_slice_idx{ 0 };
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


// class Shader_atmospheric_scattering
Shader_atmospheric_scattering::Shader_atmospheric_scattering(void* graphics)
    : m_pimpl(std::make_unique<Impl>(*static_cast<TXP::Graphics::Impl*>(graphics)))
{
}

Shader_atmospheric_scattering::~Shader_atmospheric_scattering() = default;


void Shader_atmospheric_scattering::compute(Camera_internal const& camera, void* render_view_param)
{
    ZoneScoped;

    auto& p{ *m_pimpl };

    auto& render_view{ *static_cast<Graphics::Impl::Render_view_data*>(render_view_param) };
    assert(render_view.render_view_idx == 0);

    if (!p.shader_pipeline.is_descriptor_set_valid)
    {
        p.build_descriptor();
    }

    auto& gqcb{ p.g.get_current_frame().graphics_queue_command_buffer };
    auto cmd{ gqcb.get() };

    TracyVkZone(gqcb.get_tracy(), cmd, "Compute Shader_atmospheric_scattering");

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

    if (p.cur_lut_depth_slice_idx == 0)
    {
        p.g.get_directional_light_direction(p.cur_sun_direction);
    }

    Shader_atmospheric_scattering_push_constants push_consts;
    btglm_rvec3_to_vec3(cam_position, push_consts.cam_position);
    push_consts.cam_z_far = cam_znear_zfar[1];
    push_consts.lut_depth_slice_idx = p.cur_lut_depth_slice_idx;
    push_consts.atmosphere_height = 10'400;  // @HARDCODE
    push_consts.atmosphere_color_strength = 100;  // @HARDCODE
    push_consts.sun_radius = 0.15;  // @HARDCODE
    glm_vec3_copy(p.cur_sun_direction, push_consts.sun_direction);

    // Sanity check.
    if (!glm_eq(cam_position[0], push_consts.cam_position[0]) ||
        !glm_eq(cam_position[1], push_consts.cam_position[1]) ||
        !glm_eq(cam_position[2], push_consts.cam_position[2]))
    {
        throw std::runtime_error("you need to figure out the rvec3->vec3 conversion for the cam position here!!");
    }

    vkCmdPushConstants(cmd,
                       p.shader_pipeline.pipeline_layout,
                       VK_SHADER_STAGE_COMPUTE_BIT,
                       0,
                       sizeof(Shader_atmospheric_scattering_push_constants),
                       &push_consts);

    // Run.
    // @TODO: move this into a real function.
    static auto const k_cmd_dispatch_fn =
        [](VkCommandBuffer cmd, VkExtent3D dispatch_thread_sizes, VkExtent3D thread_group_sizes) {
            vkCmdDispatch(cmd,
                          (dispatch_thread_sizes.width + thread_group_sizes.width - 1) /
                              thread_group_sizes.width,
                          (dispatch_thread_sizes.height + thread_group_sizes.height - 1) /
                              thread_group_sizes.height,
                          (dispatch_thread_sizes.depth + thread_group_sizes.depth - 1) /
                              thread_group_sizes.depth);
        };

    auto compute_extent{ p.g.atmospheric_scattering_lut_image.get_evaluated_extent() };

    uint32_t const lut_depth_slices{ compute_extent.depth };
    compute_extent.depth = 1;  // only evaluate one depth slice at a time

    k_cmd_dispatch_fn(cmd, compute_extent, p.thread_grp_sizes);

    // Increment lut slice index.
    p.cur_lut_depth_slice_idx = ((p.cur_lut_depth_slice_idx + 1) % lut_depth_slices);

    // @NOTE: this gets transitioned before next image use, so no need for a
    //        `wait_until_completion()` step.
}

}  // namespace Shader
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
