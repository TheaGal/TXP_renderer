#if TXP_GFX_BACKEND_VULKAN

// clang-format off
#include "shader_debug_color_grad_line.h"
// clang-format on

#include "btglm.h"
#include "btlogger.h"
#include "debug/debug_render_job_internal.h"
#include "material_organizer/material_organizer.h"
#include "renderer/gfx.h"
#include "renderer/gfx_vulkan/vk_buffer.h"
#include "renderer/gfx_vulkan/vk_image.h"
#include "renderer/gfx_vulkan_impl.h"
#include "shader/graphics_pipeline_config.h"
#include "vulkan/vulkan_core.h"

#include <cassert>
#include <cstddef>
#include <cstring>
#include <memory>
#include <tracy/Tracy.hpp>
#include <unordered_map>


namespace TXP
{
namespace Shader
{

/// Struct for push constants.
struct Shader_debug_color_grad_line_push_constants
{
    VkDeviceAddress environment_data_dev_addr;
};

// struct Shader_debug_color_grad_line::Impl
struct Shader_debug_color_grad_line::Impl
{
    Impl(TXP::Material_organizer& mat_coll,
         TXP::Render_model_data_collection& rend_mod_data_coll,
         TXP::Graphics::Impl& graphics)
        : material_organizer(mat_coll)
        , render_model_data_collection(rend_mod_data_coll)
        , g(graphics)
        , device(g.gfx.device)
        , allocator(g.gfx.allocator)
    {
        // Create pipeline.
        auto pipeline_config =
            make_gfx_pipeline_config(sizeof(Shader_debug_color_grad_line_push_constants),
                                     {},
                                     debug_line_vertex_input(),
                                     g.render_views[0].color_image->get_format(),
                                     g.render_views[0].depth_image->get_format(),
                                     {
                                         .use_line_topology = true,
                                     });

        std::tie(shader_pipeline.pipeline_layout, shader_pipeline.pipeline) =
            build_gfx_pipeline(k_name, &g, &material_organizer, std::move(pipeline_config));
    }

    ~Impl()
    {
        vkDestroyPipelineLayout(device, shader_pipeline.pipeline_layout, nullptr);
        vkDestroyPipeline(device, shader_pipeline.pipeline, nullptr);
        debug_lines_vertex_buffer.destroy();
    }


    TXP::Material_organizer& material_organizer;
    TXP::Render_model_data_collection& render_model_data_collection;

    TXP::Graphics::Impl& g;
    VkDevice device;
    VmaAllocator allocator;

    std::string vertex_entry_point_name;
    std::string fragment_entry_point_name;

    /// Shader pipeline info for this shader.
    struct Shader_pipeline
    {
        VkPipeline pipeline;
        VkPipelineLayout pipeline_layout;
    } shader_pipeline;

    // Vertex buffer for all lines.
    Vk_Buffer::Allocated_buffer debug_lines_vertex_buffer;
    static constexpr size_t vertex_buffer_page_size{ 1024 };
    size_t vertex_buffer_current_size{ vertex_buffer_page_size };
    size_t num_vertexes_to_draw;
};


// class Shader_debug_color_grad_line
Shader_debug_color_grad_line::Shader_debug_color_grad_line(
    Material_organizer& material_organizer,
    Render_model_data_collection& render_model_data_collection,
    void* graphics)
    : m_pimpl(std::make_unique<Impl>(material_organizer,
                                     render_model_data_collection,
                                     *static_cast<TXP::Graphics::Impl*>(graphics)))
{
}

Shader_debug_color_grad_line::~Shader_debug_color_grad_line() = default;

void Shader_debug_color_grad_line::make_material(
    std::string const& material_name,
    std::unordered_map<std::string, std::string> const& shader_params)
{
    // Do nothing.
    BT_WARN("This material has no shader params.");

    m_pimpl->material_organizer.emplace_material(material_name, k_name);
}

void Shader_debug_color_grad_line::organize_materials()
{
    // Create buffer.
    m_pimpl->debug_lines_vertex_buffer.create(
        m_pimpl->device,
        m_pimpl->allocator,
        m_pimpl->vertex_buffer_current_size,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT);

    // @NOTE: upload data happens on-demand.
}

void Shader_debug_color_grad_line::allocate_per_instance_data_slots(
    std::vector<Render_object> const& render_object_list,
    std::vector<Render_object_model_mesh_reference>& out_model_mesh_ref_list,
    size_t& in_out_cur_modmesh_ref_idx)
{
    ZoneScoped;

    (void)render_object_list;
    (void)out_model_mesh_ref_list;
    (void)in_out_cur_modmesh_ref_idx;

    // Resize buffer if needed.
    m_pimpl->num_vertexes_to_draw = (debug::calc_num_debug_lines() * 2);
    size_t vertex_size_requirement{ sizeof(debug::Debug_line_vertex) *
                                    m_pimpl->num_vertexes_to_draw };

    bool vertex_buffer_resize_needed{ false };
    while (vertex_size_requirement > m_pimpl->vertex_buffer_current_size)
    {
        m_pimpl->vertex_buffer_current_size += Impl::vertex_buffer_page_size;
        vertex_buffer_resize_needed = true;
    }

    if (vertex_buffer_resize_needed)
    {
        m_pimpl->g.wait_until_gpu_idle();

        m_pimpl->debug_lines_vertex_buffer.destroy();
        m_pimpl->debug_lines_vertex_buffer.create(
            m_pimpl->device,
            m_pimpl->allocator,
            m_pimpl->vertex_buffer_current_size,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }

    // Write to vertex buffer.
    debug::write_debug_line_mem(m_pimpl->debug_lines_vertex_buffer.get_p_mapped_data());
}

void Shader_debug_color_grad_line::draw(
    std::vector<Render_object> const& render_object_list,
    std::vector<Render_object_model_mesh_reference> const& model_mesh_ref_list,
    void* render_view_param)
{
    ZoneScoped;

    (void)render_object_list;
    (void)model_mesh_ref_list;

    auto& p{ *m_pimpl };

    auto& render_view{ *static_cast<Graphics::Impl::Render_view_data*>(render_view_param) };

    auto& current_frame{ p.g.get_current_frame() };
    auto cmd{ current_frame.graphics_queue_command_buffer.get() };

    TracyVkZone(current_frame.graphics_queue_command_buffer.get_tracy(),
                cmd,
                "Draw Shader_debug_color_grad_line");

    // Render.
    VkViewport viewport{ .width = static_cast<float_t>(render_view.color_image->get_extent().width),
                         .height =
                             static_cast<float_t>(render_view.color_image->get_extent().height),
                         .minDepth = 0.0f,
                         .maxDepth = 1.0f };
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{ .extent{ .width = render_view.color_image->get_extent().width,
                               .height = render_view.color_image->get_extent().height } };
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.shader_pipeline.pipeline);
    // @THEA: this is unneeded.
    // vkCmdBindDescriptorSets(cmd,
    //                         VK_PIPELINE_BIND_POINT_GRAPHICS,
    //                         p.shader_pipeline.pipeline_layout,
    //                         0,
    //                         1, &p.g.all_textures_descriptor_set,
    //                         0, nullptr);


    Shader_debug_color_grad_line_push_constants push_consts{
        .environment_data_dev_addr =
            current_frame.environment_data_buffers[render_view.render_view_idx]
                .get_device_address(),
    };
    vkCmdPushConstants(cmd,
                       p.shader_pipeline.pipeline_layout,
                       VK_SHADER_STAGE_VERTEX_BIT,
                       0,
                       sizeof(Shader_debug_color_grad_line_push_constants),
                       &push_consts);

    // Render lines.
    VkDeviceSize offset{ 0 };
    vkCmdBindVertexBuffers(cmd, 0, 1, &p.debug_lines_vertex_buffer.get_buffer(), &offset);

    vkCmdDraw(cmd, p.num_vertexes_to_draw, 1, 0, 0);
}

}  // namespace Shader
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
