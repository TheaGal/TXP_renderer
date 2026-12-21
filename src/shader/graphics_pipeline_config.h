#pragma once

#include "vulkan/vulkan_core.h"  // @TODO: make this have no vulkan code here (gfx agnostic!)

#include <cstdint>
#include <utility>
#include <vector>


namespace TXP
{

struct Material_organizer;  // forward decl

namespace Shader
{

/// All info needed to make a graphics pipeline.
struct Gfx_pipeline_config
{
    VkFormat color_attachment_format;
    VkFormat depth_attachment_format;
    VkPipelineVertexInputStateCreateInfo vertex_input_state;
    VkPipelineInputAssemblyStateCreateInfo input_assembly_state;
    VkPipelineViewportStateCreateInfo viewport_state;
    VkPipelineRasterizationStateCreateInfo rasterization_state;
    VkPipelineMultisampleStateCreateInfo multisample_state;
    VkPipelineDepthStencilStateCreateInfo depth_stencil_state;

    VkPushConstantRange push_constant_range;
    std::vector<VkDescriptorSetLayout> desc_layouts;

    /// Keyword arguments (@NOTE: kwargs are false by default always)
    struct Kwargs
    {
        bool use_line_topology{ false };
        bool enable_blending{ false };
        bool disable_depth_test{ false };
        bool disable_depth_write{ false };
        bool enable_depth_clamp{ false };
    } kwargs;
};

/// Memory metadata for vertex input info.
struct Vertex_input
{
    VkVertexInputBindingDescription vertex_binding;
    std::vector<VkVertexInputAttributeDescription> vertex_attributes;
};

// Vertex input presets.
Vertex_input const& default_vertex_input();
Vertex_input const& sprite_vertex_input();
Vertex_input const& debug_line_vertex_input();

/// Creates pipeline config for graphics.
Gfx_pipeline_config make_gfx_pipeline_config(
    uint32_t const push_consts_size,
    std::vector<VkDescriptorSetLayout>&& desc_layouts,
    Vertex_input const& vertex_input,
    VkFormat const color_attachment_format,
    VkFormat const depth_attachment_format,
    Gfx_pipeline_config::Kwargs const kwargs);

/// Builds a graphics pipeline.
std::pair<VkPipelineLayout, VkPipeline> build_gfx_pipeline(char const* shader_name,
                                                           void* graphics,
                                                           Material_organizer* material_organizer,
                                                           Gfx_pipeline_config&& config);

/// All info needed to make a compute pipeline.
struct Compute_pipeline_config
{
    VkPushConstantRange push_constant_range;
    std::vector<VkDescriptorSetLayout> desc_layouts;
};

/// Creates pipeline config for compute.
Compute_pipeline_config make_compute_pipeline_config(
    uint32_t const push_consts_size,
    std::vector<VkDescriptorSetLayout>&& desc_layouts);

/// Builds a compute pipeline.
std::pair<VkPipelineLayout, VkPipeline> build_compute_pipeline(char const* shader_name,
                                                               void* graphics,
                                                               Compute_pipeline_config&& config,
                                                               VkExtent3D& out_thread_group_sizes);

/// Simple wrapper for dispatch compute shader.
void cmd_compute_dispatch(VkCommandBuffer cmd,
                          VkExtent3D dispatch_thread_sizes,
                          VkExtent3D thread_group_sizes);

/// Tears down all built pipelines.
void destroy_built_pipelines(VkDevice device);

} // namespace Shader
} // namespace TXP
