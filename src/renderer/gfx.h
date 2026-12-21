#pragma once

#include "render_object/render_object.h"
#include "renderer/types.h"
#include "txp_renderer/types.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>


namespace TXP
{

struct Renderer_settings;  // Forward decl.
struct Material_organizer;  // Forward decl.
class Camera_internal;  // Forward decl.
class UI_state;  // Forward decl.

namespace gpu_type
{

struct Environment_data
{
    mat4 projection;
    mat4 view;
    vec4 camera_position;
};
static_assert(offsetof(Environment_data, projection) % k_mat4_alignment == 0);
static_assert(offsetof(Environment_data, view) % k_mat4_alignment == 0);
static_assert(offsetof(Environment_data, camera_position) % k_vec4_alignment == 0);

struct Directional_light
{
    vec4 direction_xyz_intensity_w;
    vec4 color;
};
static_assert(offsetof(Directional_light, direction_xyz_intensity_w) % k_vec4_alignment == 0);
static_assert(offsetof(Directional_light, color) % k_vec4_alignment == 0);

struct Directional_light_shadow
{
    mat4 light_projection;
    mat4 light_view;
    vec2 shadow_atlas_uv_min;
    vec2 shadow_atlas_uv_max;
    uint32_t pcf_radius;
    uint32_t pad0[3];
};
static_assert(offsetof(Directional_light_shadow, light_projection) % k_mat4_alignment == 0);
static_assert(offsetof(Directional_light_shadow, light_view) % k_mat4_alignment == 0);
static_assert(sizeof(Directional_light_shadow) % k_mat4_alignment == 0);

struct Point_light
{
    vec4 position_xyz_intensity_w;
    vec4 color;
};
static_assert(offsetof(Point_light, position_xyz_intensity_w) % k_vec4_alignment == 0);
static_assert(offsetof(Point_light, color) % k_vec4_alignment == 0);

struct Lighting_data
{
    Directional_light directional_light;
    Directional_light_shadow directional_shadows[4];
    vec4 directional_shadow_splits;
    vec4 directional_shadow_split_band_widths;
    Point_light point_lights[128];
    uint32_t num_point_lights;
};
static_assert(offsetof(Lighting_data, directional_light) % k_vec4_alignment == 0);
static_assert(offsetof(Lighting_data, directional_shadows[0]) % k_mat4_alignment == 0);
static_assert(offsetof(Lighting_data, directional_shadows[1]) % k_mat4_alignment == 0);
static_assert(offsetof(Lighting_data, directional_shadow_splits) % k_vec4_alignment == 0);
static_assert(offsetof(Lighting_data, directional_shadow_split_band_widths) % k_vec4_alignment == 0);
static_assert(offsetof(Lighting_data, point_lights[0]) % k_vec4_alignment == 0);
static_assert(offsetof(Lighting_data, point_lights[1]) % k_vec4_alignment == 0);

struct Per_instance_data
{
    uint32_t model_transform_set_idx;
    uint32_t material_param_set_idx;
};

struct Per_instance_data_collection
{
    Per_instance_data per_instance_datas[65535];
};

struct Model_transform_set
{
    mat4 transforms[65535];
};
static_assert(offsetof(Model_transform_set, transforms[0]) % k_mat4_alignment == 0);
static_assert(offsetof(Model_transform_set, transforms[1]) % k_mat4_alignment == 0);

/// Sprite params per instance.
struct Sprite_data_set_element
{
    mat4 model_mat;
    vec2 anchor;
    float_t opacity;
    uint32_t texture_idx;
    vec3 color_tint;
    uint32_t is_nine_slice;
    uint32_t is_msdf;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
};
static_assert(offsetof(Sprite_data_set_element, model_mat) % k_mat4_alignment == 0);

constexpr size_t k_num_sprites{ 8192 };

struct Sprite_data_set
{
    Sprite_data_set_element per_instance_sprites[k_num_sprites];
};

}  // namespace gpu_type


/// Information to create texture asset.
struct Texture_asset_create_info
{
    std::string texture_name;
    std::string ktx2_fname;
};

/// Information to create material asset.
struct Material_asset_create_info
{
    std::string material_name;
    std::string shader_name;
    std::unordered_map<std::string, std::string> shader_params;
};

/// Information to create material palette asset.
struct Material_palette_asset_create_info
{
    std::string mat_set_name;
    std::vector<std::string> materials;
};

/// Information to create model asset.
struct Model_asset_create_info
{
    std::string model_name;
    std::string file_ext;
    bool load_animator_template;
    bool load_anim_frame_action;
};


struct GPU_performance_results
{
    struct Result
    {
        char const* region_name;
        float_t start_time_offset;
        float_t duration;
    };
    std::vector<Result> data;
};

/// Set of information useful for graphics.
struct Information_hook_struct
{
    UI_state& ui_state;
    std::function<void(bool)> const& set_play_flag_fn;
    std::function<bool()> const& get_play_flag_fn;
    std::function<void(bool)> const& set_dev_anim_editor_view_fn;
    Performance_time_map_t const& perf_time_map;
    GPU_performance_results const& gpu_perf_results;
    std::function<void(GPU_performance_results)> const& report_gpu_perf_results_fn;
};


/// Renderer backend with implementation depending on the platform using preprocessor macros in the
/// .cpp source file to differentiate the different implementations.
class Graphics
{
public:
    Graphics(std::string const& title,
             Renderer_settings& settings,
             Information_hook_struct info_hook_struct);
    ~Graphics();

    /// Sends a request flag to read the settings reference and update accordingly.
    void request_load_settings();

    /// Loads all registered textures.
    void load_texture_assets(std::string const& texture_asset_dir,
                             std::vector<Texture_asset_create_info>&& texture_assets);
    void load_material_palettes(
        std::vector<Material_asset_create_info>&& material_assets,
        std::vector<Material_palette_asset_create_info>&& material_palette_assets,
        Material_organizer& material_organizer);
    void load_model_assets(std::string const& afa_asset_dir,
                           std::vector<Model_asset_create_info>&& model_assets,
                           Render_model_data_collection& render_model_data_collection,
                           Material_organizer& material_organizer);

    /// Loads in deformed models using a combined model.
    void build_deformed_combined_model(Render_model_data_collection& render_model_data_collection);

    /// Creates joint transforms buffers for new deformed models.
    void create_joint_transforms_buffers(
        Render_model_data_collection& render_model_data_collection);

    /// Polls for input events.
    void poll_input_events();

    /// Lock into the renderer running as a game camera.
    void lock_into_game_cam(Camera_internal& camera);

    /// Gets the whole window as one render view.
    void whole_window_single_render_view(std::vector<Render_view_size>& out_rend_view_sizes);

    /// Builds one imgui frame using a callback and readies the frame for rendering.
    void build_imgui_contents(Camera_internal& camera,
                              float_t delta_time,
                              std::vector<Render_view_size>& out_rend_view_sizes);

    /// Builds one imgui frame for just perf monitor and readies the frame for rendering.
    void build_imgui_contents_perf_monitor();

    /// Checks whether the render view sizes has changed from currently applied ones.
    bool check_render_view_sizes_changed(
        std::vector<Render_view_size> const& rend_view_sizes) const;

    /// Sets render view sizes for hdr draw images.
    void set_render_view_sizes(std::vector<Render_view_size> const& rend_view_sizes);

    /// Sets GPU camera properties for a render view.
    void set_render_view_camera(size_t render_view_idx,
                                mat4 const camera_projection,
                                mat4 const camera_view,
                                vec3 const camera_position);

    /// Sets GPU directional light properties.
    void set_directional_light(vec3 const direction,
                               vec3 const color,
                               float_t intensity,
                               mat4 const main_cam_inv_proj_view,
                               vec2 const main_cam_znear_zfar,
                               vec4 const directional_shadow_splits,
                               vec4 const directional_shadow_split_band_widths);

    /// Clears the GPU point light list.
    void clear_point_light_list();

    /// Adds a GPU point light.
    void add_point_light(vec3 const origin, vec3 const color, float_t intensity);

    /// Gets render view data for a render view.
    void* get_render_view(size_t rend_view_idx);

    /// Starts profile region.
    /// @note: `region_name` must be a static string.
    void begin_profile_region(char const* const region_name);

    /// Ends profile region.
    /// @note: `region_name` must be a static string.
    void end_profile_region(char const* const region_name);

    /// Begins rendering shadow pass.
    void begin_rendering_shadows();

    /// Ends rendering the shadow pass.
    void end_rendering_shadows();

    /// Begins rendering while clearing the render view images.
    void begin_rendering_render_view(size_t rend_view_idx);

    /// Ends rendering a render view.
    void end_rendering_render_view(size_t rend_view_idx);

    /// Begins rendering UI while clearing the UI.
    void begin_rendering_ui();

    /// Ends rendering UI.
    void end_rendering_ui();

    /// Sets GPU per-instance data from list of render objects.
    void set_render_object_per_instance_data(
        Material_organizer const& material_organizer,
        std::vector<Render_object> const& rend_obj_list,
        std::vector<Render_object_model_mesh_reference> const& model_mesh_ref_list,
        size_t mod_mesh_ref_list_length);

    /// Checks for copy flag.
    bool is_requesting_debug_atmospheric_scattering_slice_image_copy_next_frame() const;

    /// Performs a copy.
    void copy_atmospheric_scattering_lut_to_debug_slice_image();


    /// .
    void compute_light_culling();

    /// .
    void compute_shadow_culling();

    /// .
    void compute_opaque_geometry_culling();

    /// .
    void compute_transparent_geometry_culling();

    /// .
    void render_shadows();

    /// .
    void render_clouds();

    /// .
    void render_volumetric_light();

    /// .
    void render_particles();

    /// .
    void render_transparent_geometry();

    /// Copies the postprocessed image to the acquired swapchain image.
    void copy_main_image_to_swapchain();

    /// Renders collected immediate-mode GUI commands to LDR present surface.
    void render_imgui();

    /// Waits until GPU can use next frame resources, then starts a new frame.
    bool start_next_frame();

    /// Presents rendered frame to screen.
    void present_frame_to_screen();

    /// Waits until GPU device is idle.
    void wait_until_gpu_idle();

    /// Implementation struct.
    struct Impl;

    /// Gets the implementation.
    Impl* get_impl();

private:
    std::unique_ptr<Impl> m_pimpl;
};

}  // namespace TXP
