#include "editor_content.h"

#if TXP_GFX_BACKEND_VULKAN
#include "backends/imgui_impl_vulkan.h"
#endif // TXP_GFX_BACKEND_VULKAN

#include "animation_frame_action/editor_state.h"
#include "btglm.h"
#include "btlogger.h"
#include "btuuid.h"
#include "camera/camera_internal.h"
#include "debug/debug_printable_info_internal.h"
#include "editor_content/anim_frame_action_editor_content.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "ImGuizmo.h"
#include "misc/cpp/imgui_stdlib.h"
#include "renderer/gfx.h"
#include "renderer/types.h"
#include "txp_renderer/input_handler/input_handler.h"
#include "txp_renderer/input_handler/input_key_codes.h"
#include "txp_renderer/renderer.h"
#include "txp_renderer/types.h"
#include "ui_editor_content.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>


namespace TXP
{
namespace
{

enum Editor_mode
{
    EDITOR_MODE_LEVEL,
    EDITOR_MODE_ANIM_FRAME_ACTION,
    EDITOR_MODE_UI_EDITOR,
};
Editor_mode s_editor_mode{ EDITOR_MODE_LEVEL };


float_t s_show_pulldown_drawer_amount{ 0 };
ImVec2 s_main_area_work_pos;
ImVec2 s_main_area_work_size;


bool s_show_demo_window{ false };
bool s_show_rend_grph_res_window{ false };


/// .
void imgui_main_menu_bar(TXP::Renderer_settings& settings,
                         Information_hook_struct const& info_hook_struct,
                         bool& in_out_disable_mode_switch_flag,
                         bool& in_out_focus_main_viewport)
{
    if (ImGui::BeginMainMenuBar())
    {
        if (ImGui::BeginMenu("Simulation"))
        {
            ImGui::BeginDisabled(s_editor_mode != EDITOR_MODE_LEVEL);

            if (ImGui::MenuItem("Simulation playing", nullptr, in_out_disable_mode_switch_flag))
            {
                in_out_disable_mode_switch_flag = !in_out_disable_mode_switch_flag;
                info_hook_struct.set_play_flag_fn(in_out_disable_mode_switch_flag);

                // Focus onto main viewport when starting simulation.
                if (in_out_disable_mode_switch_flag)
                    in_out_focus_main_viewport = true;
            }

            ImGui::EndDisabled();

            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Editor Mode"))
        {
            auto prev_mode{ s_editor_mode };

            ImGui::BeginDisabled(in_out_disable_mode_switch_flag);

            if (ImGui::MenuItem("Level Editor", "", s_editor_mode == EDITOR_MODE_LEVEL))
            {
                s_editor_mode = EDITOR_MODE_LEVEL;
            }
            if (ImGui::MenuItem("Anim Frame Action Editor",
                                "",
                                s_editor_mode == EDITOR_MODE_ANIM_FRAME_ACTION))
            {
                s_editor_mode = EDITOR_MODE_ANIM_FRAME_ACTION;
                info_hook_struct.set_dev_anim_editor_view_fn(true);
            }
            if (ImGui::MenuItem("UI Editor", "", s_editor_mode == EDITOR_MODE_UI_EDITOR))
            {
                s_editor_mode = EDITOR_MODE_UI_EDITOR;
                editor_content::ui_editor::open_editor(info_hook_struct.ui_state);
            }

            if (s_editor_mode != prev_mode)
            {
                switch (prev_mode)
                {
                case EDITOR_MODE_LEVEL:
                    break;

                case EDITOR_MODE_ANIM_FRAME_ACTION:
                    info_hook_struct.set_dev_anim_editor_view_fn(false);
                    anim_frame_action::reset_editor_state();
                    break;
                
                case EDITOR_MODE_UI_EDITOR:
                    editor_content::ui_editor::close_editor();
                    break;
                }
            }

            ImGui::EndDisabled();

            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Window"))
        {
            if (ImGui::BeginMenu("Add Window"))
            {
                if (ImGui::MenuItem("Scene Editor"))
                {  // Adds an editor window.
                    size_t new_id{ 0 };

                    bool is_id_unique{ false };
                    while (!is_id_unique)
                    {
                        auto new_id_as_str{ std::to_string(new_id) };
                        bool found{ false };
                        for (auto const& id : settings.open_scene_view_ids)
                            if (id == new_id_as_str)
                            {
                                found = true;
                                break;
                            }

                        if (!found)
                            is_id_unique = true;
                        else
                            new_id++;
                    }

                    settings.open_scene_view_ids.emplace_back(std::to_string(new_id));
                }
                ImGui::EndMenu();
            }

            if (ImGui::MenuItem("Show Render graph resources window",
                                nullptr,
                                s_show_rend_grph_res_window))
            {
                s_show_rend_grph_res_window = !s_show_rend_grph_res_window;
            }

            if (ImGui::MenuItem("Show ImGui demo window", "Ctrl+Alt+Shift+D", s_show_demo_window))
            {
                s_show_demo_window = !s_show_demo_window;
            }

            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Help"))
        {
            (void)ImGui::MenuItem("About");

            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
}


std::function<void()> s_imgui_build_contents_callback_fn{ nullptr };

struct Manipulate_transform
{
    mat4 transform;
    std::function<void(mat4 const)> manipulated_callback;
};
static_assert(offsetof(Manipulate_transform, transform) % k_mat4_alignment == 0);
std::vector<Manipulate_transform> s_manipulate_transform_list;

/// Prompt overlay for a camera mode to get unlocked or toggled with shift+c.
void imgui_camera_mode_shift_c_ctrl_prompt_overlay(
    TXP::Input::Input_handler const& input_handler,
    std::function<void()> const& press_shift_c_fn,
    std::string const& prompt_text,
    ImVec2 topleft_pos)
{
    constexpr float_t k_padding{ 10.0f };
    ImGui::SetNextWindowPos(ImVec2(topleft_pos.x + k_padding, topleft_pos.y + k_padding),
                            ImGuiCond_Always,
                            ImVec2(0, 0));

    ImGui::SetNextWindowBgAlpha(0.6f);
    if (ImGui::BeginChild(ImGui::GetID("Camera cursor control prompt overlay"),
                          ImVec2(0, 0),
                          ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_AutoResizeX |
                              ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                              ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                              ImGuiWindowFlags_NoMove))
    {
        ImGui::Text("%s", prompt_text.c_str());

        static size_t s_prev_key_c_event_tick{ 0 };
        if (auto ks = input_handler.get_keyboard_key_state(BT_KEY_C);
            ks.last_event_tick > s_prev_key_c_event_tick)
        {
            if (ks.pressed && ks.modbits.has_shift())
            {
                press_shift_c_fn();
            }
            s_prev_key_c_event_tick = ks.last_event_tick;
        }
    }
    ImGui::EndChild();
}

/// .
void imgui_main_viewport_window(
    TXP::Input::Input_handler const& input_handler,
    editor_content::Render_view_image_content const& render_view_image_content,
    std::function<void(bool)> const& lock_cursor_fn,
    Camera_internal& camera,
    std::vector<ImVec2>& per_viewport_content_sizes,
    bool& in_out_disable_mode_switch_flag,
    bool& in_out_focus_main_viewport)
{
    ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Main Viewport"))
    {
        auto window_content_pos = ImGui::GetCursorScreenPos();

        per_viewport_content_sizes.emplace_back(ImGui::GetContentRegionAvail());

    #if TXP_GFX_BACKEND_VULKAN
        auto& img_descriptor{ render_view_image_content.content_image_descriptors.front() };
        ImGui::Image((ImTextureRef)img_descriptor, per_viewport_content_sizes.back());
    #endif  // TXP_GFX_BACKEND_VULKAN

        if (!in_out_disable_mode_switch_flag && ImGui::IsItemHovered() &&
            input_handler.get_mouse_button_state(BT_MOUSE_BUTTON_RIGHT).pressed)
            ImGui::OpenPopup("main_viewport_rclick_popup");
        if (ImGui::BeginPopup("main_viewport_rclick_popup"))
        {
    #define MOVE_THIS 1
    #if MOVE_THIS
            if (ImGui::Button("Play simulation with player spawned here"))
            {
                // @TODO
                // @THEA: also i feel like since it's kinda impossible to move around this
                //        camera, it would be better to just have this be an option if you
                //        ctrl/cmd rclick a scene view.
                assert(false);
            }
    #endif  // MOVE_THIS

            ImGui::SeparatorText("Bind camera transforms");

            ImGui::Checkbox("Bind main cam and first scene cam transforms",
                            &camera.bind_main_cam_and_first_scene_cam_handle());

            ImGui::SeparatorText("Camera shot preview slideshow");

            static bool s_cycle_thru_cam_shots{ true };
            static int32_t s_cam_shot_idx{ 0 };
            static uint32_t s_num_cam_shots{ 10 };
            static float_t s_cam_shot_transition_time{ 1 };

            if (ImGui::Button(s_cycle_thru_cam_shots ? "Pause slideshow" : "Play slideshow"))
            {
                s_cycle_thru_cam_shots = !s_cycle_thru_cam_shots;

                // @TODO
                assert(false);
            }

            ImGui::SameLine();
            ImGui::Text("showing image %d of %u (next in %dsec)",
                        s_cam_shot_idx,
                        s_num_cam_shots,
                        static_cast<int32_t>(std::ceilf(3.1415f)));

            if (ImGui::InputInt("camera shot", &s_cam_shot_idx))
            {
                while (s_cam_shot_idx < 0)
                    s_cam_shot_idx += s_num_cam_shots;
                while (s_cam_shot_idx >= s_num_cam_shots)
                    s_cam_shot_idx -= s_num_cam_shots;
            }
            if (ImGui::DragFloat("transition time",
                                 &s_cam_shot_transition_time,
                                 0.1f,
                                 0,
                                 0,
                                 "%.1f"))
            {
                s_cam_shot_transition_time = glm_max(s_cam_shot_transition_time, 0.1f);
            }

            ImGui::EndPopup();
        }

        if (in_out_disable_mode_switch_flag)
        {
            imgui_camera_mode_shift_c_ctrl_prompt_overlay(
                input_handler,
                [&camera,
                 &lock_cursor_fn,
                 &in_out_focus_main_viewport,
                 imgui_cur_win = ImGui::GetCurrentWindow()]() {
                    if (camera.get_controlling_camera() == 0)
                    {  // Turn off controlled camera.
                        camera.set_controlling_camera(camera.k_controlling_camera_state_none);
                        lock_cursor_fn(false);
                    }
                    else
                    {  // Lock in controlled orbit camera.
                        in_out_focus_main_viewport = true;
                    }
                },
                "Press Shift+C to toggle \"Orbit Camera Mode\" on/off.",
                window_content_pos);
        }
    }
    if (in_out_focus_main_viewport)
    {
        BT_TRACE("ENTER ORBIT CAM MODE");
        camera.set_controlling_camera(0);
        lock_cursor_fn(true);
        ImGui::FocusWindow(ImGui::GetCurrentWindow());
    }
    ImGui::End();
}

/// .
void imgui_all_scene_editor_windows(
    TXP::Renderer_settings& settings,
    TXP::Input::Input_handler const& input_handler,
    editor_content::Render_view_image_content const& render_view_image_content,
    std::function<void(bool)> const& lock_cursor_fn,
    Camera_internal& camera,
    std::vector<ImVec2>& per_viewport_content_sizes)
{
    // Update mouse input data.
    bool on_rmb_pressed{ false };
    static size_t s_prev_rmb_event_tick{ 0 };
    if (auto rmb = input_handler.get_mouse_button_state(BT_MOUSE_BUTTON_RIGHT);
        rmb.last_event_tick > s_prev_rmb_event_tick)
    {
        on_rmb_pressed = rmb.pressed;
        s_prev_rmb_event_tick = rmb.last_event_tick;
    }

    // Draw all scene editor windows.
    int32_t request_close_scene_editor_window_idx{ -1 };

    static auto const k_create_scene_editor_window_name = [](std::string const& sub_name) {
        return ("Scene Editor##" + sub_name);
    };

    for (size_t i = 0; i < settings.open_scene_view_ids.size(); i++)
    {
        bool is_open{ true };

        ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(k_create_scene_editor_window_name(settings.open_scene_view_ids[i]).c_str(),
                         &is_open))
        {
            auto window_content_pos = ImGui::GetCursorScreenPos();

            auto viewport_size = ImGui::GetContentRegionAvail();
            viewport_size.x = glm_max(viewport_size.x, 1);
            viewport_size.y = glm_max(viewport_size.y, 1);
            per_viewport_content_sizes.emplace_back(viewport_size);

        #if TXP_GFX_BACKEND_VULKAN
            auto& img_descriptor{
                i + 1 < render_view_image_content.content_image_descriptors.size()
                    ? render_view_image_content.content_image_descriptors[i + 1]
                    : render_view_image_content.content_image_descriptors.back()
            };
            ImGui::Image((ImTextureRef)img_descriptor,
                         per_viewport_content_sizes.back());
        #endif // TXP_GFX_BACKEND_VULKAN

            if (ImGui::IsItemHovered() && on_rmb_pressed)
            {
                BT_TRACE("ENTER FLYING CAM MODE");
                camera.set_controlling_camera(i + 1);
                lock_cursor_fn(true);
                ImGui::FocusWindow(ImGui::GetCurrentWindow());
            }

            if (camera.get_controlling_camera() == i + 1)
            {
                imgui_camera_mode_shift_c_ctrl_prompt_overlay(
                    input_handler,
                    [&camera, &lock_cursor_fn]() {
                        camera.set_controlling_camera(camera.k_controlling_camera_state_none);
                        lock_cursor_fn(false);
                    },
                    "Press Shift+C to exit \"Flying Camera Mode\".",
                    window_content_pos);
            }

            // Draw ImGuizmo manipulate transforms.
            ImGuizmo::SetDrawlist();

            auto win_rect{ ImGui::GetCurrentWindowRead()->Rect() };
            ImGuizmo::SetRect(win_rect.GetTL().x,
                              win_rect.GetTL().y,
                              win_rect.GetWidth(),
                              win_rect.GetHeight());

            mat4 manip_trans_cam_view;
            mat4 manip_trans_cam_proj;
            if (!s_manipulate_transform_list.empty())
            {
                auto const& cam_mat{ camera.get_calcd_cam_matrices()[i + 1] };

                glm_mat4_copy(const_cast<vec4*>(cam_mat.view), manip_trans_cam_view);

                glm_mat4_copy(const_cast<vec4*>(cam_mat.projection), manip_trans_cam_proj);
                manip_trans_cam_proj[1][1] *= -1;  // Undo neg-Y issue fix.
            }

            for (auto& manip_trans : s_manipulate_transform_list)
            {
                // Draw Imguizmo gizmo.
                mat4 transdebug = GLM_MAT4_IDENTITY_INIT;
                bool manipulated{ false };
                if (ImGuizmo::Manipulate(&manip_trans_cam_view[0][0],
                                         &manip_trans_cam_proj[0][0],
                                        //  ImGuizmo::UNIVERSAL,
                                         ImGuizmo::TRANSLATE | ImGuizmo::ROTATE,
                                         false ? ImGuizmo::WORLD : ImGuizmo::LOCAL,
                                         &manip_trans.transform[0][0]))
                {
                    manip_trans.manipulated_callback(manip_trans.transform);
                }
            }
        }
        ImGui::End();

        if (!is_open)
        {   // Close window.
            request_close_scene_editor_window_idx = i;
        }
    }
    if (request_close_scene_editor_window_idx >= 0)
    {   // Perform real close window.
        size_t i = request_close_scene_editor_window_idx;

        auto window_name = k_create_scene_editor_window_name(settings.open_scene_view_ids[i]);
        ImGui::ClearWindowSettings(window_name.c_str());

        settings.open_scene_view_ids.erase(settings.open_scene_view_ids.begin() + i);
    }
}

/// .
void imgui_debug_printable_info_data()
{
    ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Printable info data -- debug"))
    {
        ImGui::Text("%s", debug::get_printable_info_data_as_str().c_str());
    }
    ImGui::End();
}

/// Renders the console window using the IMGUI platform.
void imgui_render_console_window()
{
    static bool s_enable_scroll_to_bottom{ true };
    static BT::logger::Log_type s_log_filter_mask{ (uint32_t)BT::logger::ALL ^
                                               (uint32_t)BT::logger::TRACE };
    static std::string s_log_filter_string;

    ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_FirstUseEver);
    ImGui::Begin("Console viewer");
    {
        if (ImGui::Button("clear"))
            BT::logger::clear_log_entries();

        ImGui::SameLine();
        ImGui::Checkbox("scroll to bottom", &s_enable_scroll_to_bottom);

        ImGui::SameLine();
        if (ImGui::Button("filter types.."))
            ImGui::OpenPopup("console_viewer_filter_popup");
        if (ImGui::BeginPopup("console_viewer_filter_popup"))
        {
            static auto const k_filter_checkbox_fn = [](std::string const& label,
                                                        BT::logger::Log_type log_type) {
                bool enable_log_type{ (s_log_filter_mask & log_type) != 0 };
                if (ImGui::Checkbox(label.c_str(), &enable_log_type))
                {
                    if (enable_log_type)
                        s_log_filter_mask =
                            BT::logger::Log_type((uint32_t)s_log_filter_mask | log_type);
                    else
                        s_log_filter_mask =
                            BT::logger::Log_type((uint32_t)s_log_filter_mask ^ log_type);
                }
            };

            k_filter_checkbox_fn("enable trace logs", BT::logger::TRACE);
            k_filter_checkbox_fn("enable warn logs", BT::logger::WARN);
            k_filter_checkbox_fn("enable error logs", BT::logger::ERROR);
            k_filter_checkbox_fn("enable info logs", BT::logger::INFO);

            ImGui::EndPopup();
        }

        ImGui::SameLine();
        ImGui::InputText("search##console_viewer_search_entries", &s_log_filter_string);

        ImGui::Separator();

        // Draw log items.
        ImGui::BeginChild("Console viewer child window log items");
        {
            uint32_t start_row_idx;
            auto const log_entries = BT::logger::read_all_log_entries(start_row_idx);

            for (uint32_t i = start_row_idx; i < log_entries.size(); i++)
            {
                auto const [log_type, mainloop_iteration, entry] = log_entries[i];

                if ((log_type & s_log_filter_mask) == 0)
                    continue;

                if (!s_log_filter_string.empty() &&
                    entry.find(s_log_filter_string) == std::string_view::npos)
                    continue;

                std::string entry_as_str(entry);

                static auto const k_get_log_type_repr_fn =
                    [](BT::logger::Log_type const type) -> std::pair<ImVec4, char const*> {
                    switch (type)
                    {
                    case BT::logger::TRACE:
                        return { ImVec4(0.160, 0.878, 0.890, 1), "trace" };
                    case BT::logger::WARN:
                        return { ImVec4(0.920, 0.880, 0.129, 1), "warn " };
                    case BT::logger::ERROR:
                        return { ImVec4(0.920, 0.129, 0.287, 1), "error" };
                    case BT::logger::INFO:
                        return { ImVec4(0.895, 0.263, 0.940, 1), "info " };
                    default:
                        throw std::runtime_error("get_log_type_repr() failed type");
                    }
                };

                auto const [log_type_color, log_type_str] = k_get_log_type_repr_fn(log_type);

                ImGui::TextColored(log_type_color, "%s (%llu)", log_type_str, mainloop_iteration);
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1, 1, 1, 0.5), "%s", "::");
                ImGui::SameLine();
                ImGui::TextWrapped("%s", entry_as_str.c_str());
            }

            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                ImGui::GetIO().MouseWheel > 0)
            {
                s_enable_scroll_to_bottom = false;
            }

            if (s_enable_scroll_to_bottom)
            {
                ImGui::SetScrollHereY(1);
            }
            else if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
            {
                s_enable_scroll_to_bottom = true;
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

/// .
void imgui_performance_timers(Information_hook_struct const& info_hook_struct,
                              bool const as_overlay)
{
    float_t latest_perf_time_gpu_sample;

    if (!as_overlay)
    {
        ImGui::SetNextWindowSize(ImVec2(300, 300), ImGuiCond_FirstUseEver);
    }
    else
    {
        constexpr float_t k_padding{ 10 };
        auto const& mv{ *ImGui::GetMainViewport() };

        ImVec2 const window_pos{ mv.WorkPos.x + mv.WorkSize.x - k_padding,
                                 mv.WorkPos.y + k_padding };

        ImGui::SetNextWindowPos(window_pos, ImGuiCond_Always, ImVec2(1, 0));
        ImGui::SetNextWindowViewport(mv.ID);
        ImGui::SetNextWindowBgAlpha(0.75f);
    }

    if (ImGui::Begin(!as_overlay ? "Performance timers" : "##perf_timers_as_overlay_window",
                     nullptr,
                     as_overlay
                         ? (ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav |
                            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs)
                         : 0))
    {
        for (uint32_t i = 0; i < NUM_PERF_TIME_TYPES; i++)
        {
            auto perf_time_type{ static_cast<Performance_time_type>(i) };
            if (info_hook_struct.perf_time_map.find(perf_time_type) ==
                info_hook_struct.perf_time_map.end())
                continue;

            enum Perf_quality
            {
                PERFQ_ABOVE_120fps = 0,
                PERFQ_ABOVE_60fps,
                PERFQ_ABOVE_30fps,
                PERFQ_ABOVE_15fps,
                PERFQ_GARBAGE,

                NUM_PERF_QLYS
            };
            static std::array<ImU32, NUM_PERF_QLYS> const k_perf_quality_color_map{
                ImGui::GetColorU32(ImVec4(0, 1, 0, 1)),
                ImGui::GetColorU32(ImVec4(1, 1, 1, 1)),
                ImGui::GetColorU32(ImVec4(1, 1, 0, 1)),
                ImGui::GetColorU32(ImVec4(1, 0, 1, 1)),
                ImGui::GetColorU32(ImVec4(1, 0, 0, 1)),
            };
            static auto const k_calc_perf_quality = [](float_t fps) {
                Perf_quality quality = PERFQ_GARBAGE;
                if (fps >= 120)
                    quality = PERFQ_ABOVE_120fps;
                else if (fps >= 60)
                    quality = PERFQ_ABOVE_60fps;
                else if (fps >= 30)
                    quality = PERFQ_ABOVE_30fps;
                else if (fps >= 15)
                    quality = PERFQ_ABOVE_15fps;
                return quality;
            };

            auto perf_samples = info_hook_struct.perf_time_map.at(perf_time_type).get_samples();
            ImGui::PushID(&perf_samples);

            float_t highest_sample = 0;
            for (auto s : perf_samples)
                highest_sample = glm_max(highest_sample, s);

            float_t latest_sample = perf_samples.back();
            float_t ms = latest_sample * 1000.0f;
            float_t fps = 1.0f / latest_sample;

            if (perf_time_type == INTERNAL__DONOTUSE__PERF_TIME_TYPE_GPU_RENDER)
                latest_perf_time_gpu_sample = latest_sample;

            constexpr float_t k_ms_max_scale{ 500 };

            // Draw stats.
            ImGui::Text("PERF TIMER: %s", k_performance_time_type_labels[perf_time_type]);
            ImGui::Text(" %.2f ms (%.0f FPS)", ms, fps);

            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  k_perf_quality_color_map[k_calc_perf_quality(fps)]);
            ImGui::ProgressBar(ms / k_ms_max_scale, ImVec2(-FLT_MIN, 2), "");
            ImGui::PopStyleColor();

            float_t cur_ms_max_scale = (10 / 1000.0f);
            while (highest_sample > cur_ms_max_scale)
                cur_ms_max_scale *= 2;
            while (highest_sample <= cur_ms_max_scale * 0.5f)
                cur_ms_max_scale *= 0.5f;

            float_t content_width{ ImGui::GetContentRegionAvail().x };

            size_t clamped_perf_samples_size = glm_min(perf_samples.size(), content_width);
            size_t right_align_perf_samples_idx_offset =
                glm_max(0, perf_samples.size() - 1 - content_width);

            ImGui::PlotLines(("##plotlines" + std::to_string(i)).c_str(),
                             perf_samples.data() + right_align_perf_samples_idx_offset,
                             clamped_perf_samples_size,
                             0,
                             nullptr,
                             0,
                             glm_min(cur_ms_max_scale, k_ms_max_scale),
                             ImVec2(content_width, 32));

            ImGui::PopID();
        }

        if (!info_hook_struct.gpu_perf_results.data.empty())
        {
            ImGui::SeparatorText("GPU Render Timings");
            {
                auto const& gpu_timings{ info_hook_struct.gpu_perf_results.data };
                for (auto const& timing : gpu_timings)
                {
                    constexpr size_t k_padded_length{ 20 };  // @HARDCODE

                    size_t const name_length{ std::strlen(timing.region_name) };

                    ImGui::Text("%s%s : %6.2fms",
                                timing.region_name,
                                k_padded_length > name_length
                                    ? std::string(k_padded_length - name_length, ' ').c_str()
                                    : "",
                                timing.duration * 1000);
                }
            }


            ImGui::SeparatorText("Burden Metrics (amortized over 128 frames)");

            constexpr uint32_t k_num_amortize_frames{ 128 };
            static uint32_t s_cur_sample_frame{ 0 };

            static std::array<float_t, k_num_amortize_frames> s_gpu_frame_time_samples{};
            s_gpu_frame_time_samples[s_cur_sample_frame] = latest_perf_time_gpu_sample;

            float_t avg_gpu_frame_time{ 0 };
            for (float_t const sample : s_gpu_frame_time_samples)
                avg_gpu_frame_time += (sample / k_num_amortize_frames);

            ImGui::Text(
                "Avg GPU FPS        : %4.0f (%.1fms)\n"
                "Burden standard S  : %3.0f%% of 300 fps\n"
                "Burden standard A  : %3.0f%% of 120 fps\n"
                "Burden standard B  : %3.0f%% of  60 fps\n"
                "Burden standard C  : %3.0f%% of  30 fps",
                1.0 / avg_gpu_frame_time,
                avg_gpu_frame_time * 1000,
                avg_gpu_frame_time / (1.0 / 300.0) * 100,
                avg_gpu_frame_time / (1.0 / 120.0) * 100,
                avg_gpu_frame_time / (1.0 / 60.0) * 100,
                avg_gpu_frame_time / (1.0 / 30.0) * 100);

            // To next frame sample.
            s_cur_sample_frame = ((s_cur_sample_frame + 1) & (k_num_amortize_frames - 1));
        }
    }
    ImGui::End();
}

/// Optional render graph resources window.
void imgui_render_graph_resources_window_content(
    editor_content::Render_view_image_content const& image_content)
{
    if (!s_show_rend_grph_res_window)
        return;

    ImGui::Begin("Render graph resources", &s_show_rend_grph_res_window);

    if (ImGui::CollapsingHeader("HDR image", ImGuiTreeNodeFlags_DefaultOpen))
    {
    #if TXP_GFX_BACKEND_VULKAN
        ImGui::Text("TODO");
        // auto& img_descriptor{ render_view_image_content.content_image_descriptors.front() };
        // ImGui::Image((ImTextureRef)img_descriptor, per_viewport_content_sizes.back());
    #endif  // TXP_GFX_BACKEND_VULKAN
    }

    if (ImGui::CollapsingHeader("Shadow atlas", ImGuiTreeNodeFlags_DefaultOpen))
    {
    #if TXP_GFX_BACKEND_VULKAN
        ImGui::Image((ImTextureRef)image_content.shadow_atlas_image_descriptor, ImVec2(256, 256));
    #endif  // TXP_GFX_BACKEND_VULKAN
    }

    if (ImGui::CollapsingHeader("Atmospheric scattering LUT", ImGuiTreeNodeFlags_DefaultOpen))
    {
    #if TXP_GFX_BACKEND_VULKAN
        ImGui::Text("%s",
                    "WARNING: viewing this image adds a little extra overhead (transition + copy)");

        image_content.request_debug_atmospheric_scattering_slice_image_copy_next_frame = true;

        uint32_t idx{ 0 };
        for (auto descriptor :
             image_content.debug_atmospheric_scattering_lut_image_slice_descriptors)
        {
            constexpr uint32_t k_elems_per_row{ 4 };
            if (idx % k_elems_per_row == 0)
            {
                ImGui::Separator();
                ImGui::Text("atmos_scat_lut[%u:%u]", idx, idx + k_elems_per_row - 1);
            }
            else
            {
                ImGui::SameLine();
            }

            ImGui::Image((ImTextureRef)descriptor, ImVec2(128, 32));

            idx++;
        }
    #endif  // TXP_GFX_BACKEND_VULKAN
    }

    ImGui::End();
}

/// Optional ImGui demo window drawing (enable/disable-able).
void imgui_demo_window_content(TXP::Input::Input_handler const& input_handler)
{
    // ImGui demo window.
    static size_t s_prev_key_d_event_tick{ 0 };
    if (auto ks = input_handler.get_keyboard_key_state(BT_KEY_D);
        ks.last_event_tick > s_prev_key_d_event_tick)
    {
        if (ks.pressed && ks.modbits.has_control() && ks.modbits.has_alt() &&
            ks.modbits.has_shift())
        {
            s_show_demo_window = !s_show_demo_window;
        }
        s_prev_key_d_event_tick = ks.last_event_tick;
    }
    if (s_show_demo_window)
    {
        ImGui::ShowDemoWindow();
    }
}

/// .
void imgui_editor_viewport_windows(
    bool const load_cam_orient_settings,
    TXP::Renderer_settings& settings,
    TXP::Input::Input_handler const& input_handler,
    editor_content::Render_view_image_content const& render_view_image_content,
    std::function<void(bool)> const& lock_cursor_fn,
    Camera_internal& camera,
    bool& in_out_disable_mode_switch_flag,
    bool& in_out_focus_main_viewport,
    std::vector<Render_view_size>& out_rend_view_sizes)
{
    // Collect size of available content in viewports.
    std::vector<ImVec2> per_viewport_content_sizes;
    per_viewport_content_sizes.reserve(1 + settings.open_scene_view_ids.size());  // +1 for main viewport.

    // Draw main viewport window (only 1).
    if (s_editor_mode == EDITOR_MODE_LEVEL || s_editor_mode == EDITOR_MODE_UI_EDITOR)
    {
        imgui_main_viewport_window(input_handler,
                                   render_view_image_content,
                                   lock_cursor_fn,
                                   camera,
                                   per_viewport_content_sizes,
                                   in_out_disable_mode_switch_flag,
                                   in_out_focus_main_viewport);
    }
    if (per_viewport_content_sizes.empty())
    {   // Put in dummy 1x1 view for main viewport since is obfuscated or closed.
        per_viewport_content_sizes.emplace_back(ImVec2(1, 1));
    }

    // Draw scene viewport windows.
    if (s_editor_mode == EDITOR_MODE_LEVEL || s_editor_mode == EDITOR_MODE_ANIM_FRAME_ACTION)
    {
        imgui_all_scene_editor_windows(settings,
                                       input_handler,
                                       render_view_image_content,
                                       lock_cursor_fn,
                                       camera,
                                       per_viewport_content_sizes);
    }
    for (size_t i = per_viewport_content_sizes.size(); i < 1 + settings.open_scene_view_ids.size();
         i++)
    {   // Put in dummy 1x1 view for any obfuscated or temporarily hidden scene editor viewports.
        per_viewport_content_sizes.emplace_back(ImVec2(1, 1));
    }

    // Clear used manipulate transform list.
    s_manipulate_transform_list.clear();

    // Report back render view sizes.
    out_rend_view_sizes.reserve(per_viewport_content_sizes.size());
    for (auto const& per_viewport_content_size : per_viewport_content_sizes)
    {
        out_rend_view_sizes.emplace_back(Render_view_size{
            .width = static_cast<int32_t>(glm_max(per_viewport_content_size.x, 1)),
            .height = static_cast<int32_t>(glm_max(per_viewport_content_size.y, 1)) });
    }

    // Settings update.
    for (size_t i = 0; i < 1 + settings.open_scene_view_ids.size(); i++)
    {
        rvec3& position = (i == 0 ? settings.main_viewport_cam_orient.position.raw
                                  : settings.open_scene_view_cam_orients[i - 1].position.raw);
        vec3& facing_dir = (i == 0 ? settings.main_viewport_cam_orient.facing_dir.raw
                                   : settings.open_scene_view_cam_orients[i - 1].facing_dir.raw);

        // Load camera settings.
        if (load_cam_orient_settings)
        {
            camera.set_render_view_sizes(out_rend_view_sizes);  // set to ensure right num of cameras

            camera.set_position(i, position);
            camera.set_view_direction(i, facing_dir);
        }
        // Record camera settings.
        else
        {
            camera.get_position(i, position);
            camera.get_view_direction(i, facing_dir);
        }
    }
}

/// .
void imgui_pulldown_drawer_dockspace(TXP::Input::Input_handler const& input_handler,
                                     Information_hook_struct const& info_hook_struct,
                                     float_t const delta_time)
{
    static bool s_show_pulldown_drawer{ false };

    // Grab input for pulling up/down console.
    {
        static bool s_prev_ctrl_grave_pressed{ false };
        auto const& input_key_state{ input_handler.get_keyboard_key_state(BT_KEY_GRAVE_ACCENT) };
        bool const cur_ctrl_grave_pressed{ input_key_state.pressed &&
                                           input_key_state.modbits.has_control() };
        if (!s_prev_ctrl_grave_pressed && cur_ctrl_grave_pressed)
        {
            s_show_pulldown_drawer = !s_show_pulldown_drawer;
        }
        s_prev_ctrl_grave_pressed = cur_ctrl_grave_pressed;
    }

    // Move towards pulling drawer.
    {
        float_t const target_show_pulldown_drawer{ s_show_pulldown_drawer ? 1.0f : 0.0f };
        constexpr float_t k_move_speed{ 2 };

        float_t const delta_amt{ (s_show_pulldown_drawer ? 1 : -1) * k_move_speed * delta_time };
        s_show_pulldown_drawer_amount = glm_clamp(s_show_pulldown_drawer_amount + delta_amt, 0, 1);
    }

    // Move around the pulldown drawer dockspace.
    {
        constexpr float_t k_padding_x{ 50 };
        constexpr float_t k_padding_y{ 20 };
        constexpr float_t k_drawer_height{ 512 };
        ImGui::SetNextWindowPos(
            ImVec2(s_main_area_work_pos.x + k_padding_x,
                   s_main_area_work_pos.y + s_main_area_work_size.y +
                       glm_lerp(0,
                                -k_drawer_height - k_padding_y,
                                glm_smooth(glm_smooth(s_show_pulldown_drawer_amount)))));
        ImGui::SetNextWindowSize(
            ImVec2(s_main_area_work_size.x - k_padding_x * 2, k_drawer_height));
        ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));

        ImGui::Begin("##auxiliary_dockspace_for_pulldown_host_window",
                     nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus);
        {
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();

            ImGui::DockSpace(ImGui::GetID("Auxiliary Dockspace for Pulldown"));
        }
        ImGui::End();
    }
}

}  // namespace


void editor_content::set_imgui_build_contents_callback(std::function<void()>&& callback)
{
    s_imgui_build_contents_callback_fn = callback;
}

void editor_content::set_imguizmo_enabled(bool flag)
{
    ImGuizmo::Enable(flag);
}

void editor_content::add_to_imguizmo_manipulate(mat4 transform,
                                                std::function<void(mat4 const)>&& changed_callback)
{
    Manipulate_transform nt{ .manipulated_callback = std::move(changed_callback) };
    glm_mat4_copy(transform, nt.transform);

    s_manipulate_transform_list.emplace_back(std::move(nt));
}

void editor_content::build_content(bool const load_cam_orient_settings,
                                   TXP::Renderer_settings& settings,
                                   TXP::Input::Input_handler const& input_handler,
                                   Render_view_image_content const& render_view_image_content,
                                   std::function<void(bool)> const& lock_cursor_fn,
                                   Camera_internal& camera,
                                   Information_hook_struct const& info_hook_struct,
                                   float_t delta_time,
                                   std::vector<Render_view_size>& out_rend_view_sizes)
{
    static bool s_disable_mode_switch_flag{ info_hook_struct.get_play_flag_fn() };
    bool focus_main_viewport{ false };

    imgui_main_menu_bar(settings,
                        info_hook_struct,
                        s_disable_mode_switch_flag,
                        focus_main_viewport);

    s_main_area_work_pos = ImGui::GetMainViewport()->WorkPos;
    s_main_area_work_size = ImGui::GetMainViewport()->WorkSize;

    ImGui::DockSpaceOverViewport();
    imgui_pulldown_drawer_dockspace(input_handler, info_hook_struct, delta_time);

    // Custom imgui information.
    if (!s_imgui_build_contents_callback_fn)
        throw std::runtime_error("ImGui build contents callback not defined!");

    if (s_editor_mode == EDITOR_MODE_LEVEL)
        s_imgui_build_contents_callback_fn();  //< here s_manipulate_transform_list gets added to

    // Editor viewport windows.
    imgui_editor_viewport_windows(load_cam_orient_settings,
                                  settings,
                                  input_handler,
                                  render_view_image_content,
                                  lock_cursor_fn,
                                  camera,
                                  s_disable_mode_switch_flag,
                                  focus_main_viewport,
                                  out_rend_view_sizes);

    imgui_render_console_window();
    imgui_performance_timers(info_hook_struct, false);

    if (s_editor_mode == EDITOR_MODE_ANIM_FRAME_ACTION)
        anim_frame_action_editor_content(false, s_disable_mode_switch_flag, delta_time);

    if (s_editor_mode == EDITOR_MODE_UI_EDITOR)
        editor_content::ui_editor::ui_editor_content();

    imgui_debug_printable_info_data();
    imgui_render_graph_resources_window_content(render_view_image_content);
    imgui_demo_window_content(input_handler);
}

void editor_content::build_content_perf_monitor(Information_hook_struct const& info_hook_struct)
{
    imgui_performance_timers(info_hook_struct, true);
}

}  // namespace TXP
