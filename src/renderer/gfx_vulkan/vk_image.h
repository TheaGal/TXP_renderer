#pragma once

#if TXP_GFX_BACKEND_VULKAN

// vv Must be in this order vv
// clang-format off
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
// clang-format on

#include "renderer/types.h"

#include <cstdint>
#include <utility>
#include <vector>


namespace TXP
{
namespace Vk_Image
{

/// Image abstraction for vulkan renderer.
class Image
{
public:
    Image(VkImage img, VkImageAspectFlags aspect_mask);

    /// Transitions the image to the `new_layout`.
    /// @note even if the old and new layouts are the same, the pipeline barrier is still run for
    ///       the sake of memory synchronization.
    static void transition_to(VkCommandBuffer cmd,
                              std::vector<std::pair<Image*, VkImageLayout>>&& new_layouts);

    VkImage get();

    VkImageLayout get_layout();

private:
    VkImage m_img;
    VkImageLayout m_current_layout{ VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageAspectFlags m_aspect_mask{ 0 };
};

/// Allocated image abstraction for vulkan renderer.
class Allocated_image
{
public:
    static void set_vk_props(VkPhysicalDevice physical_device,
                             VkDevice device,
                             VmaAllocator allocator);

    static void set_render_view_sizes(std::vector<Render_view_size> const& render_view_sizes);

    static void update_render_view_size_based_images(size_t const render_view_idx);

    static void teardown_render_view_size_based_images(size_t const render_view_idx);

    struct Image_extent_2d
    {
        float_t width;
        float_t height;
        size_t rel_to_size_of_rend_view_idx = -1;  // -1 means not relative to a render view

        inline constexpr uint32_t u32_width() const
        {
            return width;
        }
        inline constexpr uint32_t u32_height() const
        {
            return height;
        }
    };

    struct Image_extent_3d
    {
        float_t width;
        float_t height;
        float_t depth;
        size_t rel_to_size_of_rend_view_idx = -1;  // -1 means not relative to a render view

        inline constexpr uint32_t u32_width() const
        {
            return width;
        }
        inline constexpr uint32_t u32_height() const
        {
            return height;
        }
        inline constexpr uint32_t u32_depth() const
        {
            return depth;
        }
    };

    static Allocated_image* create_image_2d(VkFormat format,
                                            Image_extent_2d extent,
                                            VkImageUsageFlags usage_flags);

    static Allocated_image* create_image_depth_buffer(Image_extent_2d extent);

    static Allocated_image* create_image_2d_array(VkFormat format,
                                                  Image_extent_2d extent,
                                                  uint32_t array_layers,
                                                  VkImageUsageFlags usage_flags);

    static Allocated_image* create_image_3d(VkFormat format,
                                            Image_extent_3d extent,
                                            VkImageUsageFlags usage_flags);

    /// Default ctor (uninitialized.)
    Allocated_image();

    Allocated_image(Allocated_image const&)            = delete;
    Allocated_image(Allocated_image&&)                 = delete;
    Allocated_image& operator=(Allocated_image const&) = delete;
    Allocated_image& operator=(Allocated_image&&)      = delete;

    /// Uploads data to image.
    void upload_data_to_image(VkDevice device,
                              VmaAllocator allocator,
                              VkQueue queue,
                              uint32_t queue_family_idx,
                              void const* data_ptr,
                              size_t data_size_bytes);

    Image& get_image();

    VkImageView get_image_view() const;

    VkImageView get_image_view_of_array_layer(uint32_t const array_layer) const;

    Image_extent_3d get_input_extent() const;

    VkExtent3D get_extent() const;

    VkFormat get_format() const;

    VkDeviceSize get_data_size() const;

    uint32_t get_mip_levels() const;

    uint32_t get_array_layers() const;

private:
    inline static VkPhysicalDevice s_physical_device;
    inline static VkDevice s_device;
    inline static VmaAllocator s_allocator;
    inline static uint32_t s_graphics_queue_family_idx;
    inline static uint32_t s_async_compute_queue_family_idx;
    inline static uint32_t s_transfer_queue_family_idx;
    inline static std::vector<VkExtent3D> s_render_view_sizes;

    struct Create_image_params
    {
        VkImageType image_type;
        VkImageViewType image_view_type;
        VkFormat format;
        Image_extent_3d input_extent;
        uint32_t mip_levels;
        uint32_t array_layers;
        VkSampleCountFlagBits msaa_samples;
        VkImageTiling tiling;
        VkImageUsageFlags usage_flags;
        VkImageAspectFlags image_aspect_flags;
        VkImageAspectFlags image_view_aspect_flags;
        uint32_t view_base_mip_level = -1;
        uint32_t view_mip_levels = -1;
        uint32_t view_base_array_layer = -1;
        uint32_t view_array_layers = -1;
    };

    static Allocated_image& create_image(Create_image_params params);

    void initialize_image();
    void teardown_image();

    bool m_initialized{ false };
    Image m_image;
    VkImageView m_image_view{ VK_NULL_HANDLE };  // this is for single layer images
    std::vector<VkImageView> m_array_image_views;  // this is for array layer images
    VmaAllocation m_allocation;

    Create_image_params m_params;
    // Image_extent_3d m_extent;
    VkExtent3D m_extent;
    // VkFormat m_format;
    VkDeviceSize m_evaluated_data_size;
    // uint32_t m_mip_levels;
    // uint32_t m_array_layers;
};

}  // namespace Vk_Image
}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
