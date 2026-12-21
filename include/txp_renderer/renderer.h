#pragma once

#include "btglm.h"
#include "entt/entity/fwd.hpp"
#include "txp_renderer/camera/camera.h"
#include "txp_renderer/types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>


namespace TXP
{

class UI_state;  // Forward decl.
class Skeletal_animator;  // Forward decl.

/// Settings for renderer.
struct Renderer_settings
{
    int32_t monitor_idx{ 0 };

    int32_t windowed_width{ 640 };
    int32_t windowed_height{ 360 };

    bool is_vsync_on{ true };
    // @TODO: add frame cap. @HERE

    bool is_resizable{ true };
    bool has_border{ true };
    bool is_fullscreen{ false };

    bool show_performance_monitor{ true };

    std::vector<std::string> open_scene_view_ids{ "0" };

    /// Camera orientations.
    struct Camera_orientation
    {
        rvec3s position;
        vec3s facing_dir;
    };

    Camera_orientation main_viewport_cam_orient;
    std::vector<Camera_orientation> open_scene_view_cam_orients;
};

/// Engine that handles render processes and presenting.
/// @warning this must run on the main thread due to windowing limitations.
/// @note "Asset loading" must be run prior to the `.run()` function.
/// @note "Render object lifetime" and "Animator controls" functions are thread-safe.
class Renderer
{
public:
    Renderer(entt::registry& ecs_registry,
             UI_state& ui_state,
             bool const is_editor_mode,
             std::string const& title,
             std::string const& texture_asset_dir,
             std::string const& shader_asset_dir,
             std::string const& font_asset_dir,
             std::string const& model_asset_dir,
             std::string const& ui_asset_dir,
             std::string const& afa_asset_dir,
             std::string const& animator_asset_dir,
             std::function<void(bool)>&& set_play_flag_fn,
             std::function<bool()>&& get_play_flag_fn,
             std::function<void(bool)>&& set_dev_anim_editor_view_fn);  // @TODO: this should have a struct input instead of all these input params.

    ~Renderer();

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Settings.

    /// Sets settings and triggers renderer consumption of new settings.
    void send_new_settings(Renderer_settings const& settings);

    /// Gets read-only snapshot of current settings.
    Renderer_settings get_current_settings() const;

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Render loop.

    /// Compiles assets and builds renderer.
    /// @NOTE: must be run prior to the other render loop functions.
    void build();

    /// Signals for renderer to shut down.
    void shutdown_loop();

    /// Check for whether request to shut down has been signaled.
    bool is_requesting_shutdown() const;

    /// Updates input state.
    void poll_input_events();

    /// Renders one singular frame then returns.
    void render_one_frame(float_t delta_time, UI_state* ui_state);

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Asset loading.

    /// Adds texture to renderer.
    /// @note only ".ktx2" file extension is supported.
    void add_texture(std::string const& texture_name,
                     std::string const& file_ext);

    /// Adds geometry material to renderer.
    void add_material(std::string const& material_name,
                      std::string const& shader_name,
                      std::unordered_map<std::string, std::string> const& shader_params);

    /// Adds set of geometry material to renderer index.
    void add_material_palette(std::string const& mat_set_name,
                              std::vector<std::string>&& materials);

    /// Adds model to renderer.
    void add_model(std::string const& model_name,
                   std::string const& file_ext,
                   bool load_animator_template,
                   bool load_anim_frame_action);

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Animator controls.

    /// Advances global AFA simulation timer (should be called before updating AFAs).
    static void advance_afa_sim_timer(float_t delta_time);

    /// Tries to get a skeletal animator from the ECS entity ID.
    std::optional<Skeletal_animator> try_get_skeletal_animator(entt::entity ecs_entity);

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Model information.

    /// Model with only essential data.
    struct Basic_model
    {
        struct Basic_vertex
        {
            vec3 position;
        };
        std::vector<Basic_vertex> vertices;
        std::vector<uint32_t> indices;
    };

    /// Gets model's basic data.
    Basic_model get_model_basic_data(std::string const& model_name) const;

    /// Gets camera struct.
    Camera& get_main_camera();

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Debug special functions.

    /// Set the callback function for imgui build contents.
    void set_imgui_build_contents_callback(std::function<void()>&& callback);

    /// Enables or disables ImGuizmo.
    void set_imguizmo_enabled(bool flag);

    /// Adds transform to manipulate with ImGuizmo next tick (note: if exec within the imgui
    /// callback, it will get processed the same tick).
    void add_to_imguizmo_manipulate(mat4 transform,
                                    std::function<void(mat4 const)>&& changed_callback);

    /// Can force a disable. (e.g. during level editor)
    void set_allow_deformed_render_models(bool allow);

    /// Reports the performance time for display in the debug stats.
    void report_performance_time(Performance_time_type perf_time_type, float_t delta_time);

private:
    struct Impl;
    std::unique_ptr<Impl> m_pimpl;
};

}  // namespace TXP
