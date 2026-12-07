#if TXP_GFX_BACKEND_VULKAN

// clang-format off
#include "shader_pbr.h"
// clang-format on

#include "btglm.h"
#include "btlogger.h"
#include "material_organizer/material_organizer.h"
#include "renderer/gfx.h"
#include "renderer/gfx_vulkan/vk_buffer.h"
#include "renderer/gfx_vulkan/vk_image.h"
#include "renderer/gfx_vulkan_impl.h"
#include "shader/graphics_pipeline_config.h"
#include "vulkan/vulkan_core.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <tracy/Tracy.hpp>
#include <tuple>
#include <unordered_map>


namespace TXP
{
namespace Shader
{
namespace gpu_type
{
namespace
{

/// Material parameters for this shader.
struct Material_param_set
{
    vec4 base_color_factor                   = GLM_VEC4_ONE_INIT;
    float_t metallic_factor                  = 1.0f;
    float_t roughness_factor                 = 1.0f;
    uint32_t base_color_texture_idx          = (uint32_t)-1;
    uint32_t physical_descriptor_texture_idx = (uint32_t)-1;
    uint32_t normal_texture_idx              = (uint32_t)-1;
    uint32_t occlusion_texture_idx           = (uint32_t)-1;
    uint32_t emissive_texture_idx            = (uint32_t)-1;
    uint32_t pad0;
    vec4 uv_offset_tiling                    = { 0, 0, 1, 1 };
};
static_assert(offsetof(Material_param_set, base_color_factor) % k_vec4_alignment == 0);
static_assert(offsetof(Material_param_set, uv_offset_tiling) % k_vec4_alignment == 0);

}  // namespace
}  // namespace gpu_type

/// Struct for push constants.
struct Shader_pbr_push_constants  // @TODO: move this to gfx_vulkan_impl!!!
{
    VkDeviceAddress environment_data_dev_addr;
    VkDeviceAddress lighting_data_dev_addr;
    VkDeviceAddress per_instance_data_collection_dev_addr;
    VkDeviceAddress model_transform_set_dev_addr;
    VkDeviceAddress material_param_set_collection_dev_addr;
    uint32_t lighting_mode;
};

// struct Shader_pbr::Impl
struct Shader_pbr::Impl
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
            make_gfx_pipeline_config(sizeof(Shader_pbr_push_constants),
                                     {
                                         g.shadow_atlas_texture_descriptor_layout,
                                         g.all_textures_descriptor_layout,
                                     },
                                     default_vertex_input(),
                                     g.render_views[0].color_image->get_format(),
                                     g.render_views[0].depth_image->get_format(),
                                     {});

        std::tie(shader_pipeline.pipeline_layout, shader_pipeline.pipeline) =
            build_gfx_pipeline(k_name, &g, &material_organizer, std::move(pipeline_config));
    }

    ~Impl()
    {
        vkDestroyPipelineLayout(device, shader_pipeline.pipeline_layout, nullptr);
        vkDestroyPipeline(device, shader_pipeline.pipeline, nullptr);
        if (material_param_set_collection_buffer.is_created())
            material_param_set_collection_buffer.destroy();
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

    // Parameters for a material.
    std::unordered_map<std::string, size_t> material_name_to_idx_map;
    std::vector<gpu_type::Material_param_set> material_param_sets;
    Vk_Buffer::Allocated_buffer material_param_set_collection_buffer;

    // Drawing list.
    std::array<size_t, 2> draw_inst_list_start_end;  // End is exclusive.
};


// class Shader_pbr
Shader_pbr::Shader_pbr(
    Material_organizer& material_organizer,
    Render_model_data_collection& render_model_data_collection,
    void* graphics)
    : m_pimpl(std::make_unique<Impl>(material_organizer,
                                     render_model_data_collection,
                                     *static_cast<TXP::Graphics::Impl*>(graphics)))
{
}

Shader_pbr::~Shader_pbr() = default;

void Shader_pbr::make_material(
    std::string const& material_name,
    std::unordered_map<std::string, std::string> const& shader_params)
{
    gpu_type::Material_param_set new_param_set;

    for (auto const& [param_key, param_val] : shader_params)
    {
        // Helper func.
        static auto const k_str_to_vecN_fn =
            [](std::string const& str, float_t* vecN, uint32_t const n) {
                std::istringstream iss(str);
                for (uint32_t i = 0; i < n; i++)
                {
                    iss >> vecN[i];
                }
            };

        // Process params.
        if (param_key == "base_color_factor")
        {
            k_str_to_vecN_fn(param_val, new_param_set.base_color_factor, 4);
        }
        else if (param_key == "metallic_factor")
        {
            k_str_to_vecN_fn(param_val, &new_param_set.metallic_factor, 1);
        }
        else if (param_key == "roughness_factor")
        {
            k_str_to_vecN_fn(param_val, &new_param_set.roughness_factor, 1);
        }
        else if (param_key == "base_color_texture")
        {
            new_param_set.base_color_texture_idx = m_pimpl->g.texture_entries.at(param_val).gpu_idx;
        }
        else if (param_key == "physical_descriptor_texture")
        {
            new_param_set.physical_descriptor_texture_idx =
                m_pimpl->g.texture_entries.at(param_val).gpu_idx;
        }
        else if (param_key == "normal_texture")
        {
            new_param_set.normal_texture_idx = m_pimpl->g.texture_entries.at(param_val).gpu_idx;
        }
        else if (param_key == "occlusion_texture")
        {
            new_param_set.occlusion_texture_idx = m_pimpl->g.texture_entries.at(param_val).gpu_idx;
        }
        else if (param_key == "emissive_texture")
        {
            new_param_set.emissive_texture_idx = m_pimpl->g.texture_entries.at(param_val).gpu_idx;
        }
        else if (param_key == "uv_offset_tiling")
        {
            k_str_to_vecN_fn(param_val, new_param_set.uv_offset_tiling, 4);
        }
        else
            BT_WARNF("Unknown shader param: %s", param_key.c_str());
    }

    m_pimpl->material_name_to_idx_map.emplace(material_name, m_pimpl->material_param_sets.size());
    m_pimpl->material_param_sets.emplace_back(std::move(new_param_set));

    m_pimpl->material_organizer.emplace_material(material_name, k_name);
}

void Shader_pbr::organize_materials()
{
    if (m_pimpl->material_param_sets.empty())
    {
        BT_WARN("There are no materials registered with this shader.");
        return;
    }

    // Create buffer.
    m_pimpl->material_param_set_collection_buffer.create(
        m_pimpl->device,
        m_pimpl->allocator,
        sizeof(gpu_type::Material_param_set) * m_pimpl->material_param_sets.size(),
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT);

    // Upload data.
    char* buffer_addr{ static_cast<char*>(
        m_pimpl->material_param_set_collection_buffer.get_p_mapped_data()) };

    for (auto const& mat_params : m_pimpl->material_param_sets)
    {
        std::memcpy(buffer_addr, &mat_params, sizeof(mat_params));
        buffer_addr += sizeof(mat_params);
    }
}

void Shader_pbr::allocate_per_instance_data_slots(
    std::vector<Render_object> const& render_object_list,
    std::vector<Render_object_model_mesh_reference>& out_model_mesh_ref_list,
    size_t& in_out_cur_modmesh_ref_idx)
{
    ZoneScoped;

    m_pimpl->draw_inst_list_start_end.front() = in_out_cur_modmesh_ref_idx;

    uint16_t render_obj_idx{ 0 };
    for (auto const& rend_obj : render_object_list)
    {
        auto rend_model_idx{
            m_pimpl->render_model_data_collection.translate_to_static_model_data_set_idx(
                rend_obj.render_model_idx)
        };

        // Find number of instances needed for the model.
        auto const& model{ m_pimpl->render_model_data_collection.get_static_model_data_set(
            rend_model_idx) };
        size_t num_meshes_in_model{ model.meshes.size() };

        // Collect meshes for this shader.
        bool use_all_meshes{ rend_obj.sub_mesh_idx == (uint16_t)-1 };

        auto this_shader_id{ m_pimpl->material_organizer.get_shader_id(k_name) };
        auto const& material_palette{ m_pimpl->material_organizer.get_material_palette(
            rend_obj.material_palette_idx) };

        for (size_t mesh_idx = (use_all_meshes ? 0 : rend_obj.sub_mesh_idx);
             mesh_idx < num_meshes_in_model;
             mesh_idx++)
        {
            auto const& material{ material_palette.at(mesh_idx) };
            if (material.shader_id == this_shader_id)
            {   // Uses this shader!
                auto& modmesh_ref_entry{ out_model_mesh_ref_list[in_out_cur_modmesh_ref_idx++] };
                modmesh_ref_entry.render_obj_idx = render_obj_idx;
                modmesh_ref_entry.model_mesh_idx = mesh_idx;
            }

            if (!use_all_meshes)
                break;
        }

        render_obj_idx++;
    }

    m_pimpl->draw_inst_list_start_end.back() = in_out_cur_modmesh_ref_idx;
}

void Shader_pbr::draw(std::vector<Render_object> const& render_object_list,
                      std::vector<Render_object_model_mesh_reference> const& model_mesh_ref_list,
                      void* render_view_param,
                      Lighting_mode const lighting_mode,
                      Render_layer const render_layer_mask)
{
    ZoneScoped;

    auto& p{ *m_pimpl };
    if (p.draw_inst_list_start_end.back() - p.draw_inst_list_start_end.front() == 0)
        return;  // Nothing to draw. Exit early.

    auto& render_view{ *static_cast<Graphics::Impl::Render_view_data*>(render_view_param) };

    auto& current_frame{ p.g.get_current_frame() };
    auto cmd{ current_frame.graphics_queue_command_buffer.get() };

    TracyVkZone(current_frame.graphics_queue_command_buffer.get_tracy(),
                cmd,
                "Draw Shader_pbr");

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
    vkCmdBindDescriptorSets(cmd,
                            VK_PIPELINE_BIND_POINT_GRAPHICS,
                            p.shader_pipeline.pipeline_layout,
                            0,
                            1, &p.g.shadow_atlas_texture_descriptor_set,
                            0, nullptr);
    vkCmdBindDescriptorSets(cmd,
                            VK_PIPELINE_BIND_POINT_GRAPHICS,
                            p.shader_pipeline.pipeline_layout,
                            1,
                            1, &p.g.all_textures_descriptor_set,
                            0, nullptr);


    Shader_pbr_push_constants push_consts{
        .environment_data_dev_addr =
            current_frame.environment_data_buffers[render_view.render_view_idx]
                .get_device_address(),
        .lighting_data_dev_addr = current_frame.lighting_data_buffer.get_device_address(),
        .per_instance_data_collection_dev_addr =
            current_frame.per_instance_data_collection_buffer.get_device_address(),
        .model_transform_set_dev_addr =
            current_frame.model_transform_set_buffer.get_device_address(),
        .material_param_set_collection_dev_addr =
            p.material_param_set_collection_buffer.get_device_address(),
        .lighting_mode = static_cast<uint32_t>(lighting_mode),
    };
    vkCmdPushConstants(cmd,
                       p.shader_pipeline.pipeline_layout,
                       VK_SHADER_STAGE_VERTEX_BIT,
                       0,
                       sizeof(Shader_pbr_push_constants),
                       &push_consts);

    // Combined model binding state.
    int32_t bound_combined_model{ -1 };  // -1:unbound  0:static-model  1:deformed-model
    int32_t num_combined_model_binding_changes{ 0 };

    // Render instances.
    for (bool const using_static_model : { true, false })
    {
        auto& using_model{ using_static_model ? p.g.combined_static_model
                                              : p.g.combined_deformed_model };
        bool bound_using_model{ false };

        for (auto draw_instance = p.draw_inst_list_start_end.front();
             draw_instance < p.draw_inst_list_start_end.back();
             draw_instance++)
        {
            auto const& modmesh_ref{ model_mesh_ref_list[draw_instance] };
            auto const& rend_obj{ render_object_list[modmesh_ref.render_obj_idx] };

            if (!rend_obj.is_visible || (rend_obj.layer & render_layer_mask) == 0)
                continue;

            bool is_static_model{ p.render_model_data_collection.is_static_model_idx(
                rend_obj.render_model_idx) };
            
            if (is_static_model != using_static_model)
                continue;  // Skip this draw instance since wrong model bound rn.

            // Bind combined model if not done so already.
            if (!bound_using_model)
            {
                using_model.bind(cmd);
                bound_using_model = true;
            }

            // Draw single model.
            auto const& model{ is_static_model
                                   ? p.render_model_data_collection.get_static_model_data_set(
                                         rend_obj.render_model_idx)
                                   : p.render_model_data_collection
                                         .get_deformed_model_data_set(rend_obj.render_model_idx)
                                         .deformed_model };
            vkCmdDrawIndexed(cmd,
                             model.meshes[modmesh_ref.model_mesh_idx].indices.size(),
                             1,
                             model.first_index_offsets[modmesh_ref.model_mesh_idx],
                             model.vertex_index_offset,
                             draw_instance);
        }
    }
}

}  // namespace Shader
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
