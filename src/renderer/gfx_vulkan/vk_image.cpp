#if TXP_GFX_BACKEND_VULKAN

#include "vk_image.h"

// clang-format off
#include "vulkan/vulkan_core.h"
#include <vk_mem_alloc.h>
// clang-format on

#include "../gfx_vulkan_impl.h" // for Graphics::Impl::Command_buffer  @TODO: make its own file
#include "btdatecheck.h"
#include "btlogger.h"
#include "vk_structs.h"

#include <cmath>
#include <cstdint>
#include <list>
#include <stdexcept>
#include <vector>


namespace TXP
{
namespace Vk_Image
{

/// class Image
Image::Image(VkImage img, VkImageAspectFlags aspect_mask)
    : m_img(img)
    , m_aspect_mask(aspect_mask)
{
}


/*static*/ void Image::transition_to(VkCommandBuffer cmd,
                                     std::vector<std::pair<Image*, VkImageLayout>>&& new_layouts)
{
    // @NOTE: even if the old and new layouts are the same, run the pipeline barrier.

    // @TODO: in the future if there were no computes, or graphics draw operations, or blits, or
    //        copies onto this image, if the layout doesn't change, then skip the transition bc it's
    //        not needed.  -Thea 2026/02/15

    std::vector<VkImageMemoryBarrier2> image_barriers;
    image_barriers.reserve(new_layouts.size());

    for (auto [img, new_layout] : new_layouts)
        image_barriers.emplace_back(VkImageMemoryBarrier2{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .pNext = nullptr,

            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT,

            .oldLayout = img->m_current_layout,
            .newLayout = new_layout,

            .image = img->m_img,
            .subresourceRange = Vk_Structs::txp_vk_image_subresource_range(img->m_aspect_mask),
        });

    VkDependencyInfo dep_info{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,

        .imageMemoryBarrierCount = static_cast<uint32_t>(image_barriers.size()),
        .pImageMemoryBarriers = image_barriers.data(),
    };

    vkCmdPipelineBarrier2(cmd, &dep_info);

    for (auto [img, new_layout] : new_layouts)
        img->m_current_layout = new_layout;
}

VkImage Image::get()
{
    return m_img;
}

VkImageLayout Image::get_layout()
{
    return m_current_layout;
}


/// class Allocated_image
namespace
{
static std::list<Allocated_image> s_created_images;  // need to preserve reference stability
}

/*static*/ void Allocated_image::set_vk_props(VkPhysicalDevice physical_device,
                                              VkDevice device,
                                              VmaAllocator allocator)
{
    s_physical_device = physical_device;
    s_device = device;
    s_allocator = allocator;
    assert(s_created_images.empty());
    s_created_images.clear();
}

/*static*/ void Allocated_image::set_render_view_sizes(
    std::vector<Render_view_size> const& render_view_sizes)
{
    s_render_view_sizes.resize(render_view_sizes.size());

    for (uint32_t i = 0; i < render_view_sizes.size(); i++)
    {
        if (render_view_sizes[i].width <= 0 || render_view_sizes[i].height <= 0)
        {
            throw std::runtime_error("Render view size must be >=1");
        }

        s_render_view_sizes[i].width = render_view_sizes[i].width;
        s_render_view_sizes[i].height = render_view_sizes[i].height;
        s_render_view_sizes[i].depth = 1;
    }
}

/*static*/ void Allocated_image::update_render_view_size_based_images(size_t const render_view_idx)
{
    // @THEA: why do you need this mem test??!? iterating over the std::list is only for when we're
    //        recreating the swapchain or tearing down!!
#define VK_IMAGE_DO_STD_LIST_MEM_ADDR_DIFF_TEST 0
#if VK_IMAGE_DO_STD_LIST_MEM_ADDR_DIFF_TEST
    bool first{ true };
    uintptr_t prev_memaddr;  // @DEBUG: get std::list mem jumping stats
#endif // VK_IMAGE_DO_STD_LIST_MEM_ADDR_DIFF_TEST

    // Find render view size dependant images for render view.
    for (auto& image : s_created_images)
    {
    #if VK_IMAGE_DO_STD_LIST_MEM_ADDR_DIFF_TEST
        // Mem jump stats.
        auto const cur_memaddr{ reinterpret_cast<uintptr_t>(&image) };
        if (!first)
        {
            uintptr_t const addr_diff{ cur_memaddr > prev_memaddr ? cur_memaddr - prev_memaddr
                                                                  : prev_memaddr - cur_memaddr };
            BT_INFOF("std::list memaddr diff (sizeof(Allocated_image) = %lu) : %" PRIuPTR,
                     sizeof(Allocated_image),
                     addr_diff);
        }
        prev_memaddr = cur_memaddr;
        first = false;
    #endif // VK_IMAGE_DO_STD_LIST_MEM_ADDR_DIFF_TEST

        // Rebuild.
        if (image.m_params.input_extent.rel_to_size_of_rend_view_idx == render_view_idx)
        {
            image.teardown_image();
            image.setup_image();
        }
    }
}

/*static*/ void Allocated_image::teardown_render_view_size_based_images(
    size_t const render_view_idx)
{
    // Find render view size dependant images for render view.
    for (auto& image : s_created_images)
    {
        // Teardown
        if (image.m_params.input_extent.rel_to_size_of_rend_view_idx == render_view_idx)
            image.teardown_image();
    }
}

/*static*/ Allocated_image* Allocated_image::create_image_2d(VkFormat format,
                                                             Image_extent_2d extent,
                                                             VkImageUsageFlags usage_flags)
{
    if ((usage_flags & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0)
        throw std::runtime_error("Usage flags has depth stencil attachment.");

    return &create_image({
        .image_type = VK_IMAGE_TYPE_2D,
        .image_view_type = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .input_extent =
            Image_extent_3d{ .width = extent.width,
                             .height = extent.height,
                             .depth = 1,
                             .rel_to_size_of_rend_view_idx = extent.rel_to_size_of_rend_view_idx },
        .mip_levels = 1,
        .array_layers = 1,
        .msaa_samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage_flags = usage_flags,
        .image_aspect_flags = VK_IMAGE_ASPECT_COLOR_BIT,
        .image_view_aspect_flags = VK_IMAGE_ASPECT_COLOR_BIT,
    });
}

/*static*/ Allocated_image* Allocated_image::create_image_depth_buffer(Image_extent_2d extent)
{   // Query what depth format is supported -- at least one of below is required to be supported.
    static std::vector<VkFormat> s_format_list{ VK_FORMAT_D32_SFLOAT_S8_UINT,  // Prefer SFLOAT.
                                                VK_FORMAT_D24_UNORM_S8_UINT }; // Fixed-point is okay too ig ¯\_(ツ)_/¯
    VkFormat depth_format{ VK_FORMAT_UNDEFINED };
    for (auto const& format : s_format_list)
    {
        VkFormatProperties2 format_properties{ .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2 };
        vkGetPhysicalDeviceFormatProperties2(s_physical_device, format, &format_properties);
        if (format_properties.formatProperties.optimalTilingFeatures &
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
        {
            depth_format = format;
            break;
        }
    }
    if (depth_format == VK_FORMAT_UNDEFINED)
        throw std::runtime_error("This is a jank-ass video card and you should never get this error message.");

    if (depth_format == VK_FORMAT_D24_UNORM_S8_UINT)
    {
        BT_WARN(
            "WARNING: fixed-point depth buffer (VK_FORMAT_D24_UNORM_S8_UINT), so z-fighting "
            "especially far away could be difficult to deal with!");
    }

    // Create actual image.
    return &create_image({
        .image_type = VK_IMAGE_TYPE_2D,
        .image_view_type = VK_IMAGE_VIEW_TYPE_2D,
        .format = depth_format,
        .input_extent =
            Image_extent_3d{ .width = extent.width,
                             .height = extent.height,
                             .depth = 1,
                             .rel_to_size_of_rend_view_idx = extent.rel_to_size_of_rend_view_idx },
        .mip_levels = 1,
        .array_layers = 1,
        .msaa_samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage_flags = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                       VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
        .image_aspect_flags = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
        .image_view_aspect_flags = VK_IMAGE_ASPECT_DEPTH_BIT,
    });
}

/*static*/ Allocated_image* Allocated_image::create_image_2d_array(VkFormat format,
                                                                   Image_extent_2d extent,
                                                                   uint32_t array_layers,
                                                                   VkImageUsageFlags usage_flags)
{
    if ((usage_flags & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0)
        throw std::runtime_error("Usage flags has depth stencil attachment.");

    return &create_image({
        .image_type = VK_IMAGE_TYPE_2D,
        .image_view_type = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .input_extent =
            Image_extent_3d{ .width = extent.width,
                             .height = extent.height,
                             .depth = 1,
                             .rel_to_size_of_rend_view_idx = extent.rel_to_size_of_rend_view_idx },
        .mip_levels = 1,
        .array_layers = array_layers,
        .msaa_samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage_flags = usage_flags,
        .image_aspect_flags = VK_IMAGE_ASPECT_COLOR_BIT,
        .image_view_aspect_flags = VK_IMAGE_ASPECT_COLOR_BIT,
        .view_base_mip_level = (uint32_t)-1,
        .view_mip_levels = (uint32_t)-1,
        .view_base_array_layer = (uint32_t)-1,
        .view_array_layers = 1,
    });
}

/*static*/ Allocated_image* Allocated_image::create_image_3d(VkFormat format,
                                                             Image_extent_3d extent,
                                                             VkImageUsageFlags usage_flags)
{
    if ((usage_flags & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0)
        throw std::runtime_error("Usage flags has depth stencil attachment.");

    return &create_image({
        .image_type = VK_IMAGE_TYPE_3D,
        .image_view_type = VK_IMAGE_VIEW_TYPE_3D,
        .format = format,
        .input_extent = extent,
        .mip_levels = 1,
        .array_layers = 1,
        .msaa_samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage_flags = usage_flags,
        .image_aspect_flags = VK_IMAGE_ASPECT_COLOR_BIT,
        .image_view_aspect_flags = VK_IMAGE_ASPECT_COLOR_BIT,
    });
}

/// Default ctor (uninitialized.)
Allocated_image::Allocated_image()
    : m_image(Image{ nullptr, 0 })
{
}

void Allocated_image::upload_data_to_image(VkDevice device,
                                           VmaAllocator allocator,
                                           VkQueue queue,
                                           uint32_t queue_family_idx,
                                           void const* data_ptr,
                                           size_t data_size_bytes)
{
    if (!m_initialized)
    {
        throw std::runtime_error("Image is not initialized yet.");
    }
    if (get_data_size() != data_size_bytes)
    {
        throw std::runtime_error("Upload data to image size is wrong.");
    }

    // Create staging buffer.
    Vk_Buffer::Allocated_buffer image_staging;
    image_staging.create(device,
                         allocator,
                         data_size_bytes,
                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                             VMA_ALLOCATION_CREATE_MAPPED_BIT);
    memcpy(image_staging.get_p_mapped_data(), data_ptr, data_size_bytes);

    // Transfer to GPU.
    VkResult err;

    VkFenceCreateInfo fence_one_time_info{
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
    };
    VkFence fence_one_time;
    err = vkCreateFence(device, &fence_one_time_info, nullptr, &fence_one_time);
    if (err)
        throw std::runtime_error("Failed to create one-time fence.");

    VkCommandPoolCreateInfo cmd_pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = queue_family_idx,
    };
    VkCommandPool onetime_cmd_pool;
    err = vkCreateCommandPool(device, &cmd_pool_info, nullptr, &onetime_cmd_pool);
    if (err)
        throw std::runtime_error("Vulkan command pool creation failed one-time.");

    BT::date_deadline(2027, 1, 1);  // @TODO: move Graphics::Impl::Command_buffer to own file
    Graphics::Impl::Command_buffer one_time_command_buffer;
    one_time_command_buffer.allocate(device, onetime_cmd_pool, true);
    one_time_command_buffer.reset();

    VkCommandBuffer cmd{ one_time_command_buffer.get() };

    if (get_mip_levels() != 1 || get_array_layers() != 1)
        throw std::runtime_error(
            "More than 1 mip or array layer is unsupported currently. You can add support if "
            "you wanna program it in.");

    VkImageMemoryBarrier2 barrier_tex_image{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
        .srcAccessMask = VK_ACCESS_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .image = get_image().get(),
        .subresourceRange =
            VkImageSubresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .levelCount = 1,
                .layerCount = 1,
            },
    };
    VkDependencyInfo barrier_tex_info{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier_tex_image,
    };
    vkCmdPipelineBarrier2(cmd, &barrier_tex_info);
    VkBufferImageCopy copy_region{
        .bufferOffset = 0,
        .imageSubresource{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .layerCount = 1,
        },
        .imageExtent = get_extent(),
    };
    vkCmdCopyBufferToImage(cmd,
                           image_staging.get_buffer(),
                           get_image().get(),
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           1,
                           &copy_region);
    VkImageMemoryBarrier2 barrier_tex_read{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL,
        .image = get_image().get(),
        .subresourceRange =
            VkImageSubresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .levelCount = 1,
                .layerCount = 1,
            },
    };
    barrier_tex_info.pImageMemoryBarriers = &barrier_tex_read;
    vkCmdPipelineBarrier2(cmd, &barrier_tex_info);

    one_time_command_buffer.finish();

    VkCommandBufferSubmitInfo one_time_command_buffer_submit_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = cmd,
    };
    VkSubmitInfo2 one_time_submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &one_time_command_buffer_submit_info,
    };
    err = vkQueueSubmit2(queue, 1, &one_time_submit_info, fence_one_time);
    if (err)
        throw std::runtime_error("One-time queue submit failed.");

    err = vkWaitForFences(device, 1, &fence_one_time, VK_TRUE, UINT64_MAX);
    if (err)
        throw std::runtime_error("One-time fence wait failed.");

    // Cleanup.
    image_staging.destroy();
    vkDestroyFence(device, fence_one_time, nullptr);
    vkDestroyCommandPool(device, onetime_cmd_pool, nullptr);
}

Image& Allocated_image::get_image()
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_image;
}

VkImageView Allocated_image::get_image_view() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    if (m_params.array_layers > 1)
        throw std::runtime_error("Wrong func (this is for non-array layers).");
    return m_image_view;
}

VkImageView Allocated_image::get_image_view_of_array_layer(uint32_t const array_layer) const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    if (m_params.array_layers == 1)
        throw std::runtime_error("Wrong func (this is for array layers).");
    return m_array_image_views[array_layer];
}

Allocated_image::Image_extent_3d Allocated_image::get_input_extent() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_params.input_extent;
}

VkExtent3D Allocated_image::get_extent() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_extent;
}

VkFormat Allocated_image::get_format() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_params.format;
}

VkDeviceSize Allocated_image::get_data_size() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_evaluated_data_size;
}

uint32_t Allocated_image::get_mip_levels() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_params.mip_levels;
}

uint32_t Allocated_image::get_array_layers() const
{
    if (!m_initialized)
        throw std::runtime_error("Uninitialized Allocated_image.");
    return m_params.array_layers;
}

/*static*/ Allocated_image& Allocated_image::create_image(Create_image_params params)
{
    auto& new_img = s_created_images.emplace_back();
    new_img.m_params = params;

    new_img.setup_image();

    return new_img;
}

void Allocated_image::setup_image()
{
    assert(!m_initialized);

    // Evaluate extent.
    m_extent = [this]() {
        VkExtent3D extent =
            (m_params.input_extent.rel_to_size_of_rend_view_idx == -1
                 ? VkExtent3D{ 1, 1, 1 }
                 : s_render_view_sizes[m_params.input_extent.rel_to_size_of_rend_view_idx]);

        extent.width =
            std::max(1u,
                     static_cast<uint32_t>(std::ceilf(extent.width * m_params.input_extent.width)));
        extent.height = std::max(
            1u,
            static_cast<uint32_t>(std::ceilf(extent.height * m_params.input_extent.height)));
        extent.depth =
            std::max(1u,
                     static_cast<uint32_t>(std::ceilf(extent.depth * m_params.input_extent.depth)));

        return extent;
    }();

    // Create image.
    VkResult err;
    {
        VkImageCreateInfo img_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .imageType = m_params.image_type,
            .format = m_params.format,
            .extent = m_extent,
            .mipLevels = m_params.mip_levels,
            .arrayLayers = m_params.array_layers,
            .samples = m_params.msaa_samples,
            .tiling = m_params.tiling,
            .usage = m_params.usage_flags,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 1,  // @TODO: learn about different queue families and sharing mode.
            .pQueueFamilyIndices = &s_graphics_queue_family_idx,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };

        VmaAllocationCreateInfo img_alloc_info{
            .usage = VMA_MEMORY_USAGE_GPU_ONLY,
            .requiredFlags = VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };

        VkImage temp_vk_image;  // @NOTE: lvalue needed for `vmaCreateImage()`.

        err = vmaCreateImage(s_allocator,
                             &img_info,
                             &img_alloc_info,
                             &temp_vk_image,
                             &m_allocation,
                             nullptr);
        if (err)
            throw std::runtime_error("Image creation failed.");

        VkMemoryRequirements mem_requirements;
        vkGetImageMemoryRequirements(s_device, temp_vk_image, &mem_requirements);

        m_image = Image(std::move(temp_vk_image), m_params.image_aspect_flags);
        m_evaluated_data_size = mem_requirements.size;
    }

    // Reserve multiple image views if there are multiple array layers.
    if (m_params.array_layers > 1)
    {
        m_array_image_views.resize(m_params.array_layers);
    }

    // Create image view(s).
    for (uint32_t i = 0; i < m_params.array_layers; i++)
    {
        VkImageViewCreateInfo img_view_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .image = m_image.get(),
            .viewType = m_params.image_view_type,
            .format = m_params.format,
            // .components = ,  @CHECK: what is this? (I'm curious)
            .subresourceRange =
                VkImageSubresourceRange{
                    .aspectMask = m_params.image_view_aspect_flags,
                    .baseMipLevel =
                        (m_params.view_base_mip_level == -1 ? 0 : m_params.view_base_mip_level),
                    .levelCount = (m_params.view_mip_levels == -1 ? m_params.mip_levels
                                                                  : m_params.view_mip_levels),
                    .baseArrayLayer =
                        (m_params.view_base_array_layer == -1 ? i : m_params.view_base_array_layer),
                    .layerCount = (m_params.view_array_layers == -1 ? m_params.array_layers
                                                                    : m_params.view_array_layers),
                },
        };

        err = vkCreateImageView(
            s_device,
            &img_view_info,
            nullptr,
            &(m_params.array_layers == 1 ? m_image_view : m_array_image_views[i]));
        if (err)
            throw std::runtime_error("Image view creation failed.");
    }

    m_initialized = true;
}

void Allocated_image::teardown_image()
{
    assert(m_initialized);
    assert(m_params.array_layers > 0);

    if (m_params.array_layers == 1)
        vkDestroyImageView(s_device, m_image_view, nullptr);

    for (auto image_view : m_array_image_views)
        vkDestroyImageView(s_device, image_view, nullptr);

    vmaDestroyImage(s_allocator, m_image.get(), m_allocation);

    m_initialized = false;
}

}  // namespace Vk_Structs
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
