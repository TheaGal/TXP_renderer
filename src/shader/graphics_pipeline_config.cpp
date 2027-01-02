#include "graphics_pipeline_config.h"

#include "debug/debug_render_job_internal.h"
#include "material_organizer/material_organizer.h"
#include "render_object/vertex.h"
#include "renderer/gfx_vulkan_impl.h"
#include "shader/shader_support.h"
#include "shader_creation/shader_creation.h"
#include "vulkan/vulkan_core.h"

#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>


namespace TXP
{

Shader::Vertex_input const& Shader::default_vertex_input()
{
    static Vertex_input const k_input{
        .vertex_binding = {
            .binding = 0,
            .stride = sizeof(Vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        },
        .vertex_attributes = {
            { .location = 0,
            .binding = 0,
            .format = VK_FORMAT_R32G32B32_SFLOAT,
            .offset = offsetof(Vertex, position_x) },
            { .location = 1,
            .binding = 0,
            .format = VK_FORMAT_R32G32B32_SFLOAT,
            .offset = offsetof(Vertex, normal_x) },
            { .location = 2,
            .binding = 0,
            .format = VK_FORMAT_R32G32_SFLOAT,
            .offset = offsetof(Vertex, uv_x) },
            { .location = 3,
            .binding = 0,
            .format = VK_FORMAT_R32G32B32A32_SFLOAT,
            .offset = offsetof(Vertex, tangent_x) },
        },
    };

    return k_input;
}

Shader::Vertex_input const& Shader::sprite_vertex_input()
{
    static Vertex_input const k_input{
        .vertex_binding = {
            .binding = 0,
            .stride = sizeof(Sprite_vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        },
        .vertex_attributes = {
            { .location = 0,
              .binding = 0,
              .format = VK_FORMAT_R32G32B32_SFLOAT,
              .offset = offsetof(Sprite_vertex, position) },
            { .location = 1,
              .binding = 0,
              .format = VK_FORMAT_R32G32_SFLOAT,
              .offset = offsetof(Sprite_vertex, uv) },
        },
    };

    return k_input;
}

Shader::Vertex_input const& Shader::debug_line_vertex_input()
{
    static Vertex_input const k_input{
        .vertex_binding = {
            .binding = 0,
            .stride = sizeof(debug::Debug_line_vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        },
        .vertex_attributes = {{ .location = 0,
              .binding = 0,
              .format = VK_FORMAT_R32G32B32_SFLOAT,
              .offset = offsetof(debug::Debug_line_vertex, position_x) },
            { .location = 1,
              .binding = 0,
              .format = VK_FORMAT_R32G32B32A32_SFLOAT,
              .offset = offsetof(debug::Debug_line_vertex, color_r) },
        },
    };

    return k_input;
}

Shader::Gfx_pipeline_config Shader::make_gfx_pipeline_config(
    uint32_t const push_consts_size,
    std::vector<VkDescriptorSetLayout>&& desc_layouts,
    Vertex_input const& vertex_input,
    VkFormat const color_attachment_format,
    VkFormat const depth_attachment_format,
    Gfx_pipeline_config::Kwargs const kwargs)
{
    Gfx_pipeline_config config;

    config.color_attachment_format = color_attachment_format;
    config.depth_attachment_format = depth_attachment_format;

    config.vertex_input_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &vertex_input.vertex_binding,
        .vertexAttributeDescriptionCount =
            static_cast<uint32_t>(vertex_input.vertex_attributes.size()),
        .pVertexAttributeDescriptions = vertex_input.vertex_attributes.data(),
    };

    config.input_assembly_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = (kwargs.use_line_topology ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                              : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
    };

    config.viewport_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };

    config.rasterization_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .depthClampEnable = (kwargs.enable_depth_clamp ? VK_TRUE : VK_FALSE),
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_BACK_BIT,
        .lineWidth = 1.0f,
    };

    config.multisample_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };

    config.depth_stencil_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = (kwargs.disable_depth_test ? VK_FALSE : VK_TRUE),
        .depthWriteEnable = (kwargs.disable_depth_write ? VK_FALSE : VK_TRUE),
        .depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL,  // Reverse depth.
    };

    config.push_constant_range = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
                                   .size = push_consts_size };
    config.desc_layouts = desc_layouts;

    config.kwargs = kwargs;

    return config;
}

namespace
{
std::vector<VkPipelineLayout> s_built_pipeline_layouts;
std::vector<VkPipeline> s_built_pipelines;
} // namespace

std::pair<VkPipelineLayout, VkPipeline> Shader::build_gfx_pipeline(
    char const* shader_name,
    void* graphics,
    Material_organizer* material_organizer,
    Gfx_pipeline_config&& config)
{
    auto& g{ *static_cast<TXP::Graphics::Impl*>(graphics) };

    VkPipelineLayout pipeline_layout;
    VkPipeline pipeline;

    if (material_organizer != nullptr)
        material_organizer->emplace_shader(shader_name);

    std::string vertex_entry_point_name;
    std::string fragment_entry_point_name;

    Shader_Support::fetch_graphics_shader_info(shader_name,
                                               vertex_entry_point_name,
                                               fragment_entry_point_name);

    VkResult err;

    // Create pipeline layout.
    VkPipelineLayoutCreateInfo pipeline_layout_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .setLayoutCount = static_cast<uint32_t>(config.desc_layouts.size()),
        .pSetLayouts = config.desc_layouts.data(),
        .pushConstantRangeCount = (config.push_constant_range.size > 0 ? 1u : 0u),
        .pPushConstantRanges =
            (config.push_constant_range.size > 0 ? &config.push_constant_range : nullptr),
    };

    err = vkCreatePipelineLayout(g.gfx.device, &pipeline_layout_info, nullptr, &pipeline_layout);
    if (err)
        throw std::runtime_error("Failed to create pipeline layout.");

    // Create pipeline.
    VkShaderModule shader_module{ g.load_shader_module(
        Shader_Creation::get_shader_module_path(shader_name)) };

    std::vector<VkPipelineShaderStageCreateInfo> stage_infos;
    stage_infos.reserve(2);

    stage_infos.emplace_back(VkPipelineShaderStageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .pNext = nullptr,
        .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = shader_module,
        .pName = vertex_entry_point_name.c_str(),
        // .pSpecializationInfo = nullptr,  // @RESEARCH: research this if you want!
    });
    stage_infos.emplace_back(VkPipelineShaderStageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .pNext = nullptr,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = shader_module,
        .pName = fragment_entry_point_name.c_str(),
        // .pSpecializationInfo = nullptr,  // @RESEARCH: research this if you want!
    });

    std::vector<VkDynamicState> dynamic_states{ VK_DYNAMIC_STATE_VIEWPORT,
                                                VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = static_cast<uint32_t>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };

    VkPipelineRenderingCreateInfo dynamic_rendering_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &config.color_attachment_format,
        .depthAttachmentFormat = config.depth_attachment_format,
    };

    VkPipelineColorBlendAttachmentState blend_attachment{ .colorWriteMask = 0xf };
    if (config.kwargs.enable_blending)
    {
        blend_attachment.blendEnable = VK_TRUE;
        blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
        blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }

    VkPipelineColorBlendStateCreateInfo color_blend_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment,
    };

    VkGraphicsPipelineCreateInfo graphics_pipeline_info{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &dynamic_rendering_info,
        .stageCount = static_cast<uint32_t>(stage_infos.size()),
        .pStages = stage_infos.data(),
        .pVertexInputState = &config.vertex_input_state,
        .pInputAssemblyState = &config.input_assembly_state,
        .pViewportState = &config.viewport_state,
        .pRasterizationState = &config.rasterization_state,
        .pMultisampleState = &config.multisample_state,
        .pDepthStencilState = &config.depth_stencil_state,
        .pColorBlendState = &color_blend_state,
        .pDynamicState = &dynamic_state,
        .layout = pipeline_layout,
    };

    err = vkCreateGraphicsPipelines(g.gfx.device,
                                    VK_NULL_HANDLE,
                                    1,
                                    &graphics_pipeline_info,
                                    nullptr,
                                    &pipeline);
    if (err)
        throw std::runtime_error("Failed to create graphics pipeline.");

    // Cleanup.
    vkDestroyShaderModule(g.gfx.device, shader_module, nullptr);

    s_built_pipeline_layouts.emplace_back(pipeline_layout);
    s_built_pipelines.emplace_back(pipeline);

    return { pipeline_layout, pipeline };
}

Shader::Compute_pipeline_config Shader::make_compute_pipeline_config(
    uint32_t const push_consts_size,
    std::vector<VkDescriptorSetLayout>&& desc_layouts)
{
    Compute_pipeline_config config;

    config.push_constant_range = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
                                   .size = push_consts_size };
    config.desc_layouts = desc_layouts;

    return config;
}

std::pair<VkPipelineLayout, VkPipeline> Shader::build_compute_pipeline(
    char const* shader_name,
    void* graphics,
    Compute_pipeline_config&& config,
    VkExtent3D& out_thread_group_sizes)
{
    auto& g{ *static_cast<TXP::Graphics::Impl*>(graphics) };

    VkPipelineLayout pipeline_layout;
    VkPipeline pipeline;

    std::string compute_entry_point_name;

    Shader_Support::fetch_compute_shader_info(shader_name,
                                              compute_entry_point_name,
                                              out_thread_group_sizes.width,
                                              out_thread_group_sizes.height,
                                              out_thread_group_sizes.depth);

    if (out_thread_group_sizes.width * out_thread_group_sizes.height *
            out_thread_group_sizes.depth <
        64)
        throw std::runtime_error(
            "Inefficiency in thread group size due to AMD having large wavefront size "
            "(subgroupSize = 64)");

    if (out_thread_group_sizes.width * out_thread_group_sizes.height *
            out_thread_group_sizes.depth >
        256)
        throw std::runtime_error(
            "Thread group sizes exceeds the min required amount for Vulkan 1.3 "
            "(maxComputeWorkGroupInvocations = 256)");

    VkResult err;

    // Create pipeline layout.
    VkPipelineLayoutCreateInfo pipeline_layout_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .setLayoutCount = static_cast<uint32_t>(config.desc_layouts.size()),
        .pSetLayouts = config.desc_layouts.data(),
        .pushConstantRangeCount = (config.push_constant_range.size > 0 ? 1u : 0u),
        .pPushConstantRanges =
            (config.push_constant_range.size > 0 ? &config.push_constant_range : nullptr),
    };

    err = vkCreatePipelineLayout(g.gfx.device, &pipeline_layout_info, nullptr, &pipeline_layout);
    if (err)
        throw std::runtime_error("Failed to create pipeline layout.");

    // Create pipeline.
    VkShaderModule shader_module{ g.load_shader_module(
        Shader_Creation::get_shader_module_path(shader_name)) };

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
        .layout = pipeline_layout,
    };

    err = vkCreateComputePipelines(g.gfx.device,
                                   VK_NULL_HANDLE,
                                   1,
                                   &compute_pipeline_info,
                                   nullptr,
                                   &pipeline);
    if (err)
        throw std::runtime_error("Failed to create compute pipeline.");

    // Cleanup.
    vkDestroyShaderModule(g.gfx.device, shader_module, nullptr);

    s_built_pipeline_layouts.emplace_back(pipeline_layout);
    s_built_pipelines.emplace_back(pipeline);

    return { pipeline_layout, pipeline };
}

void Shader::cmd_compute_dispatch(VkCommandBuffer cmd,
                                  VkExtent3D dispatch_thread_sizes,
                                  VkExtent3D thread_group_sizes)
{
    vkCmdDispatch(cmd,
                  std::max(1u,
                           (dispatch_thread_sizes.width + thread_group_sizes.width - 1) /
                               thread_group_sizes.width),
                  std::max(1u,
                           (dispatch_thread_sizes.height + thread_group_sizes.height - 1) /
                               thread_group_sizes.height),
                  std::max(1u,
                           (dispatch_thread_sizes.depth + thread_group_sizes.depth - 1) /
                               thread_group_sizes.depth));
}

void Shader::destroy_built_pipelines(VkDevice device)
{
    for (auto* pipeline_layout : s_built_pipeline_layouts)
        vkDestroyPipelineLayout(device, pipeline_layout, nullptr);

    for (auto* pipeline : s_built_pipelines)
        vkDestroyPipeline(device, pipeline, nullptr);
}

} // namespace TXP
