#if TXP_GFX_BACKEND_VULKAN

// clang-format off
#include "shader_gradient.h"
// clang-format on

#include "btlogger.h"
#include "material_organizer/material_organizer.h"
#include "renderer/gfx_vulkan/vk_image.h"
#include "renderer/gfx_vulkan_impl.h"
#include "shader/graphics_pipeline_config.h"
#include "vulkan/vulkan_core.h"

#include <memory>
#include <tracy/Tracy.hpp>


namespace TXP
{
namespace Shader
{

// struct Shader_gradient::Impl
struct Shader_gradient::Impl
{
    Impl(TXP::Material_organizer& mat_coll, TXP::Graphics::Impl& graphics)
        : material_organizer(mat_coll)
        , g(graphics)
        , device(g.gfx.device)
    {
        material_organizer.emplace_shader(k_name);

        // @TODO: for vv below vv pull out the `build_Descriptor_layout()` and
        //        `load_shader_module()` functions.

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Descriptors.

        // Descriptor layouts.
        shader_pipeline.descriptor_layout = g.build_descriptor_layout(
            {
                { 0, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE } },
            },
            VK_SHADER_STAGE_COMPUTE_BIT,
            0);

        // Descriptors.
        shader_pipeline.descriptor_set =
            g.global_descriptor_allocator.allocate(shader_pipeline.descriptor_layout);

        VkDescriptorImageInfo img_info{
            .imageView = g.render_views[0].color_image->get_image_view(),
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        };

        VkWriteDescriptorSet img_write{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext = nullptr,

            .dstSet = shader_pipeline.descriptor_set,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &img_info,
        };

        vkUpdateDescriptorSets(device, 1, &img_write, 0, nullptr);

        ////////////////////////////////////////////////////////////////////////////////////////////
        // Pipeline.

        // Create pipeline.
        auto pipeline_config = make_compute_pipeline_config(0,
                                                            {
                                                                shader_pipeline.descriptor_layout,
                                                            });

        std::tie(shader_pipeline.pipeline_layout, shader_pipeline.pipeline) =
            build_compute_pipeline(k_name, &g, std::move(pipeline_config), thread_grp_sizes);
    }


    TXP::Material_organizer& material_organizer;

    TXP::Graphics::Impl& g;
    VkDevice device;

    std::string compute_entry_point_name;
    VkExtent3D thread_grp_sizes;

    /// Shader pipeline info for this shader.
    struct Shader_pipeline
    {
        VkPipeline pipeline;
        VkPipelineLayout pipeline_layout;
        VkDescriptorSet descriptor_set;
        VkDescriptorSetLayout descriptor_layout;
    } shader_pipeline;
};


// class Shader_gradient
Shader_gradient::Shader_gradient(Material_organizer& material_organizer, void* graphics)
    : m_pimpl(
          std::make_unique<Impl>(material_organizer, *static_cast<TXP::Graphics::Impl*>(graphics)))
{
}

Shader_gradient::~Shader_gradient() = default;

void Shader_gradient::make_material(
    std::string const& material_name,
    std::unordered_map<std::string, std::string> const& shader_params)
{
    // Do nothing.
    BT_WARN("This material has no shader params.");

    m_pimpl->material_organizer.emplace_material(material_name, k_name);
}

void Shader_gradient::organize_materials()
{
    // Do nothing.
    BT_TRACE("Shader_gradient has no material collection.");
}

void Shader_gradient::allocate_per_instance_data_slots(
    std::vector<Render_object> const& render_object_list,
    std::vector<Render_object_model_mesh_reference>& out_model_mesh_ref_list,
    size_t& in_out_cur_modmesh_ref_idx)
{
    ZoneScoped;

    // Do nothing.
    // BT_TRACE("Shader_gradient has no per-instance data.");
}

void Shader_gradient::compute(void* render_frame)
{
    auto& p{ *m_pimpl };

    auto cmd{ p.g.get_current_frame().graphics_queue_command_buffer.get() };

    Vk_Image::Image::transition_to(
        cmd,
        { { &p.g.render_views[0].color_image->get_image(), VK_IMAGE_LAYOUT_GENERAL } });

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.shader_pipeline.pipeline);
    vkCmdBindDescriptorSets(cmd,
                            VK_PIPELINE_BIND_POINT_COMPUTE,
                            p.shader_pipeline.pipeline_layout,
                            0,
                            1, &p.shader_pipeline.descriptor_set,
                            0, nullptr);

    // Run.
    cmd_compute_dispatch(cmd, p.g.render_views[0].color_image->get_extent(), p.thread_grp_sizes);
}

}  // namespace Shader
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
