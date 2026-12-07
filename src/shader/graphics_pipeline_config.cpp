#include "graphics_pipeline_config.h"

#include "render_object/vertex.h"
#include "vulkan/vulkan_core.h"

#include <array>
#include <cstdint>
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
    assert(false);
}

Shader::Vertex_input const& Shader::debug_line_vertex_input()
{
    assert(false);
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

std::pair<VkPipelineLayout, VkPipeline> Shader::build_gfx_pipeline(
    char const* shader_name,
    Material_organizer& material_organizer,
    Gfx_pipeline_config&& config)
{
    material_organizer.emplace_shader(shader_name);

    Shader_Support::fetch_graphics_shader_info(shader_name,
                                                vertex_entry_point_name,
                                                fragment_entry_point_name);

    ////////////////////////////////////////////////////////////////////////////////////////////
    // Pipeline.

    VkResult err;

    // Create pipeline layout.
    VkPushConstantRange push_constant_range{ .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
                                                .size = sizeof(Shader_pbr_push_constants) };
    VkDescriptorSetLayout desc_layouts[]{ g.shadow_atlas_texture_descriptor_layout,
                                            g.all_textures_descriptor_layout };
    VkPipelineLayoutCreateInfo pipeline_layout_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .setLayoutCount = 2,
        .pSetLayouts = desc_layouts,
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
    VkVertexInputBindingDescription vertex_binding{ .binding = 0,
                                                    .stride = sizeof(Vertex),
                                                    .inputRate = VK_VERTEX_INPUT_RATE_VERTEX, };
    std::vector<VkVertexInputAttributeDescription> vertex_attributes{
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
    };
    VkPipelineVertexInputStateCreateInfo vertex_input_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &vertex_binding,
        .vertexAttributeDescriptionCount = static_cast<uint32_t>(vertex_attributes.size()),
        .pVertexAttributeDescriptions = vertex_attributes.data(),
    };

    VkPipelineInputAssemblyStateCreateInfo input_assembly_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };

    VkShaderModule shader_module{ g.load_shader_module(
        Shader_Creation::get_shader_module_path(k_name)) };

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

    VkPipelineViewportStateCreateInfo viewport_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    std::vector<VkDynamicState> dynamic_states{ VK_DYNAMIC_STATE_VIEWPORT,
                                                VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = static_cast<uint32_t>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };

    VkPipelineDepthStencilStateCreateInfo depth_stencil_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL,  // Reverse depth.
    };

    std::vector<VkFormat> color_attachment_formats{
        g.render_views[0].color_image->get_format(),
    };
    VkPipelineRenderingCreateInfo dynamic_rendering_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = static_cast<uint32_t>(color_attachment_formats.size()),
        .pColorAttachmentFormats = color_attachment_formats.data(),
        .depthAttachmentFormat = g.render_views[0].depth_image->get_format(),
    };

    VkPipelineColorBlendAttachmentState blend_attachment{ .colorWriteMask = 0xf, };
    VkPipelineColorBlendStateCreateInfo color_blend_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment,
    };
    VkPipelineRasterizationStateCreateInfo rasterization_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .cullMode = VK_CULL_MODE_BACK_BIT,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo multisample_state{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };

    VkGraphicsPipelineCreateInfo graphics_pipeline_info{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &dynamic_rendering_info,
        .stageCount = static_cast<uint32_t>(stage_infos.size()),
        .pStages = stage_infos.data(),
        .pVertexInputState = &vertex_input_state,
        .pInputAssemblyState = &input_assembly_state,
        .pViewportState = &viewport_state,
        .pRasterizationState = &rasterization_state,
        .pMultisampleState = &multisample_state,
        .pDepthStencilState = &depth_stencil_state,
        .pColorBlendState = &color_blend_state,
        .pDynamicState = &dynamic_state,
        .layout = shader_pipeline.pipeline_layout,
    };

    err = vkCreateGraphicsPipelines(device,
                                    VK_NULL_HANDLE,
                                    1,
                                    &graphics_pipeline_info,
                                    nullptr,
                                    &shader_pipeline.pipeline);
    if (err)
        throw std::runtime_error("Failed to create graphics pipeline.");

    // Cleanup.
    vkDestroyShaderModule(device, shader_module, nullptr);
}

} // namespace TXP
