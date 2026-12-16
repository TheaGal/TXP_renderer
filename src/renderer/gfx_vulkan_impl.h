#pragma once

#if TXP_GFX_BACKEND_VULKAN

#include "gfx.h"

// vv Must be in this order vv
// clang-format off
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_core.h>

#include <vk_mem_alloc.h>

#include <GLFW/glfw3.h>
#include "VkBootstrap.h"

#define KHRONOS_STATIC 1
#include "ktx.h"
#include "ktxvulkan.h"
// clang-format on

#include "gfx_vulkan/vk_image.h"
#include "render_object/render_model.h"
#include "render_object/render_object.h"
#include "renderer/gfx_vulkan/vk_buffer.h"
#include "renderer/types.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <tracy/TracyVulkan.hpp>
#include <unordered_map>
#include <vector>


namespace TXP
{

struct Renderer_settings;  // Forward decl.
class Camera_internal;  // Forward decl.
struct Material_organizer;  // Forward decl.
class UI_state;  // Forward decl.

struct Graphics::Impl
{
    Impl(std::string const& title,
         Renderer_settings& settings,
         Information_hook_struct info_hook_struct)
        : window_title(title)
        , settings(settings)
        , info_hook_struct{ info_hook_struct }
    {
    }


    std::string window_title;
    GLFWwindow* window{ nullptr };
    std::function<void(bool)> lock_cursor_fn;

    Renderer_settings& settings;
    float_t monitor_scale{ 1.0f };
    bool load_settings_flag{ false };
    bool load_cam_orient_settings_flag{ false };


    void init_glfw_no_api();
    void init_window_props(bool pre_creation = true);
    void init_window();

    void destroy_glfw();

    void request_load_settings();


    /// Info hook struct.
    Information_hook_struct info_hook_struct;


    /// Holds Vulkan graphics initialization information.
    struct Vk_gfx_instance
    {
        vkb::Instance vkb_instance;
        vkb::Device vkb_device;

    #if defined(__APPLE__)
        // Apple lagging behind the standard and being a piece of shit wtf guys.  -Thea 2026/02/04
        // Ok now we're using KosmicKrisp which gives draw indirect count yay!!  -Thea 2026/09/21
        static constexpr bool k_feature_minmax_sampler_filter{ false };
    #else
        static constexpr bool k_feature_minmax_sampler_filter{ true };
    #endif // defined(__APPLE__)

        VkInstance instance;
    #ifndef NDEBUG
        VkDebugUtilsMessengerEXT debug_utils_messenger;
    #endif
        VkSurfaceKHR surface;
        VkSurfaceFormatKHR surface_format;
        VkPhysicalDevice physical_device;
        VkPhysicalDeviceProperties physical_device_properties;
        VkDevice device;

        VmaAllocator allocator;

        VkSwapchainKHR swapchain{ VK_NULL_HANDLE };
        std::vector<Vk_Image::Image> swapchain_images;
        std::vector<VkImageView> swapchain_image_views;
        std::vector<VkSemaphore> swapchain_submit_semaphores;
        VkFormat swapchain_image_format;
        VkExtent2D swapchain_extent;

        VkQueue graphics_queue;
        uint32_t graphics_queue_family_idx;

        // @NOTE: so with kosmickrisp just only having 1 queue on the device, i think i'll just
        //        leave it be at one queue to rule them all.  -Thea 2026/10/02

        // VkQueue async_compute_queue;
        // uint32_t async_compute_queue_family_idx;

        // VkQueue transfer_queue;
        // uint32_t transfer_queue_family_idx;

        VkPipelineCache pipeline_cache{ VK_NULL_HANDLE };  // Unused for now.

        VkDescriptorPool imgui_desc_pool;
    };
    Vk_gfx_instance gfx;

    /// Number of frames-in-flight.
    static constexpr uint32_t k_frame_overlap{ 3 };

    /// Command buffer abstraction for this vulkan renderer.
    class Command_buffer
    {
    public:
        /// Allocates command buffer.
        void allocate(VkDevice device, VkCommandPool cmd_pool, bool is_primary_level)
        {
            VkCommandBufferAllocateInfo cmd_alloc_info{
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                .pNext = nullptr,
                .commandPool = cmd_pool,
                .level = (is_primary_level ? VK_COMMAND_BUFFER_LEVEL_PRIMARY
                                           : VK_COMMAND_BUFFER_LEVEL_SECONDARY),
                .commandBufferCount = 1,
            };

            VkResult err;

            err = vkAllocateCommandBuffers(device, &cmd_alloc_info, &m_cmd);
            if (err)
                throw std::runtime_error("Vulkan command pool allocation failed for frame #");
        }

    #if TRACY_ENABLE
        void tracy_vk_ctx_init(VkPhysicalDevice physical_device, VkDevice device, VkQueue queue)
        {
            // Create tracy vulkan context.
            m_cmd_tracyvk = TracyVkContext(physical_device, device, queue, m_cmd);
        }

        void tracy_vk_ctx_destroy()
        {
            TracyVkDestroy(m_cmd_tracyvk);
        }
    #endif // TRACY_ENABLE

        /// Resets command buffer, causing initialization for the next `.get()` call.
        void reset()
        {
            if (m_state != k_state_undefined && m_state != k_state_finished)
                throw std::runtime_error("Weird command buffer state.");

            m_state = k_state_got_reset;
        }

        /// Gets command buffer, initializing if needed.
        VkCommandBuffer get()
        {
            if (m_state == k_state_finished)
                throw std::runtime_error("Weird command buffer state.");

            if (m_state == k_state_got_reset)
            {
                VkResult err;

                err = vkResetCommandBuffer(m_cmd, 0);
                if (err)
                {
                    throw std::runtime_error("Reset command buffer failed.");
                }

                VkCommandBufferBeginInfo info{
                    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                    .pNext = nullptr,
                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                    .pInheritanceInfo = nullptr,
                };

                // Start the command buffer recording.
                err = vkBeginCommandBuffer(m_cmd, &info);
                if (err)
                {
                    throw std::runtime_error("Begin command buffer failed.");
                }

                m_state = k_state_initialized;
            }

            return m_cmd;
        }

    #if TRACY_ENABLE
        TracyVkCtx get_tracy() const
        {
            return m_cmd_tracyvk;
        }
    #endif // TRACY_ENABLE

        /// Ends command buffer recording.
        void finish()
        {
            VkResult err;

            err = vkEndCommandBuffer(m_cmd);
            if (err)
            {
                throw std::runtime_error("End command buffer failed.");
            }

            m_state = k_state_finished;
        }

    private:
        static constexpr int32_t k_state_undefined{ -2 };
        static constexpr int32_t k_state_got_reset{ -1 };
        static constexpr int32_t k_state_initialized{ 0 };
        static constexpr int32_t k_state_finished{ 1 };
        int32_t m_state{ k_state_undefined };
        VkCommandBuffer m_cmd;
    #if TRACY_ENABLE
        TracyVkCtx m_cmd_tracyvk{ nullptr };
    #endif // TRACY_ENABLE
    };


    /// Helper function to create a semaphore.
    VkSemaphore create_semaphore(VkSemaphoreCreateFlags flags = 0)
    {
        VkSemaphoreCreateInfo semaphore_create_info{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = nullptr,
            .flags = flags,
        };

        VkSemaphore new_semaphore;
        VkResult err = vkCreateSemaphore(gfx.device,
                                         &semaphore_create_info,
                                         nullptr,
                                         &new_semaphore);
        if (err)
        {
            throw std::runtime_error("Vulkan semaphore creation failed.");
        }

        return new_semaphore;
    }

    /// Helper function to destroy a semaphore.
    void destroy_semaphore(VkSemaphore sema)
    {
        vkDestroySemaphore(gfx.device, sema, nullptr);
    }


    /// Profiles GPU with timestamp queries.
    class GPU_performance_profiler
    {
    public:
        void init(VkDevice device, VkPhysicalDeviceProperties physical_device_properties)
        {
            m_device = device;
            m_physical_device_properties = physical_device_properties;

            VkQueryPoolCreateInfo query_pool_info{
                .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                .pNext = nullptr,
                .queryType = VK_QUERY_TYPE_TIMESTAMP,
                .queryCount = k_num_pool_items,
            };
            VkResult err = vkCreateQueryPool(m_device, &query_pool_info, nullptr, &m_query_pool);

            if (err)
                throw std::runtime_error("Vulkan query pool creation failed.");
        }

        void teardown()
        {
            vkDestroyQueryPool(m_device, m_query_pool, nullptr);
        }


        inline bool has_results() const
        {
            return m_has_results;
        }

        GPU_performance_results get_results() const
        {
            if (!m_has_results)
                throw std::runtime_error("No results I has. Aauuugghhh!");

            uint64_t result_pool[k_num_pool_items];
            VkResult err = vkGetQueryPoolResults(m_device,
                                                 m_query_pool,
                                                 0,
                                                 m_cur_result_idx,
                                                 sizeof(result_pool),
                                                 result_pool,
                                                 sizeof(result_pool[0]),
                                                 VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            if (err)
                throw std::runtime_error("Getting query pool results failed.");

            float_t const gpu_time_to_sec{ m_physical_device_properties.limits.timestampPeriod /
                                           1e9f };

            GPU_performance_results results;
            results.data.reserve(m_region_name_mention_order.size());

            for (char const* region_name : m_region_name_mention_order)
            {
                auto const [reg_start_idx, reg_end_idx] =
                    m_region_name_to_result_idxs_map.at(region_name);

                float_t const start_time_offset{ result_pool[reg_start_idx] * gpu_time_to_sec };
                float_t const duration{ (result_pool[reg_end_idx] - result_pool[reg_start_idx]) *
                                        gpu_time_to_sec };

                results.data.emplace_back(region_name, start_time_offset, duration);
            }

            return results;
        }

        void clear_results(VkCommandBuffer cmd)
        {
            vkCmdResetQueryPool(cmd, m_query_pool, 0, k_num_pool_items);

            m_has_results = false;
            m_cur_result_idx = 0;
            m_region_name_mention_order.clear();
            m_region_name_to_result_idxs_map.clear();
        }

        void begin_region(VkCommandBuffer cmd, char const* const region_name)
        {
            if (m_cur_result_idx >= k_num_pool_items)
                throw std::runtime_error("Exceeded result pool items.");

            vkCmdWriteTimestamp(cmd,
                                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                m_query_pool,
                                m_cur_result_idx);

            m_region_name_mention_order.emplace_back(region_name);

            auto [_, success] = m_region_name_to_result_idxs_map.emplace(
                region_name,
                std::make_pair(m_cur_result_idx, m_cur_result_idx));

            if (!success)
                throw std::runtime_error(
                    "GPU_performance_profiler::begin_region() emplace failed.");

            m_cur_result_idx++;
        }

        void end_region(VkCommandBuffer cmd, char const* const region_name)
        {
            if (m_cur_result_idx >= k_num_pool_items)
                throw std::runtime_error("Exceeded result pool items.");

            vkCmdWriteTimestamp(cmd,
                                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                m_query_pool,
                                m_cur_result_idx);

            m_region_name_to_result_idxs_map.at(region_name).second = m_cur_result_idx;
            m_cur_result_idx++;

            m_has_results = true;
        }

    private:
        VkDevice m_device;
        VkPhysicalDeviceProperties m_physical_device_properties;

        static constexpr uint32_t k_num_pool_items{ 64 };
        VkQueryPool m_query_pool;

        bool m_has_results{ false };
        uint32_t m_cur_result_idx{ 0 };
        std::vector<char const*> m_region_name_mention_order;
        std::unordered_map<char const*, std::pair<uint32_t, uint32_t>>
            m_region_name_to_result_idxs_map;
    };


    /// Holds per-frame data.
    struct Frame_data
    {
        VkCommandPool command_pool;
        Command_buffer graphics_queue_command_buffer;
        VkSemaphore acquire_nxt_img_semaphore;
        VkFence render_fence;
        GPU_performance_profiler gpu_profiler;  // @CHECK: should we keep in release build?

        /// This environment data buffer list needs to be per-frame but also per-renderview.
        std::vector<Vk_Buffer::Allocated_buffer> environment_data_buffers;  // Matches number of render views.
        Vk_Buffer::Allocated_buffer lighting_data_buffer;

        Vk_Buffer::Allocated_buffer per_instance_data_collection_buffer;
        Vk_Buffer::Allocated_buffer model_transform_set_buffer;

        Vk_Buffer::Allocated_buffer sprite_data_set_buffer;
    };
    std::array<Frame_data, k_frame_overlap> frames;

    /// Index of current frame.
    size_t current_frame_idx{ 0 };
    uint32_t current_swapchain_image_idx;

    bool rebuild_swapchain_flag{ false };

    Frame_data& get_current_frame();
    uint32_t get_current_frame_idx();
    Vk_Image::Image& get_current_swapchain_image();
    VkImageView get_current_swapchain_image_view();
    VkSemaphore get_current_swapchain_submit_semaphore();
    VkExtent2D get_swapchain_extent();

    /// Holds per-renderview data (that is not also per-frame).
    struct Render_view_data
    {
        size_t render_view_idx{ (size_t)-1 };
        Vk_Image::Allocated_image* color_image;
        Vk_Image::Allocated_image* depth_image;
        Vk_Image::Allocated_image* destination_image;
        VkDescriptorSet imgui_destination_image_descriptor;
    };
    std::vector<Render_view_data> render_views;
    VkSampler render_view_imgui_image_sampler{ VK_NULL_HANDLE };

    /// Clouds image data.
    Vk_Image::Allocated_image* clouds_image;

    /// Atmospheric scattering LUT image data.
    Vk_Image::Allocated_image* atmospheric_scattering_lut_image;

    bool request_debug_atmospheric_scattering_slice_image_copy_next_frame{ false };
    Vk_Image::Allocated_image* debug_atmospheric_scattering_lut_image;
    VkSampler debug_atmospheric_scattering_lut_image_slice_sampler;

    std::vector<VkDescriptorSet> debug_atmospheric_scattering_lut_image_slice_descriptors;
    VkDescriptorSetLayout debug_atmospheric_scattering_lut_image_slice_descriptor_layout;

    void create_debug_atmospheric_scattering_lut_texture_descriptors();  // @TODO: move this to better spot?

    /// Volumetric fog 3D image (bit of a ping pong).
    Vk_Image::Allocated_image* volumetric_fog_per_depth_slice_image;
    Vk_Image::Allocated_image* volumetric_fog_propagated_image;

    /// UI image data.
    Vk_Image::Allocated_image* ui_image;

    /// Helper for loading shader module.
    VkShaderModule load_shader_module(std::string const& fname)
    {   // Open file.
        std::ifstream f(fname, std::ios::ate | std::ios::binary);

        if (!f.is_open())
            throw std::runtime_error("Failed to open file: \"" + fname + "\"");

        // Read file.
        size_t file_size{ static_cast<size_t>(f.tellg()) };
        std::vector<uint32_t> buffer(file_size / sizeof(uint32_t));

        f.seekg(0);
        f.read(reinterpret_cast<char*>(buffer.data()), file_size);

        f.close();

        // Create new shader module.
        VkShaderModuleCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .pNext = nullptr,
            .codeSize = (buffer.size() * sizeof(uint32_t)),
            .pCode = buffer.data(),
        };

        VkShaderModule shader_module;
        VkResult err = vkCreateShaderModule(gfx.device, &info, nullptr, &shader_module);
        if (err)
            throw std::runtime_error("Create shader \"" + fname + "\" failed.");

        return shader_module;
    }


    void init_vulkan_instance();
    void init_vulkan_window_surface();
    void init_vulkan_build_device();
    void init_vulkan_create_memory_allocator();
    void select_vulkan_window_surface_format();
    void init_vulkan_build_swapchain();
    void init_vulkan_retrieve_queues();
    void init_vulkan_create_cmd_structures();
    void init_vulkan_create_sync_structures();
    void init_vulkan_create_query_pool();
    void init_vulkan_for_imgui();
    void init_vulkan_render_graph_resources();
    void init_vulkan_create_descriptors();

    void rebuild_vulkan_swapchain();

    void destroy_vulkan();


    /// Adds textures.
    struct Texture_entry
    {
        ktxVulkanTexture texture;
        VkImageView image_view;
        VkSampler sampler;
        size_t gpu_idx;
    };
    std::unordered_map<std::string, Texture_entry> texture_entries;  // @TODO: delete all ktx vk textures. (use `ktxVulkanTexture_Destruct()`)  Also delete all image views and samplers.

    ktxVulkanDeviceInfo ktx_vk_device_info;
    size_t ktx_vk_accum_size{ 0 };

    void construct_ktx_vk_device_info();
    size_t destruct_ktx_vk_device_info();

    ktxVulkanTexture load_and_upload_texture(std::string const& fname);
    void add_texture_entry(std::string const& texture_name, ktxVulkanTexture&& allocated_image);
    void destroy_texture_entries();

    /// Add models.
    size_t upload_model_entries_to_gpu(Render_model_data_collection& data_collection);
    /// Upload model skins.
    size_t upload_model_skins_to_gpu(Render_model_data_collection& data_collection);

    /// Loads in deformed models using a combined vertex buffer.
    void build_deformed_combined_model(Render_model_data_collection& render_model_data_collection);
    /// Creates separate joint transforms buffers for deformed models.
    void create_joint_transforms_buffers(
        Render_model_data_collection& render_model_data_collection);


    struct Model_buffer
    {
        Vk_Buffer::Allocated_buffer vertex_index_buffer;  // Vertex part first, index part second.
        VkDeviceSize offset_to_index_buffer;

        void bind(VkCommandBuffer cmd)
        {
            VkDeviceSize offset{ 0 };
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_index_buffer.get_buffer(), &offset);
            vkCmdBindIndexBuffer(cmd,
                                 vertex_index_buffer.get_buffer(),
                                 offset_to_index_buffer,
                                 VK_INDEX_TYPE_UINT32);
        }
    };
    Model_buffer combined_static_model;
    Model_buffer combined_deformed_model;

    /// Descriptor type information.
    struct Descriptor_type_info
    {
        VkDescriptorType descriptor_type;
        bool use_variable_descriptor_count_binding_flag{ false };
        uint32_t variable_descriptor_count;
    };

    /// Descriptor binding types.
    using Descriptor_binding_set_t = std::vector<std::pair<uint32_t, Descriptor_type_info>>;

    /// Build descriptor layouts. Created descriptor layouts are cleaned up at the end.
    VkDescriptorSetLayout build_descriptor_layout(
        Descriptor_binding_set_t&& bindings,
        VkShaderStageFlags shader_stages,
        VkDescriptorSetLayoutCreateFlags flags);

    std::vector<VkDescriptorSetLayout> built_descriptor_layouts;  // For cleanup.

    /// Allocate descriptors.
    class Descriptor_allocator
    {
    public:
        /// Pool size ratios.
        using Pool_size_ratio = std::pair<VkDescriptorType, float_t>;

        /// Initialize.
        void init_pool(VkDevice device,
                       VmaAllocator allocator,
                       uint32_t max_sets,
                       std::vector<Pool_size_ratio>&& size_ratios)
        {
            m_device = device;
            m_allocator = allocator;

            std::vector<VkDescriptorPoolSize> pool_sizes;
            pool_sizes.reserve(size_ratios.size());

            for (auto [ratio_type, ratio_size] : size_ratios)
            {
                pool_sizes.emplace_back(VkDescriptorPoolSize{
                    .type = ratio_type,
                    .descriptorCount = static_cast<uint32_t>(ratio_size * max_sets),
                });
            }

            VkDescriptorPoolCreateInfo info{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .maxSets = max_sets,
                .poolSizeCount = static_cast<uint32_t>(pool_sizes.size()),
                .pPoolSizes = pool_sizes.data(),
            };
            vkCreateDescriptorPool(m_device, &info, nullptr, &m_pool);
        }

        /// Tears down pool.
        void teardown_pool()
        {
            vkDestroyDescriptorPool(m_device, m_pool, nullptr);
        }

        /// Clears all allocated descriptors.
        void clear_pool()
        {
            vkResetDescriptorPool(m_device, m_pool, 0);
        }

        /// Allocates a single descriptor set. Useful for per-frame descriptor sets.
        VkDescriptorSet allocate(VkDescriptorSetLayout layout)
        {
            VkDescriptorSetAllocateInfo info{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .pNext = nullptr,
                .descriptorPool = m_pool,
                .descriptorSetCount = 1,
                .pSetLayouts = &layout,
            };

            VkDescriptorSet set;
            VkResult err = vkAllocateDescriptorSets(m_device, &info, &set);

            if (err)
                throw std::runtime_error("Allocating descriptor set failed.");

            return set;
        }

        /// Allocates a descriptor set with variable descriptor count information.
        VkDescriptorSet allocate(VkDescriptorSetLayout layout, uint32_t variable_descriptor_count)
        {
            VkDescriptorSetVariableDescriptorCountAllocateInfo variable_desc_count_info{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO,
                .descriptorSetCount = 1,
                .pDescriptorCounts = &variable_descriptor_count,
            };
            VkDescriptorSetAllocateInfo info{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .pNext = &variable_desc_count_info,
                .descriptorPool = m_pool,
                .descriptorSetCount = 1,
                .pSetLayouts = &layout,
            };

            VkDescriptorSet set;
            VkResult err = vkAllocateDescriptorSets(m_device, &info, &set);

            if (err)
                throw std::runtime_error("Allocating descriptor set failed.");

            return set;
        }

    private:
        VkDevice m_device;
        VmaAllocator m_allocator;
        VkDescriptorPool m_pool;
    };

    Descriptor_allocator global_descriptor_allocator;

    /// Descriptor set for `shadow_atlas_texture`.
    Vk_Image::Allocated_image* shadow_atlas_texture_image;
    Vk_Image::Allocated_image* shadow_atlas_depth_image;
    VkSampler shadow_atlas_texture_image_sampler;

    VkDescriptorSet shadow_atlas_texture_descriptor_set;
    VkDescriptorSetLayout shadow_atlas_texture_descriptor_layout;

    struct Shadow_atlas_entry
    {
        mat4 light_projection;
        mat4 light_view;
        ivec2 atlas_pos;
        ivec2 atlas_extent;
        uint32_t pcf_radius;
    };
    static_assert(offsetof(Shadow_atlas_entry, light_projection) % k_mat4_alignment == 0);
    static_assert(offsetof(Shadow_atlas_entry, light_view) % k_mat4_alignment == 0);
    static_assert(sizeof(Shadow_atlas_entry) % k_mat4_alignment == 0);
    std::array<Shadow_atlas_entry, 4> shadow_atlas_entries;

    void create_shadow_atlas_texture_descriptor();

    /// Descriptor set for `textures`.
    VkDescriptorSet all_textures_descriptor_set;
    VkDescriptorSetLayout all_textures_descriptor_layout;

    void create_all_textures_descriptor();

#if 0
    VkDescriptorSet draw_image_descriptors;               // 3rd (just has to be after 1st)
    VkDescriptorSetLayout draw_image_descriptor_layout;   // 1st (multiple ones)
    VkPipeline draw_image_compute_pipeline;               // 4th (just has to be after 2nd)
    VkPipelineLayout draw_image_compute_pipeline_layout;  // 2nd
#endif // 0

#if 0
    /// Adds shader pipelines.
    struct Shader_pipeline
    {
        std::vector<VkDescriptorSetLayout> descriptor_layouts;
        VkPipelineLayout pipeline_layout;
        std::vector<VkDescriptorSet> descriptor_sets;
        VkPipeline pipeline;
    };
    std::unordered_map<std::string, Shader_pipeline> shader_pipelines;
#endif // 0


    /// Polls window for input events.
    void poll_input_events();

    /// Gets the whole window as one render view.
    void whole_window_single_render_view(std::vector<Render_view_size>& out_rend_view_sizes);

    /// Callback for imgui draw.
    std::function<void()> imgui_build_contents_callback;

    void build_imgui_contents(Camera_internal& camera,
                              float_t delta_time,
                              std::vector<Render_view_size>& out_rend_view_sizes);

    void build_imgui_contents_perf_monitor();  // for just perf monitor

    /// Checks whether render view sizes are different from the ones currently applied.
    bool check_render_view_sizes_changed(
        std::vector<Render_view_size> const& rend_view_sizes) const;

    /// Sets render view sizes and rebuilds any needed render views if changed.
    void set_render_view_sizes(std::vector<Render_view_size> const& rend_view_sizes);

    /// Sets render view camera information in the environmental buffer.
    void set_render_view_camera(size_t render_view_idx,
                                mat4 const camera_projection,
                                mat4 const camera_view,
                                vec3 const camera_position);

    /// Sets directional light information in the lights buffer.
    void set_directional_light(vec3 const direction,
                               vec3 const color,
                               float_t intensity,
                               mat4 const main_cam_inv_proj_view,
                               vec2 const main_cam_znear_zfar,
                               vec4 const directional_shadow_splits,
                               vec4 const directional_shadow_split_band_widths);
    
    /// Gets directional light direction.
    void get_directional_light_direction(vec3 out_direction) const;

    /// Resets the writing to lights buffer.
    void clear_point_light_list();

    /// Adds a point light into lights buffer.
    void add_point_light(vec3 const origin, vec3 const color, float_t intensity);

    /// Sets GPU per-instance data from list of render objects.
    void set_render_object_per_instance_data(
        Material_organizer const& material_organizer,
        std::vector<Render_object> const& rend_obj_list,
        std::vector<Render_object_model_mesh_reference> const& model_mesh_ref_list,
        size_t mod_mesh_ref_list_length);

    /// Checks for copy flag.
    bool is_requesting_debug_atmospheric_scattering_slice_image_copy_next_frame() const;

    /// Retrieves next frame for rendering.
    bool start_next_frame();

    /// Gets a render view.
    void* get_render_view(size_t rend_view_idx);

    /// Starts profile region.
    /// @note: `region_name` must be a static string.
    void begin_profile_region(char const* const region_name);

    /// Ends profile region.
    /// @note: `region_name` must be a static string.
    void end_profile_region(char const* const region_name);

    /// Begins dynamic rendering while clearing the render view images.
    /// @NOTE: depth image is optional.
    void begin_rendering(Vk_Image::Allocated_image& color_image,
                         vec4 clear_color,
                         Vk_Image::Allocated_image* optional_depth_image);

    /// Ends dynamic rendering.
    void end_rendering();

    void blit_image(Vk_Image::Image& from_image,
                    VkExtent3D from_extent,
                    Vk_Image::Image& to_image,
                    VkExtent3D to_extent,
                    bool const use_linear_filter);

    void copy_image(Vk_Image::Image& from_image, VkExtent3D extent, Vk_Image::Image& to_image);

    void render_imgui();
    void present_frame_to_screen();

    void wait_until_gpu_idle();
};

}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
