#if TXP_GFX_BACKEND_VULKAN

#include "gfx_vulkan_impl.h"

// vv Must be in this order vv
// clang-format off
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_core.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#   define VMA_IMPLEMENTATION
#   include <vk_mem_alloc.h>
#pragma clang diagnostic pop

#include <GLFW/glfw3.h>
#include "VkBootstrap.h"

#include "imgui.h"
#include "ImGuizmo.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_vulkan.h"

#define KHRONOS_STATIC 1
#include "ktx.h"
#include "ktxvulkan.h"
// clang-format on

#include "btdatecheck.h"
#include "btglm.h"
#include "btlogger.h"
#include "btservice_finder.h"
#include "editor_content/editor_content.h"
#include "gfx_vulkan/vk_image.h"
#include "gfx_vulkan/vk_structs.h"
#include "material_organizer/material_organizer.h"
#include "render_object/deformed_render_model.h"
#include "render_object/render_model.h"
#include "render_object/vertex.h"
#include "renderer/gfx.h"
#include "renderer/types.h"
#include "shader/graphics_pipeline_config.h"
#include "txp_renderer/debug/debug_render_job.h"
#include "txp_renderer/input_handler/input_handler.h"
#include "txp_renderer/renderer.h"

#include <array>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tracy/Tracy.hpp>
#include <unordered_map>
#include <vector>


namespace
{

// Physical device double checks.
constexpr size_t k_texture_entry_budget{ 1024 * 256 };  // @REF: https://vulkan.gpuinfo.org/displaydevicelimit.php?name=maxPerStageDescriptorSamplers&platform=all
constexpr size_t k_compute_workgroup_invoc_budget{ 256 };  // @REF: https://vulkan.gpuinfo.org/displaydevicelimit.php?age=recent&apiversion=1.3&name=maxComputeWorkGroupInvocations&platform=all
constexpr size_t k_max_image_dimension_2d_budget{ 16384 };  // @REF: https://vulkan.gpuinfo.org/displaydevicelimit.php?age=recent&apiversion=1.3&name=maxImageDimension2D&platform=windows

// Helper pointers for GLFW callbacks.
static TXP::Input::Input_handler* s_input_handler{ nullptr };
static TXP::Graphics::Impl* s_gfx_impl{ nullptr };

// GLFW window callbacks.
static void key_callback(GLFWwindow* window,
                         int32_t key,
                         int32_t scancode,
                         int32_t action,
                         int32_t mods)
{
    s_input_handler->keyboard_event(key,
                                    action == GLFW_PRESS || action == GLFW_REPEAT,
                                    action == GLFW_REPEAT,
                                    mods);
}

static void mouse_button_callback(GLFWwindow* window,
                                  int32_t button,
                                  int32_t action,
                                  int32_t mods)
{
    s_input_handler->mouse_button_event(button, action == GLFW_PRESS, mods);
}

static void cursor_position_callback(GLFWwindow* window,
                                     double_t xpos,
                                     double_t ypos)
{
    s_input_handler->cursor_position_event(xpos, ypos);
}

static void scroll_callback(GLFWwindow* window,
                            double_t xoffset,
                            double_t yoffset)
{
    s_input_handler->scroll_event(xoffset, yoffset);
}

static void joystick_callback(int32_t jid, int32_t event)
{
    s_input_handler->gamepad_connect_event(jid, event == GLFW_CONNECTED);
}

static void window_focus_callback(GLFWwindow* window,
                                  int32_t focused)
{
    s_input_handler->window_focus_event(focused == GLFW_TRUE);
}

static void window_iconify_callback(GLFWwindow* window,
                                    int32_t iconified)
{
    s_input_handler->window_iconify_event(iconified == GLFW_TRUE);
}

static void window_resize_callback(GLFWwindow* window, int32_t width, int32_t height)
{
    s_input_handler->window_resize_event(width, height);
    s_gfx_impl->settings.windowed_width = width;
    s_gfx_impl->settings.windowed_height = height;
}

static void window_content_scale_callback(GLFWwindow* window, float_t xscale, float_t yscale)
{
    BT_INFOF("%s(%p, %f, %f)", __func__, window, xscale, yscale);
}

static void window_maximize_callback(GLFWwindow* window, int32_t maximized)
{
    BT_INFOF("%s(%p, %i)", __func__, window, maximized);
}

static void window_close_callback(GLFWwindow* window)
{
    BT::service_finder::find_service<TXP::Renderer>().shutdown_loop();
}


/// Message severity.
BT::logger::Log_type to_log_type(VkDebugUtilsMessageSeverityFlagBitsEXT s)
{
    switch (s)
    {
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT:
        return BT::logger::TRACE;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT:
        return BT::logger::ERROR;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT:
        return BT::logger::WARN;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT:
        return BT::logger::INFO;
    default:
        throw std::runtime_error("unknown msg severity");
    }
}

/// Message type.
char const* to_string_message_type(VkDebugUtilsMessageTypeFlagsEXT s)
{
    if (s == 7) return "General | Validation | Performance";
    if (s == 6) return "Validation | Performance";
    if (s == 5) return "General | Performance";
    if (s == 4 /*VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT*/) return "Performance";
    if (s == 3) return "General | Validation";
    if (s == 2 /*VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT*/) return "Validation";
    if (s == 1 /*VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT*/) return "General";
    return "Unknown";
}

// Debug messenger.
inline VKAPI_ATTR VkBool32 VKAPI_CALL
txp_renderer_debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT message_severity,
                            VkDebugUtilsMessageTypeFlagsEXT message_type,
                            VkDebugUtilsMessengerCallbackDataEXT const* p_callback_data,
                            void*)
{
    auto const log_type = to_log_type(message_severity);
    char const* msg_type = to_string_message_type(message_type);

    if (message_type & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)
    {
        BT::logger::printef(log_type,
                            "VULKAN VALIDATION :: %s ::\n\n"
                            "%s\n\n"
                            "%s\n\n",
                            msg_type,
                            p_callback_data->pMessageIdName,
                            p_callback_data->pMessage);
        assert(false);
    }
    else
    {
        BT::logger::printef(log_type,
                            "VULKAN :: %s ::\n\n"
                            "%s\n\n",
                            msg_type,
                            p_callback_data->pMessage);
    }

    // Applications must return false here (Except Validation, if return true, will skip calling to
    // driver)
    return VK_FALSE;
}

}  // namespace


namespace TXP
{

void Graphics::Impl::init_glfw_no_api()
{
    ZoneScoped;

    auto result = glfwInit();
    assert(result == GLFW_TRUE);

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
}

void Graphics::Impl::init_window_props(bool pre_creation)
{
    ZoneScoped;

    if (pre_creation && settings.is_fullscreen)
    {
        throw std::runtime_error("Window must not be fullscreen on default settings.");
    }

    assert(!settings.is_fullscreen);  // @TODO: implement fullscreen stuff in the future!!

    int32_t window_dims[2]{
        settings.windowed_width,
        settings.windowed_height,
    };
    assert(window_dims[0] > 0 && window_dims[1] > 0);

    GLFWmonitor* target_monitor{ nullptr };
    {
        int32_t monitor_count;
        auto** monitors{ glfwGetMonitors(&monitor_count) };
        if (settings.monitor_idx >= 0 && settings.monitor_idx < monitor_count)
        {
            target_monitor = monitors[settings.monitor_idx];
        }
        else
        {
            // Reset monitor idx setting.
            settings.monitor_idx = 0;
            target_monitor = glfwGetPrimaryMonitor();
        }
    }

    // Get monitor scaling.
    monitor_scale = ImGui_ImplGlfw_GetContentScaleForMonitor(target_monitor);

    // Apply centering hints.
    struct Monitor_workarea
    {
        int32_t xpos;
        int32_t ypos;
        int32_t width;
        int32_t height;
    } monitor_workarea;
    glfwGetMonitorWorkarea(target_monitor,
                           &monitor_workarea.xpos,
                           &monitor_workarea.ypos,
                           &monitor_workarea.width,
                           &monitor_workarea.height);

    int32_t centered_window_pos[2]{
        monitor_workarea.xpos +
            static_cast<int32_t>(monitor_workarea.width * 0.5 - window_dims[0] * 0.5),
        monitor_workarea.ypos +
            static_cast<int32_t>(monitor_workarea.height * 0.5 - window_dims[1] * 0.5),
    };

    if (pre_creation)
    {
        glfwWindowHint(GLFW_POSITION_X, centered_window_pos[0]);
        glfwWindowHint(GLFW_POSITION_Y, centered_window_pos[1]);

        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    }
    else
    {
        assert(window != nullptr);

        if (settings.is_fullscreen)
        {
            assert(false);  // @TODO: fix wrong size of fullscreen on macos.  -Thea 2026/08/19
            GLFWvidmode const* mode = glfwGetVideoMode(target_monitor);
            glfwSetWindowMonitor(window,
                                 target_monitor,
                                 0,
                                 0,
                                 mode->width,
                                 mode->height,
                                 mode->refreshRate);
        }
        else
        {
            glfwSetWindowMonitor(window,
                                 nullptr,
                                 centered_window_pos[0],
                                 centered_window_pos[1],
                                 window_dims[0],
                                 window_dims[1],
                                 GLFW_DONT_CARE);
        }

        glfwSetWindowAttrib(window, GLFW_RESIZABLE, settings.is_resizable ? GLFW_TRUE : GLFW_FALSE);
        glfwSetWindowAttrib(window, GLFW_DECORATED, settings.has_border ? GLFW_TRUE : GLFW_FALSE);
    }
}

void Graphics::Impl::init_window()
{
    ZoneScoped;

    int32_t window_dims[2]{
        settings.windowed_width,
        settings.windowed_height,
    };
    assert(window_dims[0] > 0 && window_dims[1] > 0);

    assert(window == nullptr);

    window = glfwCreateWindow(window_dims[0],
                              window_dims[1],
                              window_title.c_str(),
                              nullptr,
                              nullptr);
    if (!window)
    {
        glfwTerminate();
        throw std::runtime_error("Window creation failed.");
    }

    // @TODO: add window icon here.


    // Window callbacks.
    // @NOTE: With key callbacks etc that's also used by Imgui, Imgui
    //   chains these callbacks so they don't get lost.
    s_input_handler = &BT::service_finder::find_service<Input::Input_handler>();
    if (s_input_handler == nullptr)
        throw std::runtime_error("No Input_handler service found.");

    s_gfx_impl = this;

    glfwSetKeyCallback(window, key_callback);
    glfwSetMouseButtonCallback(window, mouse_button_callback);
    glfwSetCursorPosCallback(window, cursor_position_callback);
    glfwSetScrollCallback(window, scroll_callback);
    glfwSetJoystickCallback(joystick_callback);
    glfwSetWindowFocusCallback(window, window_focus_callback);
    glfwSetWindowIconifyCallback(window, window_iconify_callback);
    glfwSetWindowSizeCallback(window, window_resize_callback);
    glfwSetWindowContentScaleCallback(window, window_content_scale_callback);
    glfwSetWindowMaximizeCallback(window, window_maximize_callback);
    glfwSetWindowCloseCallback(window, window_close_callback);

    // Lock cursor func.
    lock_cursor_fn = [&](bool lock) {
        // Enable/disable ImGui reading mouse and keyboard interactions.
        if (lock)  ImGui::GetIO().ConfigFlags |= (ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard);
        else       ImGui::GetIO().ConfigFlags &= ~(ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard);

        glfwSetInputMode(window, GLFW_CURSOR, lock ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    };

    // Finish.
    glfwShowWindow(window);
}

void Graphics::Impl::destroy_glfw()
{
    glfwDestroyWindow(window);
    glfwTerminate();
}


void Graphics::Impl::request_load_settings()
{
    load_settings_flag = true;
    load_cam_orient_settings_flag = true;
}


Graphics::Impl::Frame_data& Graphics::Impl::get_current_frame()
{
    return frames[current_frame_idx % k_frame_overlap];
}

uint32_t Graphics::Impl::get_current_frame_idx()
{
    return (current_frame_idx % k_frame_overlap);
}

Vk_Image::Image& Graphics::Impl::get_current_swapchain_image()
{
    return gfx.swapchain_images[current_swapchain_image_idx];
}

VkImageView Graphics::Impl::get_current_swapchain_image_view()
{
    return gfx.swapchain_image_views[current_swapchain_image_idx];
}

VkSemaphore Graphics::Impl::get_current_swapchain_submit_semaphore()
{
    return gfx.swapchain_submit_semaphores[current_swapchain_image_idx];
}

VkExtent2D Graphics::Impl::get_swapchain_extent()
{
    return gfx.swapchain_extent;
}

void Graphics::Impl::create_debug_atmospheric_scattering_lut_texture_descriptors()
{
    VkResult err;

    // Create atmos scat image.
    // @WARNING: this is not a debug resource!!!
    constexpr Vk_Image::Allocated_image::Image_extent_3d k_atmos_scat_img_extent{ 128, 32, 32 };  // @HARDCODE
    atmospheric_scattering_lut_image = Vk_Image::Allocated_image::create_image_3d(
        VK_FORMAT_R16G16B16A16_SFLOAT,
        k_atmos_scat_img_extent,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |  // for copy to debug LUT image
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);

    // Create debug image.
    debug_atmospheric_scattering_lut_image = Vk_Image::Allocated_image::create_image_2d_array(
        VK_FORMAT_R16G16B16A16_SFLOAT,
        Vk_Image::Allocated_image::Image_extent_2d{ k_atmos_scat_img_extent.width,
                                                    k_atmos_scat_img_extent.height },
        k_atmos_scat_img_extent.depth,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);

    // Create texture sampler.
    VkSamplerCreateInfo sampler_info{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .anisotropyEnable = VK_FALSE,
        .maxLod = 1,
    };

    err = vkCreateSampler(gfx.device,
                          &sampler_info,
                          nullptr,
                          &debug_atmospheric_scattering_lut_image_slice_sampler);
    if (err)
        throw std::runtime_error("Failed to create VK sampler.");

    // Create descriptors.
    for (uint32_t i = 0; i < debug_atmospheric_scattering_lut_image->get_array_layers(); i++)
    {
        std::array<VkDescriptorImageInfo, 1> desc_img_infos{
            VkDescriptorImageInfo{
                .sampler = debug_atmospheric_scattering_lut_image_slice_sampler,
                .imageView =
                    debug_atmospheric_scattering_lut_image->get_image_view_of_array_layer(i),
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            },
        };

        // Descriptor layouts.
        if (i == 0)
        {
            using Descriptor_type_info = Graphics::Impl::Descriptor_type_info;

            debug_atmospheric_scattering_lut_image_slice_descriptor_layout =
                build_descriptor_layout(
                    {
                        { 0,
                          Descriptor_type_info{
                              .descriptor_type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                          } },
                    },
                    VK_SHADER_STAGE_FRAGMENT_BIT,
                    0);
        }

        // Descriptor.
        debug_atmospheric_scattering_lut_image_slice_descriptors.emplace_back(
            global_descriptor_allocator.allocate(
                debug_atmospheric_scattering_lut_image_slice_descriptor_layout));

        std::array<VkWriteDescriptorSet, 1> imgs_writes{
            VkWriteDescriptorSet{
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = debug_atmospheric_scattering_lut_image_slice_descriptors.back(),
                .dstBinding = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = desc_img_infos.data(),
            },
        };
        vkUpdateDescriptorSets(gfx.device, imgs_writes.size(), imgs_writes.data(), 0, nullptr);
    }
}


void Graphics::Impl::init_vulkan_instance()
{
    ZoneScoped;

    // Build vulkan instance (targeting Vulkan 1.3).
    vkb::InstanceBuilder builder;
    vkb::Result<vkb::Instance> instance_build_result{
        builder
            .set_app_name("Thea Cross-Platform (TXP) Renderer")
            .require_api_version(1, 3, 0)
        #ifndef NDEBUG
            .request_validation_layers(true)
            .set_debug_callback(txp_renderer_debug_callback)
        #endif
            .build()
    };
    if (!instance_build_result.has_value())
    {
        throw std::runtime_error("Vulkan instance creation failed.");
    }

    gfx.vkb_instance = instance_build_result.value();
    gfx.instance = gfx.vkb_instance.instance;
#ifndef NDEBUG
    gfx.debug_utils_messenger = gfx.vkb_instance.debug_messenger;
#endif
}

void Graphics::Impl::init_vulkan_window_surface()
{
    ZoneScoped;

    VkResult err = glfwCreateWindowSurface(gfx.instance, window, nullptr, &gfx.surface);
    if (err)
    {
        throw std::runtime_error("Vulkan surface creation failed.");
    }
}

void Graphics::Impl::init_vulkan_build_device()
{
    ZoneScoped;

    // Vulkan 1.3 features.
    VkPhysicalDeviceVulkan13Features vulkan13_features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = nullptr,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE,
    };

    // Vulkan 1.2 features.
    VkPhysicalDeviceVulkan12Features vulkan12_features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = nullptr,
        // For `vkCmdDrawIndexedIndirectCount`.
        .drawIndirectCount = VK_TRUE,
        // For `rgba16f` format.
        .shaderFloat16 = VK_TRUE,
        // For non-uniform, dynamic arrays of textures in shaders.
        .descriptorIndexing = VK_TRUE,
        .shaderSampledImageArrayNonUniformIndexing = VK_TRUE,
        .descriptorBindingVariableDescriptorCount = VK_TRUE,
        .runtimeDescriptorArray = VK_TRUE,
        // For buffer references in the stead of descriptor sets.
        .bufferDeviceAddress = VK_TRUE,
    };

    if constexpr (Vk_gfx_instance::k_feature_minmax_sampler_filter)
        vulkan12_features.samplerFilterMinmax = VK_TRUE;  // For MIN/MAX sampler when creating mip chains for occlusion culling.

    // Select physical device.
    vkb::PhysicalDeviceSelector selector{ gfx.vkb_instance };
    vkb::PhysicalDevice physical_device;
    {
        auto physical_device_selection{
            selector
                .set_minimum_version(1, 3)
                .set_required_features_13(vulkan13_features)
                .set_required_features_12(vulkan12_features)
                .set_surface(gfx.surface)
                .set_required_features({
                    // @NOTE: @FEATURES: Enable required features right here
                    .multiDrawIndirect = VK_TRUE,         // So that vkCmdDrawIndexedIndirect() can be called with a >1 drawCount. (@NOTE: not happening with current setup)
                    .depthClamp = VK_TRUE,                // For shadow maps, this is really nice.
                    // .fillModeNonSolid = VK_TRUE,          // To render wireframes.
                    .samplerAnisotropy = VK_TRUE,
                    .fragmentStoresAndAtomics = VK_TRUE,  // For the picking buffer! @TODO: If a release build then disable.
                    .shaderInt64 = VK_TRUE,  // For holding VkDeviceAddress as a var.
                })
                .select()
        };

        if (!physical_device_selection.has_value())
        {
            std::ostringstream err_msg;
            err_msg << "No physical device found that meets requirements.\n";
            for (auto const& det_msg : physical_device_selection.detailed_failure_reasons())
                err_msg << "  " << det_msg << "\n";

            throw std::runtime_error(err_msg.str());
        }

        physical_device = physical_device_selection.value();
    }
    gfx.physical_device = physical_device.physical_device;
    gfx.physical_device_properties = physical_device.properties;

    // Print phsyical device properties.
    {
        std::string const vk_sdk_header_version{
            std::to_string(VK_API_VERSION_MAJOR(VK_HEADER_VERSION_COMPLETE)) + "." +
            std::to_string(VK_API_VERSION_MINOR(VK_HEADER_VERSION_COMPLETE)) + "." +
            std::to_string(VK_API_VERSION_PATCH(VK_HEADER_VERSION_COMPLETE)) + "." +
            std::to_string(VK_API_VERSION_VARIANT(VK_HEADER_VERSION_COMPLETE))
        };
        std::string const api_version{
            std::to_string(VK_API_VERSION_MAJOR(gfx.physical_device_properties.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_MINOR(gfx.physical_device_properties.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_PATCH(gfx.physical_device_properties.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_VARIANT(gfx.physical_device_properties.apiVersion))
        };

        std::string const driver_version{ [vendor_id = gfx.physical_device_properties.vendorID,
                                           version =
                                               gfx.physical_device_properties.driverVersion]() {
            // @REF: https://github.com/SaschaWillems/vulkan.gpuinfo.org/blob/93ade5050f21d92556101e5ba285936bb14f93e1/includes/functions.php#L417
            switch (vendor_id)
            {
            case 0x10DE:  // NVIDIA
                return std::to_string((version >> 22) & 0x3ff) + "." +
                       std::to_string((version >> 14) & 0x0ff) + "." +
                       std::to_string((version >> 6) & 0x0ff) + "." +
                       std::to_string(version & 0x003f);
            case 0x8086:  // Intel
                return std::to_string(version >> 14) + "." + std::to_string(version & 0x3ff);
            case 5348:  // Broadcom
                assert(false);  // @TODO: implement.
            case 0x1010:  // Imagination Technologies
                assert(false);  // @TODO: implement.
            default:
                return std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                       std::to_string(VK_API_VERSION_MINOR(version)) + "." +
                       std::to_string(VK_API_VERSION_PATCH(version)) + "." +
                       std::to_string(VK_API_VERSION_VARIANT(version));
            }
        }() };

        std::string const vendor_id{
            [vendor_id = gfx.physical_device_properties.vendorID]() -> std::string {
                switch (vendor_id)
                {
                // @NOTE: these numbers are from https://pcisig.com/membership/member-companies
                case 0x106B: return "Apple";
                case 0x1022: return "AMD";
                case 0x10DE: return "NVIDIA";
                case 0x8086: return "Intel";
                case 0x13B5: return "ARM";
                case 0x17CB: return "Qualcomm";
                default: return "UNKNOWN: " + std::to_string(vendor_id);
                }
            }()
        };

        std::string const device_type{ [device_type = gfx.physical_device_properties.deviceType]() {
            switch (device_type)
            {
            case VK_PHYSICAL_DEVICE_TYPE_OTHER:          return "OTHER";
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "INTEGRATED GPU";
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return "DISCRETE GPU";
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return "VIRTUAL GPU";
            case VK_PHYSICAL_DEVICE_TYPE_CPU:            return "CPU";
            default:                                     return "UNKNOWN";
            }
        }() };

        BT_INFOF(
            "-=-=- Chosen Physical Device Properties -=-=-\n"
            "  VK_SDK_HEADER_VERSION : %s\n"
            "  API_VERSION           : %s\n"
            "  DRIVER_VERSION        : %s\n"
            "  VENDOR_ID             : %s\n"
            "  DEVICE_ID             : %u\n"
            "  DEVICE_TYPE           : %s\n"
            "  DEVICE_NAME           : %s\n",
            vk_sdk_header_version.c_str(),
            api_version.c_str(),
            driver_version.c_str(),
            vendor_id.c_str(),
            gfx.physical_device_properties.deviceID,
            device_type.c_str(),
            gfx.physical_device_properties.deviceName);
    }

    // Double check physical device limits.
    auto const& gpu_limits{ gfx.physical_device_properties.limits };
    if (gpu_limits.maxDescriptorSetSampledImages < k_texture_entry_budget ||
        gpu_limits.maxDescriptorSetSamplers < k_texture_entry_budget ||
        gpu_limits.maxComputeWorkGroupInvocations < k_compute_workgroup_invoc_budget ||
        gpu_limits.maxImageDimension2D < k_max_image_dimension_2d_budget)
    {
        BT_ERROR("GPU physical device limits are not met. Aborting.");
        throw std::runtime_error("Limits not met.");
    }

    // Build Vulkan device.
    vkb::DeviceBuilder device_builder{ physical_device };
    VkPhysicalDeviceShaderDrawParametersFeatures shader_draw_parameters_features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
        .pNext = nullptr,
        .shaderDrawParameters = VK_TRUE,
    };
    gfx.vkb_device =
        device_builder
            .add_pNext(&shader_draw_parameters_features)
            .build()
            .value();
    gfx.device = gfx.vkb_device.device;
}

void Graphics::Impl::init_vulkan_create_memory_allocator()
{
    ZoneScoped;

    // Initialize VMA.
    VmaAllocatorCreateInfo vma_allocator_info{
        .flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT,  // To access GPU pointers.
        .physicalDevice = gfx.physical_device,
        .device = gfx.device,
        .instance = gfx.instance,
    };
    vmaCreateAllocator(&vma_allocator_info, &gfx.allocator);
}

void Graphics::Impl::select_vulkan_window_surface_format()
{
    ZoneScoped;

    // Check for WSI support.
    // VkBool32 res;
    // vkGetPhysicalDeviceSurfaceSupportKHR(gfx.physical_device, gfx.graphics_queue_family_idx, gfx.surface, &res);
    // if (res != VK_TRUE)
    // {
    //     throw std::runtime_error("Error no WSI support on physical device.");
    // }

    // Select surface format.
    constexpr VkFormat request_surface_image_formats[]{ VK_FORMAT_B8G8R8A8_UNORM,
                                                        VK_FORMAT_R8G8B8A8_UNORM,
                                                        VK_FORMAT_B8G8R8_UNORM,
                                                        VK_FORMAT_R8G8B8_UNORM };
    constexpr VkColorSpaceKHR request_surface_color_space{ VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };

    // @TODO: look into hdr surface color spaces
    BT::date_deadline(2027, 2, 1);

    VkPhysicalDeviceSurfaceInfo2KHR surface_info{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR,
        .pNext = nullptr,
        .surface = gfx.surface,
    };
    uint32_t avail_cnt;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gfx.physical_device, gfx.surface, &avail_cnt, nullptr);

    std::vector<VkSurfaceFormatKHR> avail_formats;
    avail_formats.resize(avail_cnt);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gfx.physical_device,
                                         gfx.surface,
                                         &avail_cnt,
                                         avail_formats.data());

    bool found{ false };
    for (auto const& avail_format : avail_formats)
    {
        for (auto request_format : request_surface_image_formats)
        {
            if (avail_format.format == request_format &&
                avail_format.colorSpace == request_surface_color_space)
            {
                gfx.surface_format.format = avail_format.format;
                gfx.surface_format.colorSpace = avail_format.colorSpace;
                found = true;
                break;
            }
        }
    }
    if (!found)
    {
        gfx.surface_format.format = avail_formats.front().format;
        gfx.surface_format.colorSpace = avail_formats.front().colorSpace;
    }
}

void Graphics::Impl::init_vulkan_build_swapchain()
{
    ZoneScoped;

    // Get framebuffer size (if different from window size).
    int fb_width, fb_height;
    glfwGetFramebufferSize(window, &fb_width, &fb_height);

    // Check for if doing a swapchain rebuild.
    bool building_brand_new_swapchain{ gfx.swapchain == VK_NULL_HANDLE };
    VkSwapchainKHR old_swapchain{ gfx.swapchain };  // Will be NULL if new swapchain.

    // Build swapchain.
    vkb::SwapchainBuilder swapchain_builder{ gfx.physical_device, gfx.device, gfx.surface };

    if (settings.is_vsync_on)
    {
        swapchain_builder
            .set_desired_present_mode(VK_PRESENT_MODE_FIFO_RELAXED_KHR)  // Vsync while allowing late frames
            .add_fallback_present_mode(VK_PRESENT_MODE_FIFO_KHR);        // Vsync
    }
    else
    {
        swapchain_builder
            .set_desired_present_mode(VK_PRESENT_MODE_MAILBOX_KHR)     // G-Sync
            .add_fallback_present_mode(VK_PRESENT_MODE_IMMEDIATE_KHR)  // Freesync / Vsync off
            .add_fallback_present_mode(VK_PRESENT_MODE_FIFO_KHR);      // Vsync (fallback)
    }

    vkb::Swapchain swapchain{
        swapchain_builder
            .set_old_swapchain(old_swapchain)  // @NOTE: first init will be NULL_HANDLE.
            .set_desired_extent(fb_width, fb_height)
            .set_desired_format(gfx.surface_format)
            .set_image_usage_flags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT)
            .build()
            .value()
    };

    if (!building_brand_new_swapchain)
    {   // Delete old stuff (once old swapchain got used for the rebuild).
        vkDestroySwapchainKHR(gfx.device, old_swapchain, nullptr);
        for (auto img_view : gfx.swapchain_image_views)
        {
            vkDestroyImageView(gfx.device, img_view, nullptr);
        }
        gfx.swapchain_images.clear();
        gfx.swapchain_image_views.clear();
    }

    gfx.swapchain = swapchain.swapchain;

    gfx.swapchain_images = ([&]() {
        auto swapchain_imgs_val = swapchain.get_images().value();

        std::vector<Vk_Image::Image> images;
        images.reserve(swapchain_imgs_val.size());

        for (auto img : swapchain_imgs_val)
            images.emplace_back(img, VK_IMAGE_ASPECT_COLOR_BIT);
        
        return images;
    })();

    gfx.swapchain_image_views = swapchain.get_image_views().value();

    if (building_brand_new_swapchain)
        gfx.swapchain_submit_semaphores.resize(gfx.swapchain_images.size());
    else if (gfx.swapchain_submit_semaphores.size() != gfx.swapchain_images.size())
        throw std::runtime_error(
            "Swapchain image count changed. No handling implemented for this case!!");

    gfx.swapchain_image_format = swapchain.image_format;
    gfx.swapchain_extent.width = fb_width;
    gfx.swapchain_extent.height = fb_height;
}

void Graphics::Impl::init_vulkan_retrieve_queues()
{
    ZoneScoped;

    gfx.graphics_queue = gfx.vkb_device.get_queue(vkb::QueueType::graphics).value();
    gfx.graphics_queue_family_idx = gfx.vkb_device.get_queue_index(vkb::QueueType::graphics).value();

    // @THEA: getting more queues will be a bit more complicated. It seems that on the M4 pro chip
    //   there are 4 queue families which all have complete capabilities, so using the `compute` or
    //   `transfer` flags will actually not find them!
    // @TODO: figure out some way to get multiple queues as long as they have one of the wanted
    //   capabilities. ALSO, would be good to really think about the queue architecture for this to
    //   really shine.  -Thea 2026/02/04
    // @AMEND: so with kosmickrisp just only having 1 queue on the device, i think i'll just leave
    //   it be at one queue to rule them all.  -Thea 2026/10/02

    // @NOTE: the vv below vv queues are left unused currently.

    // gfx.async_compute_queue = gfx.vkb_device.get_queue(vkb::QueueType::compute).value();
    // gfx.async_compute_queue_family_idx = gfx.vkb_device.get_queue_index(vkb::QueueType::compute).value();

    // gfx.transfer_queue = gfx.vkb_device.get_queue(vkb::QueueType::transfer).value();
    // gfx.transfer_queue_family_idx = gfx.vkb_device.get_queue_index(vkb::QueueType::transfer).value();
}

void Graphics::Impl::init_vulkan_create_cmd_structures()
{
    ZoneScoped;

    VkResult err;

    VkCommandPoolCreateInfo cmd_pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = gfx.graphics_queue_family_idx,
    };

    for (uint32_t i = 0; i < k_frame_overlap; i++)
    {
        err = vkCreateCommandPool(gfx.device, &cmd_pool_info, nullptr, &frames[i].command_pool);
        if (err)
        {
            throw std::runtime_error("Vulkan command pool creation failed for frame #");
        }

        frames[i].graphics_queue_command_buffer.allocate(gfx.device,
                                                         frames[i].command_pool,
                                                         true);

    #if TRACY_ENABLE
        // Create tracy vulkan context.
        frames[i].graphics_queue_command_buffer.tracy_vk_ctx_init(gfx.physical_device,
                                                                  gfx.device,
                                                                  gfx.graphics_queue);
    #endif // TRACY_ENABLE
    }
}

void Graphics::Impl::init_vulkan_create_sync_structures()
{
    ZoneScoped;

    VkResult err;

    // Create fence to sync when gpu has finished rendering the frame.
    VkFenceCreateInfo fence_create_info{
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT,  // For waiting on it for the first frame.
    };

    for (auto& sss : gfx.swapchain_submit_semaphores)
    {
        sss = create_semaphore();
    }

    for (uint32_t i = 0; i < k_frame_overlap; i++)
    {
        err = vkCreateFence(gfx.device, &fence_create_info, nullptr, &frames[i].render_fence);
        if (err)
        {
            throw std::runtime_error("Vulkan render fence creation failed.");
        }

        frames[i].acquire_nxt_img_semaphore = create_semaphore();
    }
}

void Graphics::Impl::init_vulkan_create_query_pool()
{
    ZoneScoped;

    VkResult err;

    // Create query pool for getting GPU timestamps.
    VkQueryPoolCreateInfo query_pool_info{
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .pNext = nullptr,
        .queryType = VK_QUERY_TYPE_TIMESTAMP,
        .queryCount = 2,
    };

    for (uint32_t i = 0; i < k_frame_overlap; i++)
    {
        frames[i].gpu_profiler.init(gfx.device, gfx.physical_device_properties);
    }
}

void Graphics::Impl::init_vulkan_for_imgui()
{
    ZoneScoped;

    {   // Create descriptor pool.
        VkDescriptorPoolSize pool_sizes[]{
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
              IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE + 1024 },  // @NOCHECKIN: This may be unnecessary since desc pool stuff hasn't gone over yet???
        };
        VkDescriptorPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool_info.maxSets = 0;
        for (VkDescriptorPoolSize& pool_size : pool_sizes)
            pool_info.maxSets += pool_size.descriptorCount;
        pool_info.poolSizeCount = static_cast<uint32_t>(IM_ARRAYSIZE(pool_sizes));
        pool_info.pPoolSizes = pool_sizes;

        VkResult err;
        err = vkCreateDescriptorPool(gfx.device,
                                     &pool_info,
                                     nullptr,
                                     &gfx.imgui_desc_pool);
        if (err)
        {
            throw std::runtime_error("Creating ImGui descriptor pool failed.");
        }
    }

    // Setup dear ImGui context.
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // Enable keyboard controls
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;   // Enable gamepad controls
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;      // Enable docking

    // @NOTE: disabled viewports due to performance loss and incorrect swapchain timing in current
    //        ImGui code.  -Thea 2026/02/14
    // @AMEND: also, on Linux, only X11 is supported for viewports. Wayland is not. So it's disabled
    //         in the actual code for this functionality in wayland linux.  -Thea 2026/02/15
    #if 0
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;    // Enable multi-viewport / platform windows
    // io.ConfigViewportsNoAutoMerge = true;
    // io.ConfigViewportsNoTaskBarIcon = true;
    #endif // 0

    // Setup dear ImGui style.
    ImGui::StyleColorsDark();

    // Setup scaling.
    ImGuiStyle& style = ImGui::GetStyle();
    style.ScaleAllSizes(monitor_scale);  // Bake a fixed style scale. (until we have a solution for dynamic style scaling, changing this requires resetting Style + calling this again)
    style.FontScaleDpi = monitor_scale;  // Set initial font scale. (using io.ConfigDpiScaleFonts=true makes this unnecessary. We leave both here for documentation purpose)
    io.ConfigDpiScaleFonts = true;       // [Experimental] Automatically overwrite style.FontScaleDpi in Begin() when Monitor DPI changes. This will scale fonts but _NOT_ scale sizes/padding for now.
    io.ConfigDpiScaleViewports = true;   // [Experimental] Scale Dear ImGui and Platform Windows when Monitor DPI changes.

    // When viewports are enabled make window corners sharp and opaque.
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        style.WindowRounding = 0.0f;
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
    }

    // Setup platform/renderer backends.
    ImGui_ImplGlfw_InitForVulkan(window, true);
    ImGui_ImplVulkan_InitInfo init_info{};
    init_info.ApiVersion = VK_API_VERSION_1_3;
    init_info.Instance = gfx.instance;
    init_info.PhysicalDevice = gfx.physical_device;
    init_info.Device = gfx.device;
    init_info.QueueFamily = gfx.graphics_queue_family_idx;
    init_info.Queue = gfx.graphics_queue;
    init_info.PipelineCache = gfx.pipeline_cache;
    init_info.DescriptorPool = gfx.imgui_desc_pool;
    init_info.MinImageCount = static_cast<uint32_t>(gfx.swapchain_images.size());
    init_info.ImageCount = static_cast<uint32_t>(gfx.swapchain_images.size());
    init_info.Allocator = nullptr;
    init_info.UseDynamicRendering = true;

    VkPipelineRenderingCreateInfo pipe_rend_create_info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &gfx.swapchain_image_format,
    };
    init_info.PipelineInfoMain.PipelineRenderingCreateInfo = pipe_rend_create_info;
    init_info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    ImGui_ImplVulkan_Init(&init_info);

    ImGuizmo::SetImGuiContext(ImGui::GetCurrentContext());
}

void Graphics::Impl::init_vulkan_render_graph_resources()
{
    ZoneScoped;

    Vk_Image::Allocated_image::set_vk_props(gfx.physical_device, gfx.device, gfx.allocator);

    std::vector<Render_view_size> const default_rend_view_sizes{
        Render_view_size{ .width = 1280, .height = 720 }
    };

    set_render_view_sizes(default_rend_view_sizes);

    // Create model transform set buffer.
    for (auto& frame : frames)
    {
        frame.lighting_data_buffer.create(
            gfx.device,
            gfx.allocator,
            sizeof(gpu_type::Lighting_data),
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                VMA_ALLOCATION_CREATE_MAPPED_BIT);
        frame.per_instance_data_collection_buffer.create(
            gfx.device,
            gfx.allocator,
            sizeof(gpu_type::Per_instance_data_collection),
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                VMA_ALLOCATION_CREATE_MAPPED_BIT);
        frame.model_transform_set_buffer.create(
            gfx.device,
            gfx.allocator,
            sizeof(gpu_type::Model_transform_set),
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                VMA_ALLOCATION_CREATE_MAPPED_BIT);
        frame.sprite_data_set_buffer.create(
            gfx.device,
            gfx.allocator,
            sizeof(gpu_type::Sprite_data_set),
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
}

void Graphics::Impl::init_vulkan_create_descriptors()
{
    ZoneScoped;

    // @TODO: @THEA: abstract this into the reflection-based version.

    std::vector<Descriptor_allocator::Pool_size_ratio> sizes{
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4 },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 10 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 },
    };

    global_descriptor_allocator.init_pool(gfx.device, gfx.allocator, 10, std::move(sizes));

    // Create texture descriptor for atmos LUT debug view.
    create_debug_atmospheric_scattering_lut_texture_descriptors();

    // Create shadow atlas texture descriptor.
    create_shadow_atlas_texture_descriptor();
}

void Graphics::Impl::rebuild_vulkan_swapchain()
{
    ZoneScoped;

    wait_until_gpu_idle();
    init_vulkan_build_swapchain();
    rebuild_swapchain_flag = false;
}

void Graphics::Impl::destroy_vulkan()
{
    ZoneScoped;

    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    vkDestroyDescriptorPool(gfx.device, gfx.imgui_desc_pool, nullptr);

    for (auto sss : gfx.swapchain_submit_semaphores)
    {
        vkDestroySemaphore(gfx.device, sss, nullptr);
    }
    for (auto& frame : frames)
    {
        frame.gpu_profiler.teardown();
        vkDestroyFence(gfx.device, frame.render_fence, nullptr);
        vkDestroySemaphore(gfx.device, frame.acquire_nxt_img_semaphore, nullptr);
    }

    for (auto& frame : frames)
    {
        for (auto& env_data_buffer : frame.environment_data_buffers)
        {
            env_data_buffer.destroy();
        }
        frame.lighting_data_buffer.destroy();
        frame.per_instance_data_collection_buffer.destroy();
        frame.model_transform_set_buffer.destroy();
        frame.sprite_data_set_buffer.destroy();
    }

    combined_static_model.vertex_index_buffer.destroy();

    if (!combined_deformed_model.vertex_index_buffer.is_created())
    {
        BT_WARN("`combined_deformed_model.vertex_index_buffer` was never created.");
        combined_deformed_model.vertex_index_buffer.set_created_check(false);
    }
    else
    {
        combined_deformed_model.vertex_index_buffer.destroy();
    }

    for (size_t i = 0; i < render_views.size(); i++)
    {
        Vk_Image::Allocated_image::teardown_render_view_size_based_images(i);
    }
    Vk_Image::Allocated_image::teardown_render_view_size_based_images(-1);  // non render view imgs

    vkDestroySampler(gfx.device, render_view_imgui_image_sampler, nullptr);
    vkDestroySampler(gfx.device, debug_atmospheric_scattering_lut_image_slice_sampler, nullptr);
    vkDestroySampler(gfx.device, shadow_atlas_texture_image_sampler, nullptr);

    for (auto desc_layout : built_descriptor_layouts)
    {
        vkDestroyDescriptorSetLayout(gfx.device, desc_layout, nullptr);
    }
    global_descriptor_allocator.teardown_pool();

    for (auto& frame : frames)
    {
        vkDestroyCommandPool(gfx.device, frame.command_pool, nullptr);

    #if TRACY_ENABLE
        frame.graphics_queue_command_buffer.tracy_vk_ctx_destroy();
    #endif // TRACY_ENABLE
    }

    Shader::destroy_built_pipelines(gfx.device);

    vmaDestroyAllocator(gfx.allocator);

    // Destroy swapchain.
    vkDestroySwapchainKHR(gfx.device, gfx.swapchain, nullptr);
    for (auto img_view : gfx.swapchain_image_views)
    {
        vkDestroyImageView(gfx.device, img_view, nullptr);
    }

    vkDestroySurfaceKHR(gfx.instance, gfx.surface, nullptr);
#ifndef NDEBUG
    vkb::destroy_debug_utils_messenger(gfx.instance, gfx.debug_utils_messenger);
#endif // NDEBUG

    vkDestroyDevice(gfx.device, nullptr);
    vkDestroyInstance(gfx.instance, nullptr);
}

void Graphics::Impl::construct_ktx_vk_device_info()
{
    // ktxVulkanDeviceInfo kvdi{
    //     .instance = gfx.instance,
    //     .physicalDevice = gfx.physical_device,
    //     .device = gfx.device,
    //     .queue = gfx.graphics_queue,  // @TODO: maybe add to transfer queue? This should be good enough for now tho.  -Thea 2026/02/08
    //     .cmdBuffer = frames.front().graphics_queue_command_buffer.get(),
    //     .cmdPool = frames.front().command_pool,
    // };

    ktx_vk_accum_size = 0;

    ktxVulkanDeviceInfo_Construct(&ktx_vk_device_info,
                                  gfx.physical_device,
                                  gfx.device,
                                  gfx.graphics_queue,
                                  frames.front().command_pool,  // Use first available command pool.
                                  nullptr);
}

size_t Graphics::Impl::destruct_ktx_vk_device_info()
{
    ktxVulkanDeviceInfo_Destruct(&ktx_vk_device_info);
    return ktx_vk_accum_size;
}

ktxVulkanTexture Graphics::Impl::load_and_upload_texture(std::string const& fname)
{   // Load from file.
    ktxTexture* ktxtexture;
    KTX_error_code ktxresult;

    ktxresult = ktxTexture_CreateFromNamedFile(fname.c_str(),
                                               KTX_TEXTURE_CREATE_NO_FLAGS,
                                               &ktxtexture);
    if (ktxresult != KTX_SUCCESS)
    {
        std::stringstream ss;
        ss << "Creation of ktxTexture from \"" << fname
           << "\" failed: " << ktxErrorString(ktxresult) << "\n"
           << "  errno: " << errno;
        throw std::runtime_error(ss.str());
    }

    ktx_vk_accum_size += ktxTexture_GetDataSize(ktxtexture);

    // Upload to GPU.
    ktxVulkanTexture ktx_vk_texture;

    ktxresult = ktxTexture_VkUpload(ktxtexture, &ktx_vk_device_info, &ktx_vk_texture);
    if (ktxresult != KTX_SUCCESS)
    {
        std::stringstream ss;
        ss << "ktxTexture_VkUploadEx() failed: " << ktxErrorString(ktxresult);
        throw std::runtime_error(ss.str());
    }

    // Find orientation of ST texcoords.
    int32_t texcoords_s_sign{ 1 };
    int32_t texcoords_t_sign{ 1 };

    char* p_val;
    uint32_t val_len;
    if (KTX_SUCCESS == ktxHashList_FindValue(&ktxtexture->kvDataHead,
                                             KTX_ORIENTATION_KEY,
                                             &val_len,
                                             (void**)&p_val))
    {
        char s, t;
        if (sscanf(p_val, KTX_ORIENTATION2_FMT, &s, &t) == 2)
        {
            if (s == 'l') texcoords_s_sign = -1;
            if (t == 'u') texcoords_t_sign = -1;
        }
    }

    // Cleanup.
    ktxTexture_Destroy(ktxtexture);

    // Finish.
    return ktx_vk_texture;
}

void Graphics::Impl::add_texture_entry(std::string const& texture_name,
                                       ktxVulkanTexture&& allocated_image)
{
    texture_entries.emplace(texture_name, std::move(allocated_image));
}

void Graphics::Impl::destroy_texture_entries()
{
    for (auto& [_, texture_entry] : texture_entries)
    {
        vkDestroySampler(gfx.device, texture_entry.sampler, nullptr);
        vkDestroyImageView(gfx.device, texture_entry.image_view, nullptr);
        ktxVulkanTexture_Destruct(&texture_entry.texture, gfx.device, nullptr);
    }
}


size_t Graphics::Impl::upload_model_entries_to_gpu(Render_model_data_collection& data_collection)
{   // Get static model information.
    // @TODO: change this to getting a list of model-data-set indexes, instead of getting names then translating list of names to indexes.
    std::vector<std::string> static_model_names =
        data_collection.get_static_model_data_set_name_list();

    std::vector<Static_model_data_set*> static_models;
    static_models.reserve(static_model_names.size());

    for (auto const& name : static_model_names)
        static_models.emplace_back(
            const_cast<Static_model_data_set*>(&data_collection.get_static_model_data_set(
                data_collection.get_static_model_data_set_idx(name))));

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Transform to singular static model.

    // Reserve space for vertices and indices.
    size_t vertex_count{ 0 };
    size_t index_count{ 0 };

    for (auto* model : static_models)
    {
        // @NOTE: using `vertex_count` for offset since that is the base of the vertex index.
        model->vertex_index_offset = vertex_count;

        vertex_count += model->vertices.size();

        for (auto& mesh : model->meshes)
        {   // Mark where to start in index buffer for this mesh.
            model->first_index_offsets.emplace_back(index_count);

            index_count += mesh.indices.size();
        }
    }

    // Copy vertices and indices.
    std::vector<Vertex> combined_vertices(vertex_count);
    std::vector<uint32_t> combined_indices(index_count);

    vertex_count = 0;
    index_count = 0;

    for (auto* model : static_models)
    {
        std::memcpy(combined_vertices.data() + vertex_count,
                    model->vertices.data(),
                    model->vertices.size() * sizeof(Vertex));
        vertex_count += model->vertices.size();

        for (auto const& mesh : model->meshes)
        {
            std::memcpy(combined_indices.data() + index_count,
                        mesh.indices.data(),
                        mesh.indices.size() * sizeof(uint32_t));
            index_count += mesh.indices.size();
        }
    }

    // Upload to GPU.
    // @REF: using method from "https://howtovulkan.com/#loading-meshes" instead of staging buffers.
    //         -Thea 2026/02/21
    VkDeviceSize vertex_buf_size{ sizeof(Vertex) * combined_vertices.size() };
    VkDeviceSize index_buf_size{ sizeof(uint32_t) * combined_indices.size() };

    if (vertex_buf_size == 0)
    {
        BT_WARN("No models to upload in combined static model.");
        return 0;
    }

    size_t const total_vertex_index_buffer_size{ vertex_buf_size + index_buf_size };

    combined_static_model.vertex_index_buffer.create(
        gfx.device,
        gfx.allocator,
        total_vertex_index_buffer_size,
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT);

    combined_static_model.offset_to_index_buffer = vertex_buf_size;

    void* p_mapped_data{ combined_static_model.vertex_index_buffer.get_p_mapped_data() };
    auto offset_to_idx_buf{ combined_static_model.offset_to_index_buffer };

    std::memcpy(p_mapped_data,
                combined_vertices.data(),
                vertex_buf_size);
    std::memcpy(reinterpret_cast<char*>(p_mapped_data) + offset_to_idx_buf,
                combined_indices.data(),
                index_buf_size);

    return total_vertex_index_buffer_size;
}

size_t Graphics::Impl::upload_model_skins_to_gpu(Render_model_data_collection& data_collection)
{   // Get static model information.
    // @TODO: change this to getting a list of model-skin indexes, instead of getting names then translating list of names to indexes.
    std::vector<std::string> model_skin_names =
        data_collection.get_deformed_model_skin_name_list();

    std::vector<Deformed_model_skin*> model_skins;
    model_skins.reserve(model_skin_names.size());

    for (auto const& name : model_skin_names)
        model_skins.emplace_back(
            const_cast<Deformed_model_skin*>(&data_collection.get_deformed_model_skin(
                data_collection.get_deformed_model_skin_idx(name))));

    size_t stat_total_size{ 0 };

    // Process each model skin.
    for (auto* model_skin : model_skins)
    {
        // Create buffer for model skins.
        model_skin->vert_skin_data_buffer.create(
            gfx.device,
            gfx.allocator,
            model_skin->vert_skin_datas.size() * sizeof(Vertex_skin_data),
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                VMA_ALLOCATION_CREATE_MAPPED_BIT);

        // Upload data.
        std::memcpy(model_skin->vert_skin_data_buffer.get_p_mapped_data(),
                    model_skin->vert_skin_datas.data(),
                    model_skin->vert_skin_datas.size() * sizeof(Vertex_skin_data));

        stat_total_size += model_skin->vert_skin_datas.size() * sizeof(Vertex_skin_data);
    }

    return stat_total_size;
}

void Graphics::Impl::build_deformed_combined_model(
        Render_model_data_collection& data_collection)  // @COPYPASTA of `upload_model_entries_to_gpu()`
{   // Get deformed model information.
    // @TODO: change this to getting a list of model-data-set indexes, instead of getting names then translating list of names to indexes.
    std::vector<Deformed_model_data_set*> deformed_models =
        data_collection.get_all_deformed_models();

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Transform to singular deformed model.

    // Reserve space for vertices and indices.
    size_t vertex_count{ 0 };
    size_t index_count{ 0 };

    for (auto* model : deformed_models)
    {
        // @NOTE: using `vertex_count` for offset since that is the base of the vertex index.
        model->deformed_model.vertex_index_offset = vertex_count;

        auto const& base_static_model{ data_collection.get_static_model_data_set(
            model->base_static_model_idx) };
        vertex_count += base_static_model.vertices.size();

        for (auto& mesh : model->deformed_model.meshes)
        {   // Mark where to start in index buffer for this mesh.
            model->deformed_model.first_index_offsets.emplace_back(index_count);

            index_count += mesh.indices.size();
        }
    }

    // Copy vertices and indices.
    std::vector<Vertex> combined_vertices(vertex_count);
    std::vector<uint32_t> combined_indices(index_count);

    vertex_count = 0;
    index_count = 0;

    for (auto const* model : deformed_models)
    {
        auto const& base_static_model{ data_collection.get_static_model_data_set(
            model->base_static_model_idx) };

        std::memcpy(combined_vertices.data() + vertex_count,
                    base_static_model.vertices.data(),
                    base_static_model.vertices.size() * sizeof(Vertex));
        vertex_count += base_static_model.vertices.size();

        for (auto const& mesh : model->deformed_model.meshes)
        {
            std::memcpy(combined_indices.data() + index_count,
                        mesh.indices.data(),
                        mesh.indices.size() * sizeof(uint32_t));
            index_count += mesh.indices.size();
        }
    }

    // Upload to GPU.
    // @REF: using method from "https://howtovulkan.com/#loading-meshes" instead of staging buffers.
    //         -Thea 2026/02/21
    VkDeviceSize vertex_buf_size{ sizeof(Vertex) * combined_vertices.size() };
    VkDeviceSize index_buf_size{ sizeof(uint32_t) * combined_indices.size() };

    if (vertex_buf_size == 0)
    {
        BT_WARN("No models to upload in combined static model.");
        return;
    }

    if (combined_deformed_model.vertex_index_buffer.is_created())
        combined_deformed_model.vertex_index_buffer.destroy();  // Destroy before recreating.

    combined_deformed_model.vertex_index_buffer.create(
        gfx.device,
        gfx.allocator,
        vertex_buf_size + index_buf_size,
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT);

    combined_deformed_model.offset_to_index_buffer = vertex_buf_size;

    void* p_mapped_data{ combined_deformed_model.vertex_index_buffer.get_p_mapped_data() };
    auto offset_to_idx_buf{ combined_deformed_model.offset_to_index_buffer };

    std::memcpy(p_mapped_data,
                combined_vertices.data(),
                vertex_buf_size);
    std::memcpy(reinterpret_cast<char*>(p_mapped_data) + offset_to_idx_buf,
                combined_indices.data(),
                index_buf_size);
}

void Graphics::Impl::create_joint_transforms_buffers(Render_model_data_collection& data_collection)
{
    for (auto* def_mod : data_collection.get_all_deformed_models())
    {
        if (!def_mod->joint_transforms_buffer.is_created())
        {   // Create joint transforms buffer.
            def_mod->joint_transforms_buffer.create(
                gfx.device,
                gfx.allocator,
                def_mod->model_skin.joints_sorted_breadth_first.size() * sizeof(mat4s),
                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                    VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                    VMA_ALLOCATION_CREATE_MAPPED_BIT);

            // Load identity transform onto GPU.
            for (size_t i = 0; i < def_mod->model_skin.joints_sorted_breadth_first.size(); i++)
            {
                auto* joint_trans_buf_ptr{ static_cast<mat4s*>(
                    def_mod->joint_transforms_buffer.get_p_mapped_data()) };
                glm_mat4_identity(joint_trans_buf_ptr->raw);
                joint_trans_buf_ptr++;
            }
        }
    }
}


VkDescriptorSetLayout Graphics::Impl::build_descriptor_layout(
    Descriptor_binding_set_t&& bindings,
    VkShaderStageFlags shader_stages,
    VkDescriptorSetLayoutCreateFlags flags)
{
    assert(gfx.device);
    assert(gfx.allocator);

    std::vector<VkDescriptorSetLayoutBinding> layout_bindings;
    layout_bindings.reserve(bindings.size());

    // Optional: variable descriptor count binding.
    uint32_t num_variable_descriptor_count_bindings{ 0 };
    VkDescriptorBindingFlags desc_variable_flag;
    VkDescriptorSetLayoutBindingFlagsCreateInfo desc_binding_flags_info;

    for (auto [bind_idx, descriptor_type] : bindings)
    {
        layout_bindings.emplace_back(VkDescriptorSetLayoutBinding{
            .binding = bind_idx,
            .descriptorType = descriptor_type.descriptor_type,
            .descriptorCount = (!descriptor_type.use_variable_descriptor_count_binding_flag
                                    ? 1
                                    : descriptor_type.variable_descriptor_count),
            .stageFlags = shader_stages,
        });

        // Optional: variable descriptor count binding.
        if (descriptor_type.use_variable_descriptor_count_binding_flag)
        {
            desc_variable_flag = VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
            desc_binding_flags_info = VkDescriptorSetLayoutBindingFlagsCreateInfo{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                .bindingCount = 1,
                .pBindingFlags = &desc_variable_flag
            };

            num_variable_descriptor_count_bindings++;
        }
    }

    // Failsafe.
    if (num_variable_descriptor_count_bindings > 1)
    {
        BT_ERRORF(
            "Unable to support more than 1 variable descriptor count binding. Num registered: %u",
            num_variable_descriptor_count_bindings);
        throw std::runtime_error("Unsupported operation. Add support for this.");  // @THEA: also I don't know how to support multiple of these lol.
    }

    VkDescriptorSetLayoutCreateInfo layout_info{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = (num_variable_descriptor_count_bindings == 0 ? nullptr : &desc_binding_flags_info),
        .flags = flags,
        .bindingCount = static_cast<uint32_t>(layout_bindings.size()),
        .pBindings = layout_bindings.data(),
    };

    // Create descriptor set layout.
    VkDescriptorSetLayout layout;
    VkResult err = vkCreateDescriptorSetLayout(gfx.device,
                                               &layout_info,
                                               nullptr,
                                               &layout);
    if (err)
        throw std::runtime_error("Creating descriptor set layout failed.");

    built_descriptor_layouts.emplace_back(layout);

    return layout;
}

void Graphics::Impl::create_shadow_atlas_texture_descriptor()
{
    VkResult err;

    constexpr Vk_Image::Allocated_image::Image_extent_2d k_atlas_extent{ 4096, 4096 };

    // Create shadow atlas texture.
    shadow_atlas_texture_image = Vk_Image::Allocated_image::create_image_2d(
        VK_FORMAT_R32_SFLOAT,
        k_atlas_extent,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);

    shadow_atlas_depth_image =
        Vk_Image::Allocated_image::create_image_depth_buffer(k_atlas_extent);

    // Create texture sampler.
    VkSamplerCreateInfo sampler_info{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        // .magFilter = VK_FILTER_NEAREST,
        // .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .anisotropyEnable = VK_FALSE,
        .maxLod = 1,
    };

    err = vkCreateSampler(gfx.device, &sampler_info, nullptr, &shadow_atlas_texture_image_sampler);
    if (err)
        throw std::runtime_error("Failed to create VK sampler.");

    // Create descriptors.
    std::array<VkDescriptorImageInfo, 1> desc_img_infos{
        VkDescriptorImageInfo{
            .sampler = shadow_atlas_texture_image_sampler,
            .imageView = shadow_atlas_texture_image->get_image_view(),
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        },
    };

    // Descriptor layouts.
    using Descriptor_type_info = Graphics::Impl::Descriptor_type_info;

    shadow_atlas_texture_descriptor_layout = build_descriptor_layout(
        {
            { 0,
              Descriptor_type_info{
                  .descriptor_type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
              } },
        },
        VK_SHADER_STAGE_FRAGMENT_BIT,
        0);

    // Descriptor.
    shadow_atlas_texture_descriptor_set =
        global_descriptor_allocator.allocate(shadow_atlas_texture_descriptor_layout);

    std::array<VkWriteDescriptorSet, 1> imgs_writes{
        VkWriteDescriptorSet{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = shadow_atlas_texture_descriptor_set,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &desc_img_infos[0],
        },
    };
    vkUpdateDescriptorSets(gfx.device, imgs_writes.size(), imgs_writes.data(), 0, nullptr);

    // Shadow atlas entries.
    auto const add_shadow_atlas_entry_fn =
        [this](size_t shadow_idx, ivec2 atlas_pos, ivec2 atlas_extent, uint32_t pcf_radius) {
            glm_ivec2_copy(atlas_pos, shadow_atlas_entries[shadow_idx].atlas_pos);
            glm_ivec2_copy(atlas_extent, shadow_atlas_entries[shadow_idx].atlas_extent);
            shadow_atlas_entries[shadow_idx].pcf_radius = pcf_radius;

            for (auto& frame : frames)
            {
                auto& light_data{ *static_cast<gpu_type::Lighting_data*>(
                    frame.lighting_data_buffer.get_p_mapped_data()) };

                constexpr VkExtent2D k_atlas_extent{ 4096, 4096 };  // @COPYPASTA

                light_data.directional_shadows[shadow_idx].shadow_atlas_uv_min[0] =
                    (static_cast<float_t>(atlas_pos[0]) / k_atlas_extent.width);
                light_data.directional_shadows[shadow_idx].shadow_atlas_uv_min[1] =
                    (static_cast<float_t>(atlas_pos[1]) / k_atlas_extent.height);

                light_data.directional_shadows[shadow_idx].shadow_atlas_uv_max[0] =
                    (static_cast<float_t>(atlas_pos[0] + atlas_extent[0]) / k_atlas_extent.width);
                light_data.directional_shadows[shadow_idx].shadow_atlas_uv_max[1] =
                    (static_cast<float_t>(atlas_pos[1] + atlas_extent[1]) / k_atlas_extent.height);

                light_data.directional_shadows[shadow_idx].pcf_radius = pcf_radius;
            }
        };

    // @HARDCODE: 1 is sharper and has less peter panning, but you can see the individual shadow
    //            texels. 2 is opposite  -Thea 2026/11/21
    // @NOTE: in the shader, the pcf gets 0.5 added to it which gives a little more softness
    //        (similar to 2) without introducing any acne (bypasses the biasing), so 1 is probably
    //        the best option since 0 doesn't look good.  -Thea 2026/11/21
    constexpr uint32_t k_pcf_radius{ 1 };

    add_shadow_atlas_entry_fn(0, ivec2{ 0, 0 }, ivec2{ 1024, 1024 }, k_pcf_radius);
    add_shadow_atlas_entry_fn(1, ivec2{ 1024, 0 }, ivec2{ 1024, 1024 }, k_pcf_radius);
    add_shadow_atlas_entry_fn(2, ivec2{ 2048, 0 }, ivec2{ 1024, 1024 }, k_pcf_radius);
    add_shadow_atlas_entry_fn(3, ivec2{ 3072, 0 }, ivec2{ 1024, 1024 }, k_pcf_radius);
}

void Graphics::Impl::create_all_textures_descriptor()
{
    // Create all-texture descriptor image infos.
    if (texture_entries.empty())
    {
        BT_ERROR(
            "Cannot create descriptor set with empty texture entries. Add entries or else I will "
            "be very disappointed. Not mad, just disappointed.");
        throw std::runtime_error("No texture entries.");
    }

    if (texture_entries.size() > k_texture_entry_budget)
    {
        BT_ERRORF(
            "Texture entries exceeds budget for `maxDescriptorSetSamplers`. You're going to have "
            "to write a texture streaming system for bindless texture samplers. %zu texture "
            "entries exceeds budget of %zu",
            texture_entries.size(),
            k_texture_entry_budget);
        throw std::runtime_error("Too many texture entries.");
    }

    std::vector<VkDescriptorImageInfo> desc_img_infos;
    desc_img_infos.reserve(texture_entries.size());

    for (auto& [name, entry] : texture_entries)
    {
        VkResult err;

        // Create texture sampler.
        VkSamplerCreateInfo sampler_info{
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_LINEAR,
            .minFilter = VK_FILTER_LINEAR,
            .mipmapMode = (entry.texture.levelCount == 1 ? VK_SAMPLER_MIPMAP_MODE_NEAREST
                                                         : VK_SAMPLER_MIPMAP_MODE_LINEAR),
            .anisotropyEnable = VK_TRUE,  // @TODO: put this into a setting!
            .maxAnisotropy = 8.0f,  // 8 is a widely supported value for max anisotropy.  @TODO: put this into a setting!
            .maxLod = static_cast<float_t>(entry.texture.levelCount),
        };

        err = vkCreateSampler(gfx.device, &sampler_info, nullptr, &entry.sampler);
        if (err)
            throw std::runtime_error("Failed to create VK sampler.");

        // Create texture image view.
        VkImageViewCreateInfo image_view_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .image = entry.texture.image,
            .viewType = entry.texture.viewType,
            .format = entry.texture.imageFormat,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = entry.texture.levelCount,
                .baseArrayLayer = 0,
                .layerCount = entry.texture.layerCount,
            },
        };

        err = vkCreateImageView(gfx.device, &image_view_info, nullptr, &entry.image_view);
        if (err)
            throw std::runtime_error("Failed to create VK image view.");

        // Create descriptor.
        VkDescriptorImageInfo desc_img_info{
            .sampler = entry.sampler,
            .imageView = entry.image_view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };

        entry.gpu_idx = desc_img_infos.size();
        desc_img_infos.emplace_back(std::move(desc_img_info));
    }

    // Descriptor layouts.
    using Descriptor_type_info = Graphics::Impl::Descriptor_type_info;

    all_textures_descriptor_layout = build_descriptor_layout(
        {
            { 0,
              Descriptor_type_info{ .descriptor_type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                    .use_variable_descriptor_count_binding_flag = true,
                                    .variable_descriptor_count =
                                        static_cast<uint32_t>(texture_entries.size()) } },
        },
        VK_SHADER_STAGE_FRAGMENT_BIT,
        0);

    // Descriptors.
    all_textures_descriptor_set =
        global_descriptor_allocator.allocate(all_textures_descriptor_layout,
                                             static_cast<uint32_t>(texture_entries.size()));

    VkWriteDescriptorSet imgs_write{ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                     .dstSet = all_textures_descriptor_set,
                                     .dstBinding = 0,
                                     .descriptorCount =
                                         static_cast<uint32_t>(texture_entries.size()),
                                     .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                     .pImageInfo = desc_img_infos.data() };
    vkUpdateDescriptorSets(gfx.device, 1, &imgs_write, 0, nullptr);
}


void Graphics::Impl::poll_input_events()
{
    if (load_settings_flag)
    {
        load_settings_flag = false;
        init_window_props(false);
    }

    glfwPollEvents();  // @NOTE: @THEA: this can crash from discord screen share if the width of the window is negative!!!
}

void Graphics::Impl::whole_window_single_render_view(
    std::vector<Render_view_size>& out_rend_view_sizes)
{
    if (out_rend_view_sizes.size() < 1)
        out_rend_view_sizes.resize(1);

    constexpr bool k_use_retina_dpi{ false };
    if constexpr (k_use_retina_dpi)
    {
        out_rend_view_sizes[0].width = gfx.swapchain_extent.width;
        out_rend_view_sizes[0].height = gfx.swapchain_extent.height;
    }
    else
    {
        glfwGetWindowSize(window, &out_rend_view_sizes[0].width, &out_rend_view_sizes[0].height);
    }
}

void Graphics::Impl::build_imgui_contents(Camera_internal& camera,
                                          float_t delta_time,
                                          std::vector<Render_view_size>& out_rend_view_sizes)
{
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();

    editor_content::Render_view_image_content render_view_image_content{
        .request_debug_atmospheric_scattering_slice_image_copy_next_frame =
            request_debug_atmospheric_scattering_slice_image_copy_next_frame,
    };

    render_view_image_content.content_image_descriptors.reserve(render_views.size());
    for (auto const& rv : render_views)
    {
        render_view_image_content.content_image_descriptors.emplace_back(
            rv.imgui_destination_image_descriptor);
    }

    render_view_image_content.shadow_atlas_image_descriptor = shadow_atlas_texture_descriptor_set;

    render_view_image_content.debug_atmospheric_scattering_lut_image_slice_descriptors =
        debug_atmospheric_scattering_lut_image_slice_descriptors;

    editor_content::build_content(load_cam_orient_settings_flag,
                                  settings,
                                  *s_input_handler,
                                  render_view_image_content,
                                  lock_cursor_fn,
                                  camera,
                                  info_hook_struct,
                                  delta_time,
                                  out_rend_view_sizes);
    if (load_cam_orient_settings_flag)
        load_cam_orient_settings_flag = false;

    // Convert to render instructions.
    ImGui::Render();
}

void Graphics::Impl::build_imgui_contents_perf_monitor()
{
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();

    editor_content::build_content_perf_monitor(info_hook_struct);

    // Convert to render instructions.
    ImGui::Render();
}

bool Graphics::Impl::check_render_view_sizes_changed(
    std::vector<Render_view_size> const& rend_view_sizes) const
{
    if (rend_view_sizes.size() != render_views.size())
        return true;
    
    for (size_t i = 0; i < rend_view_sizes.size(); i++)
    {
        if (rend_view_sizes[i].width != render_views[i].color_image->get_extent().width ||
            rend_view_sizes[i].height != render_views[i].color_image->get_extent().height)
            return true;
    }

    return false;
}

void Graphics::Impl::set_render_view_sizes(std::vector<Render_view_size> const& rend_view_sizes)
{
    Vk_Image::Allocated_image::set_render_view_sizes(rend_view_sizes);  // propagate

    bool is_gpu_idle{ false };  // Wait until GPU idle if any mutation.
    auto ensure_gpu_idle_fn = [this, &is_gpu_idle]() {
        if (!is_gpu_idle)
        {
            wait_until_gpu_idle();
            is_gpu_idle = true;
        }
    };

    if (render_view_imgui_image_sampler == VK_NULL_HANDLE)
    {   // Create image sampler for render views.
        VkSamplerCreateInfo sampler_info{
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_NEAREST,
            .minFilter = VK_FILTER_NEAREST,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .anisotropyEnable = VK_FALSE,
            .maxAnisotropy = 1.0f,
            .minLod = -1000,
            .maxLod = 1000,
        };
        VkResult err =
            vkCreateSampler(gfx.device, &sampler_info, nullptr, &render_view_imgui_image_sampler);
        if (err)
            throw std::runtime_error("Couldn't create the stupid little sampler. Wtf.");
    }

    size_t prev_render_views_size{ render_views.size() };

    auto& current_frame{ get_current_frame() };
    size_t prev_env_data_buffers_size{ current_frame.environment_data_buffers.size() };

    // Destroy render views if shrinking its list's size.
    for (size_t i = rend_view_sizes.size(); i < prev_render_views_size; i++)
    {
        ensure_gpu_idle_fn();

        Vk_Image::Allocated_image::teardown_render_view_size_based_images(i);

        ImGui_ImplVulkan_RemoveTexture(render_views[i].imgui_destination_image_descriptor);
    }

    // Disable buffer deletion check (since moving from the container resizing).
    for (auto& b : current_frame.environment_data_buffers)
        b.set_created_check(false);

    // Destroy environment data buffers if shrinking its list's size.
    for (size_t i = rend_view_sizes.size(); i < prev_env_data_buffers_size; i++)
    {
        ensure_gpu_idle_fn();
        current_frame.environment_data_buffers[i].destroy();
        current_frame.environment_data_buffers[i].set_created_check(true);  // Enable bc deleting.
    }

    // Resize.
    render_views.resize(rend_view_sizes.size());
    current_frame.environment_data_buffers.resize(rend_view_sizes.size());

    // Re-enable buffer deletion check.
    for (auto& b : current_frame.environment_data_buffers)
        b.set_created_check(false);

    // Create new/changed render views.
    for (size_t i = 0; i < render_views.size(); i++)
    {
        auto& render_view{ render_views[i] };
        auto const& rend_view_size{ rend_view_sizes[i] };

        if (rend_view_size.width <= 0 || rend_view_size.height <= 0)
            throw std::runtime_error("Invalid render view size.");  // Huh?

        if (i < prev_render_views_size)
        {
            if (rend_view_size.width == render_view.color_image->get_extent().width &&
                rend_view_size.height == render_view.color_image->get_extent().height)
                continue;  // Skip this image since nothing has changed.

            // Destroy image since this has changed.
            ensure_gpu_idle_fn();

            Vk_Image::Allocated_image::update_render_view_size_based_images(i);

            ImGui_ImplVulkan_RemoveTexture(render_view.imgui_destination_image_descriptor);

            render_view.imgui_destination_image_descriptor =
                ImGui_ImplVulkan_AddTexture(render_view_imgui_image_sampler,
                                            render_view.destination_image->get_image_view(),
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }

        // Initialize render view images.
        if (render_view.render_view_idx == -1)
        {
            render_view.render_view_idx = i;

            Vk_Image::Allocated_image::Image_extent_2d const full_res_extent{
                .width = 1,
                .height = 1,
                .rel_to_size_of_rend_view_idx = render_view.render_view_idx
            };

            render_view.color_image = Vk_Image::Allocated_image::create_image_2d(
                VK_FORMAT_R16G16B16A16_SFLOAT,
                full_res_extent,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    VK_IMAGE_USAGE_STORAGE_BIT |
                    VK_IMAGE_USAGE_SAMPLED_BIT |  // For ImGui render view sampling.
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);

            render_view.depth_image =
                Vk_Image::Allocated_image::create_image_depth_buffer(full_res_extent);

            render_view.destination_image = Vk_Image::Allocated_image::create_image_2d(
                gfx.swapchain_image_format,
                full_res_extent,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                    VK_IMAGE_USAGE_SAMPLED_BIT  // For ImGui render view sampling.
            );

            render_view.imgui_destination_image_descriptor =
                ImGui_ImplVulkan_AddTexture(render_view_imgui_image_sampler,
                                            render_view.destination_image->get_image_view(),
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            BT::date_deadline(2027, 2, 28);  // @TODO: refactor to think about how to update descriptors like this!!

            if (i == 0)
            {
                Vk_Image::Allocated_image::Image_extent_2d const half_res_extent{
                    .width = 0.5,
                    .height = 0.5,
                    .rel_to_size_of_rend_view_idx = render_view.render_view_idx
                };

                // Create clouds image.
                clouds_image = Vk_Image::Allocated_image::create_image_2d(
                    VK_FORMAT_R16G16B16A16_SFLOAT,
                    half_res_extent,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);

                // Create volumetric fog ping pong images.
                Vk_Image::Allocated_image::Image_extent_3d const twelfth_res_extent{
                    .width = (1.0 / 12.0),  // 1920x1080 becomes 160x90x64
                    .height = (1.0 / 12.0),
                    .depth = 64,
                    .rel_to_size_of_rend_view_idx = render_view.render_view_idx
                };

                volumetric_fog_per_depth_slice_image = Vk_Image::Allocated_image::create_image_3d(
                    VK_FORMAT_R16G16B16A16_SFLOAT,
                    twelfth_res_extent,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);

                volumetric_fog_propagated_image = Vk_Image::Allocated_image::create_image_3d(
                    VK_FORMAT_R16G16B16A16_SFLOAT,
                    twelfth_res_extent,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);

                // Create UI image.
                ui_image = Vk_Image::Allocated_image::create_image_2d(
                    VK_FORMAT_R8G8B8A8_UNORM,
                    full_res_extent,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
            }
        }
    }
    if (render_views.empty())
        throw std::runtime_error("Render-view list must not be empty.");

    // Create new environment data buffers.
    for (size_t i = 0; i < current_frame.environment_data_buffers.size(); i++)
    {
        auto& env_data_buffer{ current_frame.environment_data_buffers[i] };

        if (i < prev_env_data_buffers_size)
            continue;  // Skip this buffer since nothing has changed.

        // Environment data buffers.
        env_data_buffer.create(gfx.device,
                               gfx.allocator,
                               sizeof(gpu_type::Environment_data),
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                               VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                   VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                                   VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
    if (current_frame.environment_data_buffers.empty())
        throw std::runtime_error("Environment data buffer list must not be empty.");
}

void Graphics::Impl::set_render_view_camera(size_t render_view_idx,
                                            mat4 const camera_projection,
                                            mat4 const camera_view,
                                            vec3 const camera_position)
{
    auto& env_data{ *static_cast<gpu_type::Environment_data*>(
        get_current_frame().environment_data_buffers[render_view_idx].get_p_mapped_data()) };

    glm_mat4_copy(const_cast<vec4*>(camera_projection), env_data.projection);
    glm_mat4_copy(const_cast<vec4*>(camera_view), env_data.view);
    glm_vec3_copy(const_cast<float_t*>(camera_position), env_data.camera_position);
}

void Graphics::Impl::set_directional_light(vec3 const direction,
                                           vec3 const color,
                                           float_t intensity,
                                           mat4 const main_cam_inv_proj_view,
                                           vec2 const main_cam_znear_zfar,
                                           vec4 const directional_shadow_splits,
                                           vec4 const directional_shadow_split_band_widths)
{
    auto& light_data{ *static_cast<gpu_type::Lighting_data*>(
        get_current_frame().lighting_data_buffer.get_p_mapped_data()) };

    glm_vec3_copy(const_cast<float_t*>(direction), light_data.directional_light.direction_xyz_intensity_w);
    light_data.directional_light.direction_xyz_intensity_w[3] = intensity;
    glm_vec3_copy(const_cast<float_t*>(color), light_data.directional_light.color);

    // @TODO: figure out this part!!!!

    // Calc CSM shadow matrices.
    vec4 frustum_corners[8];
    glm_frustum_corners(const_cast<vec4*>(main_cam_inv_proj_view), frustum_corners);

    static auto const k_debug_draw_frustum = [](vec4 frustum_corners[8], vec4 color){
        for (size_t i = 0; i < 4; i++)
        {
            {
                debug::Debug_line line;
                glm_vec3_copy(frustum_corners[i], line.pos1);
                glm_vec3_copy(frustum_corners[(i + 1) % 4], line.pos2);
                glm_vec4_copy(color, line.color1);
                glm_vec4_copy(line.color1, line.color2);

                debug::emplace_debug_line(std::move(line), 0);
            }

            {
                debug::Debug_line line;
                glm_vec3_copy(frustum_corners[i + 4], line.pos1);
                glm_vec3_copy(frustum_corners[((i + 1) % 4) + 4], line.pos2);
                glm_vec4_copy(color, line.color1);
                glm_vec4_copy(line.color1, line.color2);

                debug::emplace_debug_line(std::move(line), 0);
            }

            {
                debug::Debug_line line;
                glm_vec3_copy(frustum_corners[i], line.pos1);
                glm_vec3_copy(frustum_corners[i + 4], line.pos2);
                glm_vec4_copy(color, line.color1);
                glm_vec4_copy(line.color1, line.color2);

                debug::emplace_debug_line(std::move(line), 0);
            }
        }
    };

    // Calc base light view matrix.
    vec3 neg_direction;
    glm_vec3_negate_to(const_cast<float_t*>(direction), neg_direction);

    vec3 up{ 0.0f, 1.0f, 0.0f };
    if (std::abs(neg_direction[0]) < 1e-6f &&
        std::abs(neg_direction[1]) > 0.5f &&
        std::abs(neg_direction[2]) < 1e-6f)
    {
        glm_vec3_copy(vec3{ 0.0f, 0.0f, 1.0f }, up);
    }

    mat4 light_view;
    glm_lookat(const_cast<float_t*>(neg_direction), vec3{0, 0, 0}, up, light_view);

    // Calc split frustums and light projection matrices.
    for (size_t i = 0; i < 4; i++)
    {
        // Split the frustum.
        vec2 split_near_far{ i == 0 ? 0
                                    : (directional_shadow_splits[i - 1] -
                                       directional_shadow_split_band_widths[i - 1] -  // padding for split bands
                                       main_cam_znear_zfar[0]) /
                                          (main_cam_znear_zfar[1] - main_cam_znear_zfar[0]),
                             (directional_shadow_splits[i] - main_cam_znear_zfar[0]) /
                                 (main_cam_znear_zfar[1] - main_cam_znear_zfar[0]) };

        vec4 split_frustum_corners[8];
        for (size_t j = 0; j < 4; j++)
        {
            // @NOTE: near and far switched bc of reverse depth projview matrix for extracting
            //        frustums.
            glm_vec4_lerp(frustum_corners[j + 4],
                          frustum_corners[j],
                          split_near_far[0],
                          split_frustum_corners[j]);
            glm_vec4_lerp(frustum_corners[j + 4],
                          frustum_corners[j],
                          split_near_far[1],
                          split_frustum_corners[j + 4]);
        }

        k_debug_draw_frustum(split_frustum_corners, vec4{ 1, 0, 0, 1 });

        // Transform frustum corners to light view space and create AABB.
        vec3 aabb_min_max[2]{ { std::numeric_limits<float_t>::max(),
                                std::numeric_limits<float_t>::max(),
                                std::numeric_limits<float_t>::max() },
                              { std::numeric_limits<float_t>::lowest(),
                                std::numeric_limits<float_t>::lowest(),
                                std::numeric_limits<float_t>::lowest() } };
        for (size_t j = 0; j < 8; j++)
        {
            vec4 view_space_corner;
            glm_mat4_mulv(light_view, split_frustum_corners[j], view_space_corner);

            glm_vec3_minv(view_space_corner, aabb_min_max[0], aabb_min_max[0]);
            glm_vec3_maxv(view_space_corner, aabb_min_max[1], aabb_min_max[1]);
        }

        // Create light projection matrix.
        mat4 light_projection;
        glm_ortho_aabb(aabb_min_max, light_projection);

        // Calc light projection view matrix.
        mat4 light_proj_view;
        glm_mat4_mul(light_projection, light_view, light_proj_view);

        // @DEBUG: show frustum corners.
        {
            mat4 light_inv_proj_view;
            glm_mat4_inv(light_proj_view, light_inv_proj_view);

            vec4 light_aabb_corners[8];
            glm_frustum_corners(light_inv_proj_view, light_aabb_corners);

            k_debug_draw_frustum(light_aabb_corners, vec4{ 0, 0, 1, 1 });
        }

        // Write to shadow map entries.
        glm_mat4_copy(light_projection, shadow_atlas_entries[i].light_projection);
        glm_mat4_copy(light_view, shadow_atlas_entries[i].light_view);

        // Write to GPU.
        glm_mat4_copy(shadow_atlas_entries[i].light_projection,
                      light_data.directional_shadows[i].light_projection);
        glm_mat4_copy(shadow_atlas_entries[i].light_view,
                      light_data.directional_shadows[i].light_view);
    }

    // @THEA: set this here or somewhere else??
    // @THOUGHT: the shadow splits and the split band widths do need to be here.
    glm_vec4_copy(const_cast<float_t*>(directional_shadow_splits),
                  light_data.directional_shadow_splits);

    glm_vec4_copy(const_cast<float_t*>(directional_shadow_split_band_widths),
                  light_data.directional_shadow_split_band_widths);
}

void Graphics::Impl::get_directional_light_direction(vec3 out_direction) const
{
    auto const& light_data{ *static_cast<gpu_type::Lighting_data*>(
        const_cast<Impl*>(this)->get_current_frame().lighting_data_buffer.get_p_mapped_data()) };

    glm_vec3_copy(const_cast<float_t*>(light_data.directional_light.direction_xyz_intensity_w),
                  out_direction);
}

void Graphics::Impl::clear_point_light_list()
{
    auto& light_data{ *static_cast<gpu_type::Lighting_data*>(
        get_current_frame().lighting_data_buffer.get_p_mapped_data()) };

    light_data.num_point_lights = 0;
}

void Graphics::Impl::add_point_light(vec3 const origin, vec3 const color, float_t intensity)
{
    // @TODO: add light clustering.
    BT::date_deadline(2027, 1, 30);

    auto& light_data{ *static_cast<gpu_type::Lighting_data*>(
        get_current_frame().lighting_data_buffer.get_p_mapped_data()) };

    auto& point_light{ light_data.point_lights[light_data.num_point_lights] };

    glm_vec3_copy(const_cast<float_t*>(origin), point_light.position_xyz_intensity_w);
    point_light.position_xyz_intensity_w[3] = intensity;
    glm_vec3_copy(const_cast<float_t*>(color), point_light.color);

    light_data.num_point_lights++;
}

void Graphics::Impl::set_render_object_per_instance_data(
    Material_organizer const& material_organizer,
    std::vector<Render_object> const& rend_obj_list,
    std::vector<Render_object_model_mesh_reference> const& model_mesh_ref_list,
    size_t mod_mesh_ref_list_length)
{
    ZoneScoped;

    // Write transform data.
    size_t num_transforms{ std::min(rend_obj_list.size(), static_cast<size_t>(65535)) };  // @HARDCODE: comes from shader.
    auto model_transform_ptr =
        static_cast<char*>(get_current_frame().model_transform_set_buffer.get_p_mapped_data());

    for (size_t i = 0; i < num_transforms; i++)
    {
        auto const& rend_obj{ rend_obj_list[i] };
        if (rend_obj.sub_mesh_idx != (uint16_t)-1 && rend_obj.sub_mesh_zero_origin_position)
        {
            // Hey so, it turns out that sub-mesh origin position zeroing doesn't work due to
            // limitations to the gltf importer (wonkiness) and the wavefront obj file format (no
            // origins preserved in file format). So this is essentially @DEPRECATED
            //   -Thea 2026/08/04
            assert(false);

            // @TODO: @CHECK: is this branch more expensive or doing the extra mat4 multiplication?
            //                  -Thea 2026/08/04
            vec3 inv_orig_pos;
            glm_vec3_negate_to(const_cast<float_t*>(rend_obj.sub_mesh_origin_position),
                               inv_orig_pos);

            mat4 zero_out_trans;
            glm_translate_make(zero_out_trans, inv_orig_pos);

            glm_mat4_mul(zero_out_trans,
                         const_cast<vec4*>(rend_obj.transform),
                         reinterpret_cast<vec4*>(model_transform_ptr));
        }
        else
        {
            glm_mat4_copy(const_cast<vec4*>(rend_obj.transform),
                          reinterpret_cast<vec4*>(model_transform_ptr));
        }
        model_transform_ptr += sizeof(mat4);  // Increment to next model transform.
    }

    // Write per-instance data.
    size_t num_instances{ std::min(mod_mesh_ref_list_length, static_cast<size_t>(65535)) };  // @HARDCODE: comes from shader.
    auto per_inst_data_ptr = static_cast<gpu_type::Per_instance_data*>(
        get_current_frame().per_instance_data_collection_buffer.get_p_mapped_data());

    for (size_t i = 0; i < num_instances; i++)
    {
        auto const& modmesh_ref{ model_mesh_ref_list[i] };
        auto rend_obj_idx{ modmesh_ref.render_obj_idx };
        auto mat_pal_idx{ rend_obj_list[rend_obj_idx].material_palette_idx };

        auto material_param_set_idx{ material_organizer.get_material_palette(mat_pal_idx)
                                         .at(modmesh_ref.model_mesh_idx)
                                         .material_param_set_idx };

        per_inst_data_ptr->model_transform_set_idx = rend_obj_idx;
        per_inst_data_ptr->material_param_set_idx = material_param_set_idx;

        per_inst_data_ptr++;  // Increment to next instance.
    }
}

bool Graphics::Impl::is_requesting_debug_atmospheric_scattering_slice_image_copy_next_frame() const
{
    return request_debug_atmospheric_scattering_slice_image_copy_next_frame;
}

bool Graphics::Impl::start_next_frame()
{   // Wait until GPU has finished rendering last frame (of current frame index).
    auto& current_frame{ get_current_frame() };

    constexpr uint64_t k_10sec_as_ns{ 10'000'000'000 };

    VkResult err;

    // Sync fences before readying command buffers.
    err = vkWaitForFences(gfx.device, 1, &current_frame.render_fence, true, k_10sec_as_ns);
    if (err)
    {
        throw std::runtime_error("wait for render fence timed out.");
    }

    err = vkResetFences(gfx.device, 1, &current_frame.render_fence);
    if (err)
    {
        throw std::runtime_error("reset render fence failed.");
    }

    // Acquire next image and check for swapchain recreation requirements.
    do
    {
        if (rebuild_swapchain_flag)
        {
            rebuild_vulkan_swapchain();
        }

        current_swapchain_image_idx = (uint32_t)-1;  // @DEBUG
        err = vkAcquireNextImageKHR(gfx.device,
                                    gfx.swapchain,
                                    k_10sec_as_ns,
                                    current_frame.acquire_nxt_img_semaphore,
                                    nullptr,
                                    &current_swapchain_image_idx);
        if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR)
        {
            rebuild_vulkan_swapchain();

            destroy_semaphore(current_frame.acquire_nxt_img_semaphore);
            current_frame.acquire_nxt_img_semaphore = create_semaphore();

            if (err == VK_ERROR_OUT_OF_DATE_KHR)
                return false;
        }
        else if (err)
            throw std::runtime_error("Acquire next swapchain image failed.");
    } while (err != VK_SUCCESS);

    // Reset command buffers.
    current_frame.graphics_queue_command_buffer.reset();

    // Retrieve GPU timings from query pool.
    if (current_frame.gpu_profiler.has_results())
    {
        info_hook_struct.report_gpu_perf_results_fn(current_frame.gpu_profiler.get_results());
    }

    // Start profiling GPU frame.
    VkCommandBuffer cmd{ current_frame.graphics_queue_command_buffer.get() };
    current_frame.gpu_profiler.clear_results(cmd);
    current_frame.gpu_profiler.begin_region(cmd, "GPU frame");

    return true;
}

void* Graphics::Impl::get_render_view(size_t rend_view_idx)
{
    return &render_views[rend_view_idx];
}

void Graphics::Impl::begin_profile_region(char const* const region_name)
{
    auto& frame{ get_current_frame() };
    frame.gpu_profiler.begin_region(frame.graphics_queue_command_buffer.get(), region_name);
}

void Graphics::Impl::end_profile_region(char const* const region_name)
{
    auto& frame{ get_current_frame() };
    frame.gpu_profiler.end_region(frame.graphics_queue_command_buffer.get(), region_name);
}

void Graphics::Impl::begin_rendering(Vk_Image::Allocated_image& color_image,
                                     vec4 clear_color,
                                     Vk_Image::Allocated_image* optional_depth_image)
{
    VkCommandBuffer cmd{ get_current_frame().graphics_queue_command_buffer.get() };

    // Ready images.
    std::vector<std::pair<Vk_Image::Image*, VkImageLayout>> transitions{
        { &color_image.get_image(), VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL },
    };
    if (optional_depth_image)
    {
        transitions.emplace_back(&optional_depth_image->get_image(),
                                 VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL);
    }

    Vk_Image::Image::transition_to(cmd, std::move(transitions));

    // Begin rendering.
    VkClearValue color_clear_value{
        .color{ .float32{ clear_color[0], clear_color[1], clear_color[2], clear_color[3] } },
    };
    VkRenderingAttachmentInfo color_attachment =
        Vk_Structs::txp_vk_attachment_info(color_image.get_image_view(),
                                           &color_clear_value,
                                           VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL);

    VkRenderingAttachmentInfo depth_attachment;
    if (optional_depth_image)
    {
        VkClearValue depth_clear_value{
            .depthStencil{ .depth = 0.0f, .stencil = 0 },  // Reverse depth.
        };
        depth_attachment =
            Vk_Structs::txp_vk_attachment_info(optional_depth_image->get_image_view(),
                                               &depth_clear_value,
                                               VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL);
    }

    VkRenderingInfo render_info =
        Vk_Structs::txp_vk_render_info(VkExtent2D{ .width = color_image.get_extent().width,
                                                   .height = color_image.get_extent().height },
                                       &color_attachment,
                                       optional_depth_image ? &depth_attachment : nullptr);
    vkCmdBeginRendering(cmd, &render_info);
}

void Graphics::Impl::end_rendering()
{
    vkCmdEndRendering(get_current_frame().graphics_queue_command_buffer.get());
}

void Graphics::Impl::blit_image(Vk_Image::Image& from_image,
                                VkExtent3D from_extent,
                                Vk_Image::Image& to_image,
                                VkExtent3D to_extent,
                                bool const use_linear_filter)
{
    auto cmd{ get_current_frame().graphics_queue_command_buffer.get() };

    Vk_Image::Image::transition_to(cmd,
                                   { { &from_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
                                     { &to_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL } });

    // Blit image.
    VkImageBlit2 blit_region{
        .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
        .pNext = nullptr,
        .srcSubresource{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
        .srcOffsets{
            VkOffset3D{
                .x = 0,
                .y = 0,
                .z = 0,
            },
            VkOffset3D{
                .x = static_cast<int32_t>(from_extent.width),
                .y = static_cast<int32_t>(from_extent.height),
                .z = static_cast<int32_t>(from_extent.depth),
            }
        },
        .dstSubresource{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
        .dstOffsets{
            VkOffset3D{
                .x = 0,
                .y = 0,
                .z = 0,
            },
            VkOffset3D{
                .x = static_cast<int32_t>(to_extent.width),
                .y = static_cast<int32_t>(to_extent.height),
                .z = static_cast<int32_t>(to_extent.depth),
            }
        },
    };

    VkBlitImageInfo2 blit_info{
        .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
        .pNext = nullptr,
        .srcImage = from_image.get(),
        .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .dstImage = to_image.get(),
        .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .regionCount = 1,
        .pRegions = &blit_region,
        .filter = (use_linear_filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST),
    };

    vkCmdBlitImage2(cmd, &blit_info);
}

void Graphics::Impl::copy_image(Vk_Image::Image& from_image,
                                VkExtent3D extent,
                                Vk_Image::Image& to_image)
{
    auto cmd{ get_current_frame().graphics_queue_command_buffer.get() };

    Vk_Image::Image::transition_to(cmd,
                                   { { &from_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
                                     { &to_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL } });

    // Copy image.
    VkImageCopy copy_region{
        .srcSubresource{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
        .srcOffset{ 0, 0, 0 },
        .dstSubresource{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = extent.depth,
        },
        .dstOffset{ 0, 0, 0 },
        .extent = extent,
    };

    vkCmdCopyImage(cmd,
                   from_image.get(),
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   to_image.get(),
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1,
                   &copy_region);
}

void Graphics::Impl::render_imgui()
{
    auto& gqcb{ get_current_frame().graphics_queue_command_buffer };
    auto cmd{ gqcb.get() };

    TracyVkZone(gqcb.get_tracy(), cmd, "Draw ImGui");

    Vk_Image::Image::transition_to(
        cmd,
        { { &get_current_swapchain_image(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL } });

    // Render imgui contents to image.
    VkRenderingAttachmentInfo color_attachment =
        Vk_Structs::txp_vk_attachment_info(get_current_swapchain_image_view(),
                                           nullptr,
                                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingInfo render_info =
        Vk_Structs::txp_vk_render_info(gfx.swapchain_extent, &color_attachment, nullptr);

    vkCmdBeginRendering(cmd, &render_info);

    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);

    vkCmdEndRendering(cmd);

    // Update and render additional platform windows.
    static auto const& io{ ImGui::GetIO() };
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
    {
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
    }
}

void Graphics::Impl::present_frame_to_screen()
{
    auto& current_frame{ get_current_frame() };
    auto cmd{ current_frame.graphics_queue_command_buffer.get() };

    // Change image to present layout.
    Vk_Image::Image::transition_to(
        cmd,
        { { &get_current_swapchain_image(), VK_IMAGE_LAYOUT_PRESENT_SRC_KHR } });

    // End profiling GPU frame.
    current_frame.gpu_profiler.end_region(cmd, "GPU frame");

    // End recording command buffers.
    TracyVkCollect(current_frame.graphics_queue_command_buffer.get_tracy(), cmd);
    current_frame.graphics_queue_command_buffer.finish();

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Submit command buffer to queue.
    VkResult err;

    VkSemaphore swapchain_submit_semaphore{ get_current_swapchain_submit_semaphore() };

    VkCommandBufferSubmitInfo cmd_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .pNext = nullptr,
        .commandBuffer = cmd,
        .deviceMask = 0,
    };

    VkSemaphoreSubmitInfo wait_info = Vk_Structs::txp_vk_semaphore_submit_info(
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT_KHR,
        current_frame.acquire_nxt_img_semaphore);
    VkSemaphoreSubmitInfo signal_info =
        Vk_Structs::txp_vk_semaphore_submit_info(VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
                                                 swapchain_submit_semaphore);

    VkSubmitInfo2 submit = Vk_Structs::txp_vk_submit_info(&cmd_info, &signal_info, &wait_info);

    err = vkQueueSubmit2(gfx.graphics_queue, 1, &submit, current_frame.render_fence);
    if (err)
    {
        throw std::runtime_error("Queue submit failed.");
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Present image to screen.
    VkPresentInfoKHR present_info{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .pNext = nullptr,

        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &swapchain_submit_semaphore,

        .swapchainCount = 1,
        .pSwapchains = &gfx.swapchain,
        .pImageIndices = &current_swapchain_image_idx,
    };

    err = vkQueuePresentKHR(gfx.graphics_queue, &present_info);
    if (err == VK_SUBOPTIMAL_KHR || err == VK_ERROR_OUT_OF_DATE_KHR)
    {
        rebuild_swapchain_flag = true;
    }
    else if (err)
    {
        throw std::runtime_error("Queue present KHR failed.");
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////

    current_frame_idx++;  // Increment frame counter for new frame.
}

void TXP::Graphics::Impl::wait_until_gpu_idle()
{
    VkResult err = vkDeviceWaitIdle(gfx.device);
    if (err)
    {
        throw std::runtime_error("Device wait idle failed.");
    }
}

}  // namespace TXP

#endif // TXP_GFX_BACKEND_VULKAN
