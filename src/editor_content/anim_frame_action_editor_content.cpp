#include "anim_frame_action_editor_content.h"

#include "animation_frame_action/editor_state.h"
#include "animation_frame_action/runtime_data_controls.h"
#include "btdatecheck.h"
#include "btlogger.h"
#include "btservice_finder.h"
#include "entt/entity/entity.hpp"
#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "render_object/skeletal_animator.h"
#include "txp_renderer/input_handler/input_handler.h"
#include "txp_renderer/input_handler/input_key_codes.h"
#include "txp_renderer/renderer.h"
#include "txp_renderer/types.h"

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>


namespace
{

bool custom_imgui_listbox(std::string const& id,
                          float_t w,
                          float_t h,
                          std::vector<std::string> const& items,
                          int32_t& selected_idx)
{
    std::string id_str{ "##" + id };

    bool changed{ false };
    if (ImGui::BeginListBox(id_str.c_str(),
                            ImVec2(w, h)))
    {
        for (size_t i = 0; i < items.size(); i++)
        {
            bool const is_selected = (selected_idx == i);
            if (ImGui::Selectable((items[i] + id_str + std::to_string(i)).c_str(), is_selected))
            {
                selected_idx = i;
                changed = true;
            }
            if (is_selected)
                ImGui::SetItemDefaultFocus();
        }

        ImGui::EndListBox();
    }

    return changed;
}


/// Adds transform to be manipulated and a callback if it happens.
void internal_add_transform_to_manip_list(TXP::Renderer& renderer, vec3 in_out_pos)  // @COPYPASTA
{
    using namespace TXP;

    if (!anim_frame_action::s_editor_state.show_edit_pos_gizmo)
        return;

    // Make mat4 transform.
    mat4 transform;
    {
        glm_translate_make(transform, in_out_pos);
    }

    renderer.add_to_imguizmo_manipulate(
        transform,
        [in_out_pos](mat4 const new_transform) {
            mat4 nt;
            glm_mat4_copy(const_cast<vec4*>(new_transform), nt);

            vec4 dec_tra;
            mat4 dec_rot;
            vec3 dec_sca;
            glm_decompose(nt, dec_tra, dec_rot, dec_sca);

            glm_vec3_copy(dec_tra, in_out_pos);
        });
}

/// Adds transform to transform manipulation list.
void internal_manip_transform()  // @COPYPASTA
{
    auto& renderer{ BT::service_finder::find_service<TXP::Renderer>() };
    auto& camera{ renderer.get_main_camera() };

    renderer.set_imguizmo_enabled(camera.is_cursor_free());

    internal_add_transform_to_manip_list(renderer,
                                         TXP::anim_frame_action::s_editor_state.gizmo_pos);
}

} // namespace


void TXP::editor_content::anim_frame_action_editor_content(bool enter,
                                                           bool& in_out_disable_mode_switch_flag,
                                                           float_t delta_time)
{
    static size_t s_selected_afa_idx{ 0 };
    static int32_t s_current_animation_clip{ -1 };  // -1 means unset.
    static auto s_all_afa_names{ anim_frame_action::Bank::get_all_names() };

    static bool s_regions_need_sorted{ false };
    bool no_regions_selected{ false };

    // Show gizmo if manipulating a transform.
    internal_manip_transform();

    // Timeline selection.
    ImGui::Begin("Timeline select");
    {
        static bool s_load_selected_timeline{ true };

        bool trigger_afa_list_refresh{ ImGui::Button("Refresh list") };

        if (anim_frame_action::s_editor_state.is_editor_state_untouched)
        {   // List refresh will load a timeline, initializing the editor state.
            trigger_afa_list_refresh = true;
            anim_frame_action::s_editor_state.is_editor_state_untouched = false;
        }

        if (trigger_afa_list_refresh)
        {   // Reset timeline selection and load first one from refreshed list.
            s_all_afa_names = anim_frame_action::Bank::get_all_names();
            s_selected_afa_idx = 0;
            s_load_selected_timeline = true;
        }

        ImGui::SameLine();
        ImGui::Spacing();
        ImGui::SameLine();
        ImGui::Text("Models:%zu Avg:6.9KB Mdn:6.9KB Max:69.4KB", s_all_afa_names.size());

        ImGui::SeparatorText("List of Timelines");

        for (size_t i = 0; i < s_all_afa_names.size(); i++)
        {
            auto& afa_name{ s_all_afa_names[i] };
            bool is_active_afa{ s_selected_afa_idx == i };
            bool is_active_afa_dirty{ anim_frame_action::s_editor_state.is_working_afa_dirty };

            ImGui::BeginDisabled(is_active_afa_dirty || is_active_afa);
            if (ImGui::Button((afa_name
                               + (is_active_afa && is_active_afa_dirty
                                  ? "*"
                                  : "")).c_str()) &&
                !is_active_afa)
            {   // Request loading new model.
                s_selected_afa_idx = i;
                s_load_selected_timeline = true;
            }
            ImGui::EndDisabled();

            if (is_active_afa && is_active_afa_dirty)
            {   // Add save or discard buttons.
                ImGui::SameLine();
                if (ImGui::Button("Save changes"))
                {
                    auto const& afa_name{ s_all_afa_names[s_selected_afa_idx] };
                    {   // Remove hitcapsule group set from overlap solver.
                        // @NOTE: This gets unregistered right before serialization since a new
                        //        working timeline copy is made and that hitcapsule group set gets
                        //        added to the next created animator.
                        auto& hitcapsule_grp_set{
                            anim_frame_action::s_editor_state.working_model_animator
                                ->get_anim_frame_action_data_handle()
                                .hitcapsule_group_set
                        };
                        hitcapsule_grp_set.unregister_from_overlap_solver();

                        // Sort regions so they're sorted when loaded.
                        for (auto& tmln : anim_frame_action::s_editor_state.working_afa_ctrls_copy
                                              ->data.anim_frame_action_timelines)
                        {
                            using Region = anim_frame_action::Runtime_data_controls::Data::
                                Animation_frame_action_timeline::Region;
                            std::sort(tmln.regions.begin(),
                                      tmln.regions.end(),
                                      [](Region const& a, Region const& b) -> bool {
                                          // Really inefficient sorting algo but it's only for an
                                          // editor tool and so fuck it.  -Thea 2026/01/16
                                          if (a.row_idx != b.row_idx)
                                              return a.row_idx < b.row_idx;
                                          if (a.start_frame != b.start_frame)
                                              return a.start_frame < b.start_frame;
                                          if (a.end_frame != b.end_frame)
                                              return a.end_frame < b.end_frame;

                                          // These are equal, so just false it.
                                          return false;
                                      });
                        }

                        // Error if cmd names and/or argv's are invalid.
                        static auto const& k_cmd_docs{
                            component_internal::Model_animator::
                                get_control_command_codes_documentation()
                        };
                        for (auto const& tmln :
                             anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                                 .anim_frame_action_timelines)
                        {
                            for (auto const& region : tmln.regions)
                            {
                                auto const& ctrl_cmd{ region.ctrl_cmd };

                                // Ensure that command name exists.
                                using Ctrl_cmd_documentation =
                                    component_internal::Model_animator::Ctrl_cmd_documentation;
                                Ctrl_cmd_documentation const* found_cmd_doc{ nullptr };

                                for (auto const& cmd_doc : k_cmd_docs)
                                {
                                    if (ctrl_cmd.cmd_name == cmd_doc.cmd.name)
                                    {
                                        found_cmd_doc = &cmd_doc;
                                        break;
                                    }
                                }
                                if (found_cmd_doc == nullptr)
                                {
                                    BT_ERRORF("Could not find control command: %s",
                                              ctrl_cmd.cmd_name.c_str());
                                    assert(false);
                                    abort();
                                }

                                // Ensure that argv count is correct.
                                if (ctrl_cmd.argv.size() != found_cmd_doc->argv.size())
                                {
                                    BT_ERRORF(
                                        "Control command has %llu number of argv instead of "
                                        "required %llu number of argv.",
                                        ctrl_cmd.argv.size(),
                                        found_cmd_doc->argv.size());
                                    assert(false);
                                    abort();
                                }
                            }
                        }

                        // Apply hitcapsule group set to template copy for saving.
                        anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                            .hitcapsule_group_set_template = hitcapsule_grp_set;

                        // Serialize the working timeline copy.
                        json working_timeline_copy_as_json =
                            anim_frame_action::s_editor_state.working_afa_ctrls_copy->data;

                        // Save to disk.
                        BT::json_save_to_disk(
                            working_timeline_copy_as_json,
                            anim_frame_action::Bank::get_anim_frame_action_directory() + afa_name +
                                ".btafa");
                    }

                    anim_frame_action::Bank::replace(
                        afa_name,
                        std::move(*anim_frame_action::s_editor_state.working_afa_ctrls_copy));

                    // Load the same timeline again.
                    s_load_selected_timeline = true;
                }
                ImGui::SameLine();
                if (ImGui::Button("Discard changes"))
                {   // Replace group set with original template to reset changes.
                    anim_frame_action::s_editor_state.working_model_animator
                        ->get_anim_frame_action_data_handle()
                        .hitcapsule_group_set.replace_and_reregister(
                            anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                                .hitcapsule_group_set_template,
                            entt::entity{ 0 });  // dummy

                    // Discard changes by loading the same timeline again.
                    s_load_selected_timeline = true;
                }
            }
        }

        if (s_load_selected_timeline)
        {   // Process load timeline (and model) request.
            if (anim_frame_action::s_editor_state.working_afa_ctrls_copy != nullptr)
                delete anim_frame_action::s_editor_state.working_afa_ctrls_copy;

            anim_frame_action::s_editor_state.working_afa_ctrls_copy =
                new anim_frame_action::Runtime_data_controls(
                    anim_frame_action::Bank::get(s_all_afa_names[s_selected_afa_idx]));
            assert(anim_frame_action::s_editor_state.working_afa_ctrls_copy != nullptr);

            anim_frame_action::s_editor_state.working_model_name =
                anim_frame_action::s_editor_state.working_afa_ctrls_copy->data.animated_model_name;
            assert(!anim_frame_action::s_editor_state.working_model_name.empty());

            // Partial reset.
            anim_frame_action::s_editor_state.request_reset_agent_model = true;
            anim_frame_action::s_editor_state.anim_state_name_to_idx_map.clear();  // Cleared to prevent `s_current_animation_clip` from getting set to the wrong anim state idx immediately.
            anim_frame_action::s_editor_state.selected_anim_state_idx = 0;
            anim_frame_action::s_editor_state.selected_action_timeline_idx = 0;
            anim_frame_action::s_editor_state.selected_anim_num_frames = 0;
            anim_frame_action::s_editor_state.anim_current_frame = 0;
            anim_frame_action::s_editor_state.is_working_afa_dirty = false;

            s_current_animation_clip = -1;

            s_load_selected_timeline = false;
        }
    }
    ImGui::End();

    // Timeline data viewer.
    ImGui::Begin("Timeline controllable data");
    if (anim_frame_action::s_editor_state.working_model_animator != nullptr)
    {
        ImGui::SeparatorText("Runtime controllable data");
        auto const& all_controllable_data_strs{ anim_frame_action::Runtime_controllable_data::get_all_str_labels() };
        for (auto& data_str : all_controllable_data_strs)
        {
            auto data_label{ anim_frame_action::Runtime_controllable_data::str_label_to_enum(data_str) };
            switch ( anim_frame_action::Runtime_controllable_data::get_data_type(data_label))
            {
                case anim_frame_action::Runtime_controllable_data::CTRL_DATA_TYPE_FLOAT:
                    ImGui::Text("%s : %0.4f",
                                data_str.c_str(),
                                anim_frame_action::s_editor_state.working_model_animator
                                    ->get_anim_frame_action_data_handle()
                                    .get_float_data_handle(data_label)
                                    .get_val());
                    break;

                case anim_frame_action::Runtime_controllable_data::CTRL_DATA_TYPE_BOOL:
                    ImGui::Text("%s : %s",
                                data_str.c_str(),
                                (anim_frame_action::s_editor_state.working_model_animator
                                     ->get_anim_frame_action_data_handle()
                                    .get_bool_data_handle(data_label)
                                    .get_val()
                                 ? "TRUE"
                                 : "FALSE"));
                    break;

                case anim_frame_action::Runtime_controllable_data::CTRL_DATA_TYPE_RISING_EDGE_EVENT:
                {
                    ImGui::Text("%s : ", data_str.c_str());
                    ImGui::SameLine();
                    auto& reeve_handle{ anim_frame_action::s_editor_state.working_model_animator
                                            ->get_anim_frame_action_data_handle()
                                            .get_reeve_data_handle(data_label) };

                    // >0.0: Trigger has been set off, and returns to 0.0.
                    float_t trigger_lerp_val{ reeve_handle.update_cooldown_and_fetch_val(delta_time) };

                    static auto const k_trigger_str_fn = [](float_t t) {
                        assert(t >= 0.0f && t <= 1.0f);
                        int32_t t_over_trigger_length = std::roundf(t * (sizeof("trigger") - 1));
                        switch (t_over_trigger_length)
                        {
                            case 0: return "trigger";
                            case 1: return "Trigger";
                            case 2: return "TRigger";
                            case 3: return "TRIgger";
                            case 4: return "TRIGger";
                            case 5: return "TRIGGer";
                            case 6: return "TRIGGEr";
                            case 7: return "TRIGGER";
                            default: assert(false); return "error_str";
                        }
                    };
                    ImGui::TextColored(ImVec4(glm_lerp(1.0f, 1.0f,   trigger_lerp_val),
                                              glm_lerp(1.0f, 0.914f, trigger_lerp_val),
                                              glm_lerp(1.0f, 0.180f, trigger_lerp_val),
                                              glm_lerp(0.3f, 1.0f,   trigger_lerp_val)),
                                       "%s",
                                       k_trigger_str_fn(trigger_lerp_val));
                    break;
                }

                default:
                    assert(false);
                    break;
            }
        }

        ImGui::SeparatorText("Event queues");
        for (auto const& evq : anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                                   .anim_state_set_event_queues)
        {
            ImGui::Text("%s", evq.name.c_str());
        }
    }
    else
    {
        ImGui::Text("No working model animator assigned.");
    }
    ImGui::End();

    // Hitcapsule editor.
    ImGui::Begin("Animator action frame hitcapsule group set param editor");
    if (anim_frame_action::s_editor_state.working_model_animator != nullptr)
    {
        auto& hitcapsule_grp_set{ anim_frame_action::s_editor_state.working_model_animator
                                      ->get_anim_frame_action_data_handle()
                                      .hitcapsule_group_set };

        size_t cap_grp_idx{ 0 };
        size_t global_capsule_id_idx{ 0 };
        for (auto& cap_grp : hitcapsule_grp_set.get_hitcapsule_groups())
        {
            if (ImGui::CollapsingHeader(
                    ("Hitcapsule group #" + std::to_string(cap_grp_idx)).c_str(),
                    ImGuiTreeNodeFlags_DefaultOpen))
            {   // Gui for hitcapsule group.
                ImGui::BeginDisabled();

                bool cap_grp_enabled{ cap_grp.is_enabled() };
                ImGui::Checkbox(("Enabled##" + std::to_string(global_capsule_id_idx)).c_str(),
                                &cap_grp_enabled);

                int32_t cap_grp_type{ cap_grp.get_type() };
                ImGui::Combo(("Type##" + std::to_string(global_capsule_id_idx)).c_str(),
                             &cap_grp_type,
                             "Receive hurt\0Give hurt\0Send aggro signal\0");

                ImGui::EndDisabled();

                ImGui::SeparatorText("Capsules within group");

                size_t cap_idx{ 0 };
                for (auto& capsule : cap_grp.get_capsules())
                {
                    if (ImGui::TreeNodeEx(reinterpret_cast<void*>(global_capsule_id_idx),
                                          0,
                                          "group[%zu].capsules[%zu]",
                                          cap_grp_idx,
                                          cap_idx))
                    {   // Editing params for capsules.
                        if (ImGui::DragFloat3(
                                ("origin_a##hitcapsule_grp_set_hitcapsule_grp_hitcapsule" +
                                 std::to_string(global_capsule_id_idx))
                                    .c_str(),
                                capsule.origin_a.raw,
                                0.0125f))
                        {
                            glm_vec3_copy(capsule.origin_a.raw, capsule.calcd_origin_a);
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }

                        if (ImGui::DragFloat3(
                                ("origin_b##hitcapsule_grp_set_hitcapsule_grp_hitcapsule" +
                                 std::to_string(global_capsule_id_idx))
                                    .c_str(),
                                capsule.origin_b.raw,
                                0.0125f))
                        {
                            glm_vec3_copy(capsule.origin_b.raw, capsule.calcd_origin_b);
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }

                        if (ImGui::DragFloat(
                                ("radius##hitcapsule_grp_set_hitcapsule_grp_hitcapsule" +
                                 std::to_string(global_capsule_id_idx))
                                    .c_str(),
                                &capsule.radius,
                                0.0125f))
                        {
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }

                        ImGui::TreePop();
                    }

                    cap_idx++;
                    global_capsule_id_idx++;
                }
            }

            cap_grp_idx++;
        }
    }
    else
    {
        ImGui::Text("No working model animator assigned.");
    }
    ImGui::End();

    // Input handler.
    auto const& input_handler{ BT::service_finder::find_service<Input::Input_handler>() };

    // Animation timeline.
    ImGui::Begin("Animation timeline",
                 nullptr,
                 (anim_frame_action::s_editor_state.is_working_afa_dirty
                      ? ImGuiWindowFlags_UnsavedDocument
                      : 0));
    {
        // Fill out anim state names.
        static std::vector<std::string> s_anim_names_as_list;

        // Set animation clip idx to currently set selected anim state idx.
        if (s_current_animation_clip == -1 &&
            !anim_frame_action::s_editor_state.anim_state_name_to_idx_map.empty())
        {
            s_anim_names_as_list.clear();
            s_anim_names_as_list.reserve(
                anim_frame_action::s_editor_state.anim_state_name_to_idx_map.size());

            size_t new_clip_idx{ 0 };
            for (auto&& [anim_name, idx] : anim_frame_action::s_editor_state.anim_state_name_to_idx_map)
            {
                s_anim_names_as_list.emplace_back(anim_name);

                if (idx == anim_frame_action::s_editor_state.selected_anim_state_idx)
                {   // Set found idx.
                    s_current_animation_clip = new_clip_idx;
                }

                new_clip_idx++;
            }
        }

        // Listbox of anim state names.
        {
            ImVec2 canvas_size = ImGui::GetContentRegionAvail();

            ImGui::BeginDisabled(anim_frame_action::s_editor_state.is_working_afa_dirty);

            // Change selected anim idx in editor state.
            if (custom_imgui_listbox("anim_state_name_listbox",
                                     canvas_size.x * 0.3f,
                                     canvas_size.y,
                                     s_anim_names_as_list,
                                     s_current_animation_clip))
            {
                anim_frame_action::s_editor_state.selected_anim_state_idx =
                    anim_frame_action::s_editor_state.anim_state_name_to_idx_map.at(
                        s_anim_names_as_list[s_current_animation_clip]);
            }

            // Tooltip: cannot switch anim states while working AFA timeline is dirty.
            if (anim_frame_action::s_editor_state.is_working_afa_dirty &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {   // Set tooltip if disabled.
                ImGui::SetTooltip(
                    "Working timeline is dirty. Changing animation clip\n"
                    "is disabled until changes are saved or discarded.");
            }

            ImGui::EndDisabled();

            // For upcoming custom widget.
            ImGui::SameLine();
        }

        // Region cmd editing popup.
        struct Cmd_edit_data
        {
            using Control_command = anim_frame_action::Runtime_data_controls::Data::
                Animation_frame_action_timeline::Region::Control_command;
            bool not_been_accessed{ false };
            Control_command ctrl_cmd_copy;
            Control_command* write_ptr{ nullptr };
        };
        static Cmd_edit_data s_cmd_edit_popup_data;

        static ImVec2 s_edit_region_command_popup_pos;
        if (!anim_frame_action::s_editor_state.show_edit_region_command_popup &&
            s_cmd_edit_popup_data.write_ptr != nullptr)
        {
            if (s_cmd_edit_popup_data.not_been_accessed)
            {
                s_cmd_edit_popup_data.not_been_accessed = false;
                anim_frame_action::s_editor_state.show_edit_region_command_popup = true;
            }
            else
                s_cmd_edit_popup_data.write_ptr = nullptr;
        }
        if (anim_frame_action::s_editor_state.show_edit_region_command_popup)
        {
            ImGui::SetNextWindowPos(s_edit_region_command_popup_pos, ImGuiCond_Always);
            ImGui::Begin("Edit region command",
                         nullptr,
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize);

            // Cmd list.
            static auto const& k_cmd_docs{
                component_internal::Model_animator::get_control_command_codes_documentation()
            };
            // @TODO: use helper array version instead of combining bytes
            static auto const k_cmd_list_as_zero_term_str_fn = []() {
                size_t n{ 0 };
                for (auto const& cmd_doc : k_cmd_docs)
                    n += cmd_doc.cmd.name.size() + 1;  // +1 for \0

                std::string zts(n, '\0');
                size_t i{ 0 };
                for (auto const& cmd_doc : k_cmd_docs)
                {
                    for (auto cmd_str_char : cmd_doc.cmd.name)
                    {
                        zts.at(i) = cmd_str_char;
                        i++;
                    }
                    i++;  // +1 for \0
                }

                return zts;
            };
            static std::string const k_cmd_list_as_zero_term_str{
                k_cmd_list_as_zero_term_str_fn()
            };

            // Find cmd idx from string.
            int32_t cmd_idx{ -1 };
            size_t i{ 0 };
            for (auto const& cmd_doc : k_cmd_docs)
            {
                if (cmd_doc.cmd.name == s_cmd_edit_popup_data.ctrl_cmd_copy.cmd_name)
                {
                    cmd_idx = i;
                    break;
                }
                i++;
            }
            assert(cmd_idx >= 0);

            if (ImGui::Combo("Command", &cmd_idx, k_cmd_list_as_zero_term_str.c_str()))
            {   // Switch to selected cmd.
                s_cmd_edit_popup_data.ctrl_cmd_copy.cmd_name = k_cmd_docs[cmd_idx].cmd.name;
                s_cmd_edit_popup_data.ctrl_cmd_copy.argv.resize(k_cmd_docs[cmd_idx].argv.size());
            }

            // Separator.
            ImGui::SeparatorText(
                ("Arguments (" + std::to_string(k_cmd_docs[cmd_idx].argv.size()) + ")").c_str());

            // Fill in command args.
            assert(k_cmd_docs[cmd_idx].argv.size() ==
                   s_cmd_edit_popup_data.ctrl_cmd_copy.argv.size());
            for (size_t i = 0; i < k_cmd_docs[cmd_idx].argv.size(); i++)
            {
                auto const& cmd_arg{ k_cmd_docs[cmd_idx].argv[i] };
                auto& editing_cmd_arg{ s_cmd_edit_popup_data.ctrl_cmd_copy.argv[i] };

                // Use different editor depending on type (tho underlying is str).
                auto lbl_txt{ cmd_arg.name + ": " + cmd_arg.type };
                if (cmd_arg.type == "str")
                {
                    ImGui::InputText(lbl_txt.c_str(), &editing_cmd_arg);
                }
                else if (cmd_arg.type == "int")
                {
                    int32_t arg_val{ editing_cmd_arg.empty() ? 0 : std::stoi(editing_cmd_arg) };
                    if (ImGui::InputInt(lbl_txt.c_str(), &arg_val) || editing_cmd_arg.empty())
                        editing_cmd_arg = std::to_string(arg_val);
                }
                else if (cmd_arg.type == "float")
                {
                    float_t arg_val{ editing_cmd_arg.empty() ? 0 : std::stof(editing_cmd_arg) };
                    if (ImGui::InputFloat(lbl_txt.c_str(), &arg_val) || editing_cmd_arg.empty())
                        editing_cmd_arg = std::to_string(arg_val);
                }
                else if (cmd_arg.type == "bool")
                {
                    bool arg_val{ editing_cmd_arg == "1" };
                    ImGui::Checkbox(lbl_txt.c_str(), &arg_val);
                    editing_cmd_arg = (arg_val ? "1" : "0");
                }
                else if (cmd_arg.type == "vec3")
                {
                    vec3 arg_val = GLM_VEC3_ZERO_INIT;
                    if (!editing_cmd_arg.empty())
                    {
                        std::istringstream iss(editing_cmd_arg);
                        iss >> arg_val[0];
                        iss >> arg_val[1];
                        iss >> arg_val[2];
                    }

                    if (ImGui::InputFloat3(lbl_txt.c_str(), arg_val) || editing_cmd_arg.empty())
                    {
                        editing_cmd_arg = std::to_string(arg_val[0]) + " " +
                                          std::to_string(arg_val[1]) + " " +
                                          std::to_string(arg_val[2]);
                    }
                }
                else if (cmd_arg.type == "bone_vec3")
                {
                    std::string argv_bone = "";
                    vec3 argv_vec3 = GLM_VEC3_ZERO_INIT;
                    if (!editing_cmd_arg.empty())
                    {
                        std::istringstream iss(editing_cmd_arg);

                        size_t str_len;
                        iss >> str_len;

                        argv_bone =
                            editing_cmd_arg.substr(static_cast<size_t>(iss.tellg()) + 1, str_len);
                        iss.seekg(static_cast<size_t>(iss.tellg()) + 1 + str_len);

                        iss >> argv_vec3[0];
                        iss >> argv_vec3[1];
                        iss >> argv_vec3[2];
                    }

                    bool changed{ editing_cmd_arg.empty() };

                    ImGui::BeginDisabled(anim_frame_action::s_editor_state.show_edit_pos_gizmo);

                    static auto const k_trans_bone_space_to_world_space_fn = [](std::string const&
                                                                                    bone_name,
                                                                                vec3 in_out_vec3,
                                                                                bool const invert) {
                        // Move vec3 from bone space to world space.
                        std::vector<mat4s> joint_matrices;
                        anim_frame_action::s_editor_state.working_model_animator
                            ->get_anim_floored_frame_pose(SIMULATION_TIMER_PROFILE,
                                                          false,
                                                          joint_matrices);

                        mat4 my_trans_mat;

                        if (!bone_name.empty())
                        {
                            // Transform to bone.
                            glm_mat4_copy(
                                joint_matrices[anim_frame_action::s_editor_state
                                                   .working_model_animator->get_model_skin()
                                                   .joint_name_to_idx.at(bone_name)]
                                    .raw,
                                my_trans_mat);
                        }
                        else
                        {
                            // Offset by root bone.
                            auto const& root_bone_matrix{ joint_matrices[0] };

                            vec3 root_bone_position;
                            glm_vec3_copy(const_cast<float_t*>(root_bone_matrix.raw[3]),
                                        root_bone_position);

                            glm_translate_make(
                                my_trans_mat,
                                vec3{ root_bone_position[0], 0, root_bone_position[2] });
                        }

                        if (invert)
                            glm_mat4_inv(my_trans_mat, my_trans_mat);

                        glm_mat4_mulv3(my_trans_mat, in_out_vec3, 1.0f, in_out_vec3);
                    };

                    if (ImGui::Button(("use gimble for " + lbl_txt + "..").c_str()))
                    {
                        anim_frame_action::s_editor_state.show_edit_pos_gizmo = true;

                        glm_vec3_copy(argv_vec3, anim_frame_action::s_editor_state.gizmo_pos);

                        k_trans_bone_space_to_world_space_fn(
                            argv_bone,
                            anim_frame_action::s_editor_state.gizmo_pos,
                            false);

                        anim_frame_action::s_editor_state.gizmo_affecting_ptr_ref = &cmd_arg;
                    }

                    ImGui::EndDisabled();

                    if (anim_frame_action::s_editor_state.show_edit_pos_gizmo &&
                        anim_frame_action::s_editor_state.gizmo_affecting_ptr_ref == &cmd_arg)
                    {
                        bool close_gimble_mode{ false };

                        ImGui::SameLine();
                        if (ImGui::Button("confirm##gimble_position_for_bone_vec3"))
                        {
                            glm_vec3_copy(anim_frame_action::s_editor_state.gizmo_pos, argv_vec3);

                            k_trans_bone_space_to_world_space_fn(argv_bone, argv_vec3, true);

                            changed = true;
                            close_gimble_mode = true;
                        }

                        ImGui::SameLine();
                        if (ImGui::Button("cancel##gimble_position_for_bone_vec3"))
                            close_gimble_mode = true;

                        if (close_gimble_mode)
                        {
                            anim_frame_action::s_editor_state.show_edit_pos_gizmo = false;
                            anim_frame_action::s_editor_state.gizmo_affecting_ptr_ref = nullptr;
                        }
                    }

                    ImGui::BeginDisabled(anim_frame_action::s_editor_state.show_edit_pos_gizmo);

                    changed |= ImGui::InputText((lbl_txt + " (bone)").c_str(), &argv_bone);
                    if (!argv_bone.empty())
                    {
                        auto const& joint_name_to_idx{ anim_frame_action::s_editor_state.working_model_animator->get_model_skin().joint_name_to_idx };
                        bool const found{ joint_name_to_idx.find(argv_bone) != joint_name_to_idx.end() };

                        if (!found)
                        {
                            std::vector<std::string> poss_options;
                            poss_options.reserve(joint_name_to_idx.size());
                            for (auto const& [key, _] : joint_name_to_idx)
                                poss_options.emplace_back(key);

                            // Filter out bone names.
                            std::vector<size_t> keep_idxs;
                            keep_idxs.reserve(joint_name_to_idx.size());
                            for (size_t i = 0; i < joint_name_to_idx.size(); i++)
                                keep_idxs.emplace_back(i);
                            for (size_t i = 0; i < argv_bone.size(); i++)
                            {
                                for (int32_t j = keep_idxs.size() - 1; j >= 0; j--)
                                {
                                    size_t keep_idx{ keep_idxs[j] };
                                    if (std::tolower((unsigned char)poss_options[keep_idx][i]) !=
                                        std::tolower((unsigned char)argv_bone[i]))
                                    {
                                        keep_idxs.erase(keep_idxs.begin() + j);
                                    }
                                }
                            }
                            if (keep_idxs.empty())  // show everything if nothing left
                                for (size_t i = 0; i < joint_name_to_idx.size(); i++)
                                    keep_idxs.emplace_back(i);

                            // Make out to string.
                            std::ostringstream poss_options_ss;
                            for (size_t keep_idx : keep_idxs)
                            {
                                auto const& str{ poss_options[keep_idx] };
                                poss_options_ss << str << "\n";
                            }

                            ImGui::TextColored(ImVec4(1, 0, 0, 1),
                                               "INVALID BONE NAME. Possible options:\n%s",
                                               poss_options_ss.str().c_str());
                        }
                    }

                    changed |= ImGui::InputFloat3((lbl_txt + " (vec3)").c_str(), argv_vec3);

                    ImGui::EndDisabled();

                    if (changed)
                    {
                        editing_cmd_arg = std::to_string(argv_bone.size()) + " " + argv_bone + " " +
                                          std::to_string(argv_vec3[0]) + " " +
                                          std::to_string(argv_vec3[1]) + " " +
                                          std::to_string(argv_vec3[2]);
                    }
                }
                else
                {
                    throw std::runtime_error("Unknown type.");
                }
            }

            // Confirm/Cancel buttons.
            ImGui::Separator();

            bool const disable_exit_window{ anim_frame_action::s_editor_state.show_edit_pos_gizmo };
            ImGui::BeginDisabled(disable_exit_window);

            if (ImGui::Button("Confirm") ||
                (!disable_exit_window &&
                 input_handler.get_keyboard_key_state(BT_KEY_ENTER).pressed))
            {   // Submit rename.
                *s_cmd_edit_popup_data.write_ptr = s_cmd_edit_popup_data.ctrl_cmd_copy;

                anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                s_regions_need_sorted = true;

                anim_frame_action::s_editor_state.show_edit_region_command_popup = false;
            }

            ImGui::SameLine();

            if (ImGui::Button("Cancel") ||
                (!disable_exit_window &&
                 input_handler.get_keyboard_key_state(BT_KEY_ESCAPE).pressed))
            {   // Cancel!!!
                anim_frame_action::s_editor_state.show_edit_region_command_popup = false;
            }

            ImGui::EndDisabled();

            ImGui::Text("%s", "Press <Enter> to confirm rename or <Esc> to cancel.");

            ImGui::End();
        }

        // BT sequencer widget.
        ImGui::BeginChild("BT_sequencer");
        if (anim_frame_action::s_editor_state.anim_state_name_to_idx_map.empty())
        {
            ImGui::SetWindowFontScale(5.0f);

            // Just show empty message.
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(209/256.0, 186/256.0, 73/256.0, 1));
            ImGui::TextWrapped("Selected model \"%s\" does not contain any animations.",
                               s_all_afa_names[s_selected_afa_idx].c_str());
            ImGui::PopStyleColor();
        }
        else
        {
            ImGui::SetWindowFontScale(1.0f);

            // Sequencer controls.
            static int32_t s_current_frame = 0;
            static int32_t s_final_frame = 60;

            ImGui::PushItemWidth(130);

            ImGui::Text(
                "Displaying frame %zu/%d\n"
                "root_motion_velo   (%.3f, %.3f, %.3f)\n"
                "root_bone_position (%.3f, %.3f, %.3f)  //< NOTE: Y is zero'd out for root motion\n"
                "%.2f FPS",
                anim_frame_action::s_editor_state.anim_current_frame,
                s_final_frame,
                anim_frame_action::s_editor_state.anim_current_frame_root_motion_delta_pos[0],
                anim_frame_action::s_editor_state.anim_current_frame_root_motion_delta_pos[1],
                anim_frame_action::s_editor_state.anim_current_frame_root_motion_delta_pos[2],
                anim_frame_action::s_editor_state.anim_current_frame_root_bone_pos[0],
                anim_frame_action::s_editor_state.anim_current_frame_root_bone_pos[1],
                anim_frame_action::s_editor_state.anim_current_frame_root_bone_pos[2],
                k_skeletal_anim_frames_per_second);

            // Play animation looped using selected frame.
            {
                static bool s_play_anim_looped{ false };
                static float_t s_delta_time_accum{ 0 };

                if (s_play_anim_looped)
                {
                    constexpr float_t k_tick_time{ 1.0f / k_skeletal_anim_frames_per_second };
                    if (s_delta_time_accum >= k_tick_time)
                    {
                        s_delta_time_accum -= k_tick_time;

                        s_current_frame++;
                        if (s_current_frame > s_final_frame)
                            s_current_frame = 0;
                    }

                    s_delta_time_accum += delta_time;
                }
                else
                    s_delta_time_accum = 0;

                ImGui::InputInt("Selected Frame", &s_current_frame);
                ImGui::SameLine();
                ImGui::Checkbox("play anim looped", &s_play_anim_looped);
            }

            ImGui::PopItemWidth();






            ////////////////////////////////////////////////////////////////////////////////////////





            auto& afa_timeline_regions{
                anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                    .anim_frame_action_timelines[anim_frame_action::s_editor_state
                                                     .selected_action_timeline_idx]
                    .regions
            };

            static vec2s s_timeline_cell_size{ 16.0f, 24.0f };

            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            ImVec2 canvas_pos = ImGui::GetCursorScreenPos();      // ImDrawList API uses screen coordinates!
            ImVec2 canvas_size = ImGui::GetContentRegionAvail();  // Resize canvas to what's available.

            static float_t s_sequencer_x_offset{ 0.0f };
            static float_t s_sequencer_y_offset{ 0.0f };

            // Clip rects.
            ImVec2 cr_timeline_min{ canvas_pos };
            ImVec2 cr_timeline_max{ canvas_pos.x + canvas_size.x,
                                    canvas_pos.y + canvas_size.y };

            constexpr int32_t k_top_measuring_region_height{ 20 };

            // Sequencer timeline.
            ImGui::PushClipRect(cr_timeline_min, cr_timeline_max, true);
            {   // Draw bg.
                draw_list->AddRectFilled(cr_timeline_min, cr_timeline_max, 0xFF2D2D2D);

                // Get input for scrolling.
                static size_t s_last_scroll_event{ 0 };
                double_t scroll_xoffset{ 0 };
                double_t scroll_yoffset{ 0 };

                if (auto const& scroll_state = input_handler.get_scroll_state();
                    s_last_scroll_event != scroll_state.last_event_tick)
                {
                    s_last_scroll_event = scroll_state.last_event_tick;
                    scroll_xoffset = scroll_state.xoffset;
                    scroll_yoffset = scroll_state.yoffset;
                }

                if (ImGui::IsWindowHovered() &&
                    ImGui::IsMouseHoveringRect(cr_timeline_min,
                                               cr_timeline_max))
                {   // Scrolling behavior.
                    (input_handler.get_keyboard_key_state(BT_KEY_LEFT_SHIFT).pressed
                         ? s_sequencer_x_offset
                         : s_sequencer_y_offset) += scroll_yoffset * 40.0f;

                    s_sequencer_x_offset += scroll_xoffset * 40.0f;
                }

                constexpr size_t k_num_timeline_rows{ 100 };
                for (size_t i = 0; i < k_num_timeline_rows; i++)
                {
                    vec2s y_top_btm;
                    {
                        y_top_btm.s = (cr_timeline_min.y + s_sequencer_y_offset + k_top_measuring_region_height + 2 + (s_timeline_cell_size.y * i));
                        y_top_btm.t = (y_top_btm.s + s_timeline_cell_size.y);
                    }

                    if (i % 2 == 1)
                    {   // Draw bg for odd rows.
                        draw_list->AddRectFilled(ImVec2{ cr_timeline_min.x, y_top_btm.s },
                                                 ImVec2{ cr_timeline_max.x, y_top_btm.t },
                                                 0x11DDDDDD);
                    }

                    if (i == 0)
                    {   // Draw above line.
                        draw_list->AddLine(ImVec2{ cr_timeline_min.x, y_top_btm.s },
                                           ImVec2{ cr_timeline_max.x, y_top_btm.s },
                                           0x99DDDDDD);
                    }

                    if (i == k_num_timeline_rows - 1)
                    {   // Draw below line.
                        draw_list->AddLine(ImVec2{ cr_timeline_min.x, y_top_btm.t },
                                           ImVec2{ cr_timeline_max.x, y_top_btm.t },
                                           0x99DDDDDD);
                    }
                }

                // Region selecting.
                struct Region_selecting
                {
                    enum Select_state
                    {
                        UNSELECTED,
                        SELECTED,
                        LEFT_DRAG,
                        WHOLE_DRAG,
                        RIGHT_DRAG,
                    };
                    Select_state sel_state{ Select_state::UNSELECTED };
                    using Region = anim_frame_action::Runtime_data_controls::Data::
                        Animation_frame_action_timeline::Region;
                    std::vector<Region*> sel_regs;
                    float_t drag_x_amount{ 0.0f };
                    float_t drag_y_amount{ 0.0f };
                    bool prev_lmb_pressed{ false };
                    bool prev_rmb_pressed{ false };
                    bool prev_del_pressed{ false };
                    bool prev_a_pressed{ false };
                    bool prev_c_pressed{ false };
                    bool prev_v_pressed{ false };
                    Input::Cursor_pos_state prev_cursor_state;

                    std::vector<Region> copied_regions;
                    std::string copied_regions_id;  // just a way to see that the copy has happened.
                };
                static Region_selecting s_reg_sel;

                // Selecting inputs.
                bool cur_lmb_pressed{
                    input_handler.get_mouse_button_state(BT_MOUSE_BUTTON_LEFT).pressed
                };
                bool on_lmb_press{ cur_lmb_pressed && !s_reg_sel.prev_lmb_pressed };
                bool on_lmb_release{ !cur_lmb_pressed && s_reg_sel.prev_lmb_pressed };
                s_reg_sel.prev_lmb_pressed = cur_lmb_pressed;

                bool cur_rmb_pressed{
                    input_handler.get_mouse_button_state(BT_MOUSE_BUTTON_RIGHT).pressed
                };
                bool on_rmb_press{ cur_rmb_pressed && !s_reg_sel.prev_rmb_pressed };
                bool on_rmb_release{ !cur_rmb_pressed && s_reg_sel.prev_rmb_pressed };
                s_reg_sel.prev_rmb_pressed = cur_rmb_pressed;

                bool cur_del_pressed{ input_handler.get_keyboard_key_state(BT_KEY_DELETE).pressed ||
                                      input_handler.get_keyboard_key_state(BT_KEY_X).pressed };
                bool on_del_press{ cur_del_pressed && !s_reg_sel.prev_del_pressed };
                s_reg_sel.prev_del_pressed = cur_del_pressed;

                bool cur_a_pressed{ input_handler.get_keyboard_key_state(BT_KEY_A).pressed };
                bool on_a_press{ cur_a_pressed && !s_reg_sel.prev_a_pressed };
                s_reg_sel.prev_a_pressed = cur_a_pressed;

                bool cur_c_pressed{ input_handler.get_keyboard_key_state(BT_KEY_C).pressed };
                bool on_c_press{ cur_c_pressed && !s_reg_sel.prev_c_pressed };
                s_reg_sel.prev_c_pressed = cur_c_pressed;

                bool cur_v_pressed{ input_handler.get_keyboard_key_state(BT_KEY_V).pressed };
                bool on_v_press{ cur_v_pressed && !s_reg_sel.prev_v_pressed };
                s_reg_sel.prev_v_pressed = cur_v_pressed;

                bool cur_shift_pressed{
                    input_handler.get_keyboard_key_state(BT_KEY_LEFT_SHIFT).pressed ||
                    input_handler.get_keyboard_key_state(BT_KEY_RIGHT_SHIFT).pressed
                };

                bool cur_ctrl_pressed{
                #if defined(__APPLE__)
                    // Apple being like "oh we're so special and amazing!" but the only thing I eat
                    // is my wife's peach.  -Thea 2026/09/19
                    input_handler.get_keyboard_key_state(BT_KEY_LEFT_SUPER).pressed ||
                    input_handler.get_keyboard_key_state(BT_KEY_RIGHT_SUPER).pressed
                #else
                    input_handler.get_keyboard_key_state(BT_KEY_LEFT_CONTROL).pressed ||
                    input_handler.get_keyboard_key_state(BT_KEY_RIGHT_CONTROL).pressed
                #endif // defined(__APPLE__)
                };

                Input::Cursor_pos_state cursor_delta;
                {
                    auto cursor_state{ input_handler.get_cursor_pos_state() };
                    cursor_delta.xpos = (cursor_state.xpos - s_reg_sel.prev_cursor_state.xpos);
                    cursor_delta.ypos = (cursor_state.ypos - s_reg_sel.prev_cursor_state.ypos);

                    if (!cursor_state.valid || !s_reg_sel.prev_cursor_state.valid)
                    {
                        cursor_delta.xpos = 0;
                        cursor_delta.ypos = 0;
                    }

                    s_reg_sel.prev_cursor_state = cursor_state;
                }

                if (!s_reg_sel.sel_regs.empty())
                {
                    if (s_reg_sel.sel_state == Region_selecting::LEFT_DRAG ||
                        s_reg_sel.sel_state == Region_selecting::WHOLE_DRAG ||
                        s_reg_sel.sel_state == Region_selecting::RIGHT_DRAG)
                    {   // Drag region (horizontal).
                        s_reg_sel.drag_x_amount += cursor_delta.xpos;
                        while (abs(s_reg_sel.drag_x_amount) > s_timeline_cell_size.x * 0.5f)
                        {   // Modulate dragged amount and apply to dragging region.
                            int32_t drag_sign{ static_cast<int32_t>(
                                glm_signf(s_reg_sel.drag_x_amount)) };
                            s_reg_sel.drag_x_amount -= (s_timeline_cell_size.x * drag_sign);

                            bool left_side_drag{ false };
                            if (s_reg_sel.sel_state == Region_selecting::LEFT_DRAG ||
                                s_reg_sel.sel_state == Region_selecting::WHOLE_DRAG)
                            {   // Left side drag.
                                for (auto* sel_reg : s_reg_sel.sel_regs)
                                    sel_reg->start_frame += drag_sign;
                                left_side_drag = true;
                            }
                            if (s_reg_sel.sel_state == Region_selecting::RIGHT_DRAG ||
                                s_reg_sel.sel_state == Region_selecting::WHOLE_DRAG)
                            {   // Right side drag.
                                for (auto* sel_reg : s_reg_sel.sel_regs)
                                    sel_reg->end_frame += drag_sign;
                                left_side_drag = false;
                            }

                            // Check for overlap issue/error after all drag operations.
                            if (left_side_drag)
                            {
                                for (auto* sel_reg : s_reg_sel.sel_regs)
                                {
                                    sel_reg->start_frame =
                                        glm_min(sel_reg->start_frame, sel_reg->end_frame - 1);
                                }
                            }
                            else
                            {
                                for (auto* sel_reg : s_reg_sel.sel_regs)
                                {
                                    sel_reg->end_frame =
                                        glm_max(sel_reg->start_frame + 1, sel_reg->end_frame);
                                }
                            }

                            // Mark working timeline as dirty.
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }
                    }

                    if (s_reg_sel.sel_state == Region_selecting::WHOLE_DRAG)
                    {   // Drag region (vertical).
                        s_reg_sel.drag_y_amount += cursor_delta.ypos;
                        while (abs(s_reg_sel.drag_y_amount) > s_timeline_cell_size.y * 0.5f)
                        {   // Modulate dragged amount and apply to dragging region.
                            int32_t drag_sign{
                                static_cast<int32_t>(glm_signf(s_reg_sel.drag_y_amount)) };
                            s_reg_sel.drag_y_amount -= (s_timeline_cell_size.y * drag_sign);

                            // Move row depending on drag direction.
                            for (auto* sel_reg : s_reg_sel.sel_regs)
                                sel_reg->row_idx += drag_sign;

                            // Mark working timeline as dirty.
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }
                    }

                    if (on_lmb_release)
                    {   // Release drag.
                        s_reg_sel.sel_state = Region_selecting::SELECTED;
                    }
                }

                // Detect whether cursor is over empty area on timeline.
                bool const is_hovering_over_timeline{
                    ImGui::IsWindowHovered() &&
                    ImGui::IsMouseHoveringRect(ImVec2(cr_timeline_min.x, cr_timeline_min.y + glm_max(0, s_sequencer_y_offset) + k_top_measuring_region_height + 2),
                                               ImVec2(cr_timeline_max.x, glm_min(cr_timeline_max.y, cr_timeline_min.y + s_sequencer_y_offset + k_top_measuring_region_height + 2 + (s_timeline_cell_size.y * k_num_timeline_rows)))) };
                bool is_hovering_over_timeline_region{ false };  // Check in upcoming block.


                using Region = anim_frame_action::Runtime_data_controls::Data::
                    Animation_frame_action_timeline::Region;

                static auto const k_draw_region_fn = [](Region& region,
                                                        bool const is_region_selectable,
                                                        ImVec2 const cr_timeline_min,
                                                        ImVec2 const cr_timeline_max,
                                                        ImU32 const active_bg_col,
                                                        ImU32 const inactive_bg_col,
                                                        ImDrawList* draw_list,
                                                        bool const is_hovering_over_timeline,
                                                        bool const on_lmb_press,
                                                        bool const on_rmb_press,
                                                        bool const cur_shift_pressed,
                                                        bool& is_hovering_over_timeline_region) {
                    // Check that the sequencer current frame has this region active.
                    bool is_active_this_frame{ s_current_frame >= region.start_frame &&
                                               s_current_frame < region.end_frame };

                    // Draw bars for regions.
                    vec2s region_bar_top_bottom{
                        cr_timeline_min.y + s_sequencer_y_offset + k_top_measuring_region_height + 2 + (s_timeline_cell_size.y * region.row_idx) + 1,
                        cr_timeline_min.y + s_sequencer_y_offset + k_top_measuring_region_height + 2 + (s_timeline_cell_size.y * (region.row_idx + 1)) - 1 };
                    ImVec2 p_min{ cr_timeline_min.x + s_sequencer_x_offset + (region.start_frame * s_timeline_cell_size.x) + 1, region_bar_top_bottom.s };
                    ImVec2 p_max{ cr_timeline_min.x + s_sequencer_x_offset + (region.end_frame * s_timeline_cell_size.x) - 1, region_bar_top_bottom.t };
                    draw_list->AddRectFilled(
                        p_min,
                        p_max,
                        (is_active_this_frame ? active_bg_col : inactive_bg_col),
                        4.0f);

                    // Helper funcs for regions.
                    auto const check_is_selected_region_fn = [](Region const& region) {
                        for (auto* sel_reg : s_reg_sel.sel_regs)
                            if (&region == sel_reg)
                            {
                                return true;
                            }
                        return false;
                    };

                    auto const single_select_region_fn =
                        [&check_is_selected_region_fn](Region& region, bool shift_pressed) {
                            bool const is_selected_region{ check_is_selected_region_fn(region) };
                            if (is_selected_region)
                            {
                                if (shift_pressed)
                                    s_reg_sel.sel_regs.erase(std::remove(s_reg_sel.sel_regs.begin(),
                                                                         s_reg_sel.sel_regs.end(),
                                                                         &region),
                                                             s_reg_sel.sel_regs.end());
                            }
                            else
                            {
                                if (!shift_pressed)
                                    s_reg_sel.sel_regs.clear();
                                s_reg_sel.sel_regs.emplace_back(&region);
                            }
                        };

                    // Region seletected outline.
                    bool const is_selected_region{ check_is_selected_region_fn(region) };
                    if (is_region_selectable)
                        draw_list->AddRect(p_min,
                                           p_max,
                                           (is_selected_region ? 0xFF3176F5 : 0x77FFFFFF),
                                           4.0f,
                                           0,
                                           (is_selected_region ? 4.0f : 2.0f));

                    if (is_selected_region && !is_region_selectable)
                        throw std::runtime_error("something that shouldntve happened happened");

                    // Draw text inside bar.
                    std::stringstream complete_cmd;
                    complete_cmd << region.ctrl_cmd.cmd_name << "(";

                    bool first{ true };
                    for (auto const& a : region.ctrl_cmd.argv)
                    {
                        complete_cmd << (first ? "" : ", ") << a;
                        first = false;
                    }
                    complete_cmd << ")";

                    constexpr ImVec2 k_cmd_txt_padding{ 4, 4 };
                    draw_list->AddText(
                        ImVec2(p_min.x + k_cmd_txt_padding.x, p_min.y + k_cmd_txt_padding.y),
                        0xFFCCCCCC,
                        complete_cmd.str().c_str());

                    // Everything below is selecting stuff, so exit early if unselectable.
                    if (!is_region_selectable)
                        return;

                    // Open the cmd editing popup.
                    bool open_cmd_edit_popup{ false };

                    // Adjustment handles.
                    constexpr int32_t k_side_handle_size{ 4 };
                    if (ImGui::IsWindowHovered() &&
                        is_hovering_over_timeline &&
                        ImGui::IsMouseHoveringRect(p_min,
                                                   ImVec2(p_min.x + k_side_handle_size, p_max.y)))
                    {   // Left side.
                        is_hovering_over_timeline_region = true;
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        if (on_lmb_press)
                        {
                            s_reg_sel.sel_state = Region_selecting::LEFT_DRAG;
                            single_select_region_fn(region, cur_shift_pressed);
                            s_reg_sel.drag_x_amount = 0.0f;
                        }
                        else if (on_rmb_press)
                        {
                            open_cmd_edit_popup = true;
                        }
                    }
                    else if (ImGui::IsWindowHovered() &&
                             is_hovering_over_timeline &&
                             ImGui::IsMouseHoveringRect(ImVec2(p_min.x + k_side_handle_size, p_min.y),
                                                        ImVec2(p_max.x - k_side_handle_size, p_max.y)))
                    {   // Move region.
                        is_hovering_over_timeline_region = true;
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                        if (on_lmb_press)
                        {
                            s_reg_sel.sel_state = Region_selecting::WHOLE_DRAG;
                            single_select_region_fn(region, cur_shift_pressed);
                            s_reg_sel.drag_x_amount = 0.0f;
                            s_reg_sel.drag_y_amount = 0.0f;
                        }
                        else if (on_rmb_press)
                        {
                            open_cmd_edit_popup = true;
                        }
                    }
                    else if (ImGui::IsWindowHovered() &&
                             is_hovering_over_timeline &&
                             ImGui::IsMouseHoveringRect(ImVec2(p_max.x - k_side_handle_size, p_min.y),
                                                        ImVec2(p_max)))
                    {   // Right side.
                        is_hovering_over_timeline_region = true;
                        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        if (on_lmb_press)
                        {
                            s_reg_sel.sel_state = Region_selecting::RIGHT_DRAG;
                            single_select_region_fn(region, cur_shift_pressed);
                            s_reg_sel.drag_x_amount = 0.0f;
                        }
                        else if (on_rmb_press)
                        {
                            open_cmd_edit_popup = true;
                        }
                    }

                    // Open cmd edit popup (cont.)
                    if (open_cmd_edit_popup)
                    {
                        // Setting this val triggers opening edit popup.
                        s_cmd_edit_popup_data.not_been_accessed = true;
                        s_cmd_edit_popup_data.ctrl_cmd_copy = region.ctrl_cmd;
                        s_cmd_edit_popup_data.write_ptr = &region.ctrl_cmd;
                        s_edit_region_command_popup_pos = ImGui::GetIO().MousePos;
                        anim_frame_action::s_editor_state.show_edit_pos_gizmo = false;
                    }
                };

                if (anim_frame_action::s_editor_state.selected_action_base_timeline_idx != -1)
                {
                    auto const& base_state_afa_timeline_regions{
                        anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                            .anim_frame_action_timelines[anim_frame_action::s_editor_state
                                                             .selected_action_base_timeline_idx]
                            .regions
                    };

                    for (auto const& region : base_state_afa_timeline_regions)
                    {
                        bool _;
                        k_draw_region_fn(
                            const_cast<Region&>(region),
                            false,
                            cr_timeline_min,
                            cr_timeline_max,
                            ImGui::ColorConvertFloat4ToU32(ImVec4(0.0186, 0.620, 0.530, 0.4)),
                            ImGui::ColorConvertFloat4ToU32(ImVec4(0.340, 0.680, 0.623, 0.2)),
                            draw_list,
                            false,
                            false,
                            false,
                            false,
                            _);
                    }
                }

                for (auto& region : afa_timeline_regions)
                {
                    k_draw_region_fn(
                        region,
                        true,
                        cr_timeline_min,
                        cr_timeline_max,
                        ImGui::ColorConvertFloat4ToU32(ImVec4(0.130, 0.720, 0.336, 0.6)),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(0.370, 0.660, 0.471, 0.4)),
                        draw_list,
                        is_hovering_over_timeline,
                        on_lmb_press,
                        on_rmb_press,
                        cur_shift_pressed,
                        is_hovering_over_timeline_region);
                }

                bool const is_hovering_over_timeline_outside_row_idx_bounds_is_ok{
                    ImGui::IsWindowHovered() &&
                    ImGui::IsMouseHoveringRect(
                        ImVec2(cr_timeline_min.x,
                               cr_timeline_min.y + k_top_measuring_region_height + 2),
                        ImVec2(cr_timeline_max.x, cr_timeline_max.y))
                };

                if (!is_hovering_over_timeline_region && on_lmb_press &&
                    (!cur_shift_pressed || !is_hovering_over_timeline_outside_row_idx_bounds_is_ok))
                {   // Deselect selected region(s).
                    s_reg_sel.sel_state = Region_selecting::UNSELECTED;
                    s_reg_sel.sel_regs.clear();
                }

                // Add selections with a box select.
                static bool s_cur_making_box_select{ false };
                static ImVec2 s_box_select_begin;
                static ImVec2 s_box_select_end;

                if (is_hovering_over_timeline_outside_row_idx_bounds_is_ok &&
                    !is_hovering_over_timeline_region && on_lmb_press)
                {
                    s_cur_making_box_select = true;
                    s_box_select_begin = s_box_select_end = ImGui::GetIO().MousePos;

                    // @NOTE: selecting is always additive and if shift isn't held then the
                    //        selection will get removed earlier in the
                    //        `s_reg_sel.sel_regs.clear();` line.
                }

                if (s_cur_making_box_select)
                {
                    s_box_select_end = ImGui::GetIO().MousePos;

                    draw_list->AddRectFilled(
                        s_box_select_begin,
                        s_box_select_end,
                        ImGui::ColorConvertFloat4ToU32(ImVec4(0.75, 0.75, 0.75, 0.2)));
                    draw_list->AddRect(
                        s_box_select_begin,
                        s_box_select_end,
                        ImGui::ColorConvertFloat4ToU32(ImVec4(0.75, 0.75, 0.75, 0.5)));

                    if (on_lmb_release)
                    {
                        s_cur_making_box_select = false;

                        // Convert selection to selected cells.
                        ivec2s select_min;
                        ivec2s select_max;
                        {
                            ImVec2 select_min_f{ s_box_select_begin };
                            ImVec2 select_max_f{ s_box_select_end };

                            select_min_f.x -= cr_timeline_min.x + s_sequencer_x_offset;
                            select_max_f.x -= cr_timeline_min.x + s_sequencer_x_offset;
                            select_min_f.y -= cr_timeline_min.y + s_sequencer_y_offset + k_top_measuring_region_height + 2;
                            select_max_f.y -= cr_timeline_min.y + s_sequencer_y_offset + k_top_measuring_region_height + 2;

                            select_min_f.x /= s_timeline_cell_size.x;
                            select_max_f.x /= s_timeline_cell_size.x;
                            select_min_f.y /= s_timeline_cell_size.y;
                            select_max_f.y /= s_timeline_cell_size.y;

                            select_min.x = glm_max(0, glm_min(select_min_f.x, select_max_f.x));
                            select_min.y = glm_max(0, glm_min(select_min_f.y, select_max_f.y));
                            select_max.x = glm_max(0, glm_max(select_min_f.x, select_max_f.x));
                            select_max.y = glm_max(0, glm_max(select_min_f.y, select_max_f.y));
                        }

                        // Add on selections in box select.
                        for (auto& region : afa_timeline_regions)
                        {
                            // Skip if region is already selected.
                            {
                                bool already_selected{ false };
                                for (auto const* sel_reg : s_reg_sel.sel_regs)
                                {
                                    if (&region == sel_reg)
                                    {
                                        already_selected = true;
                                        break;
                                    }
                                }
                                if (already_selected)
                                    continue;
                            }

                            // Skip if region isn't within box select.
                            {
                                if (region.end_frame < select_min.x ||
                                    region.start_frame > select_max.x ||
                                    region.row_idx < select_min.y || region.row_idx > select_max.y)
                                    continue;
                            }

                            // Add!
                            s_reg_sel.sel_regs.emplace_back(&region);
                        }

                        // Mark that selected state is selected.
                        if (s_reg_sel.sel_state == Region_selecting::UNSELECTED &&
                            !s_reg_sel.sel_regs.empty())
                            s_reg_sel.sel_state = Region_selecting::SELECTED;
                    }
                }

                // Draw measuring region bg.
                draw_list->AddRectFilled(cr_timeline_min, ImVec2(cr_timeline_max.x, cr_timeline_min.y + k_top_measuring_region_height + 2), 0x99000000);

                // Draw measuring lines and numbers.
                constexpr int32_t k_frame_start{ 0 };
                s_final_frame =
                    anim_frame_action::s_editor_state.selected_anim_num_frames;

                for (int32_t i = k_frame_start; i <= s_final_frame; i++)
                {
                    float_t line_x{ cr_timeline_min.x + s_sequencer_x_offset + (i * s_timeline_cell_size.x) };

                    // Draw top measuring line.
                    constexpr std::array<float_t, 10> k_baseline_heights{
                        0, 15, 15, 15, 15,
                        10, 15, 15, 15, 15,
                    };
                    draw_list->AddLine(ImVec2(line_x, cr_timeline_min.y + k_baseline_heights[i % 10]),
                                       ImVec2(line_x, cr_timeline_min.y + k_top_measuring_region_height),
                                       0xFFFFFFFF);

                    if (i == k_frame_start || i == s_final_frame)
                    {   // Draw full height start-end lines.
                        draw_list->AddLine(ImVec2(line_x, cr_timeline_min.y + k_top_measuring_region_height),
                                           ImVec2(line_x, cr_timeline_max.y),
                                           0x77DDDDDD);
                    }

                    if (i % 10 == 0)
                    {   // Draw 10s benchmark number.
                        auto number_label{ std::to_string(i) };
                        // @TODO: Fix the offset. Look into how it's done in `imgui_renderer.cpp` and stuff.
                        draw_list->AddText(ImVec2(cr_timeline_min.x
                                                  + s_sequencer_x_offset
                                                  + (i * s_timeline_cell_size.x)
                                                  + 4,
                                                  cr_timeline_min.y + 0),
                                           0xFFFFFFFF,
                                           number_label.c_str());
                    }
                }

                {   // Draw current frame line.
                    auto cur_frame_str{ std::to_string(s_current_frame) };
                    float_t cur_frame_line_x{ cr_timeline_min.x + s_sequencer_x_offset + (s_current_frame * s_timeline_cell_size.x) };

                    draw_list->AddLine(ImVec2(cur_frame_line_x, cr_timeline_min.y + 0),
                                       ImVec2(cur_frame_line_x, cr_timeline_max.y),
                                       0xFF7A50FA,
                                       2.0f);
                    draw_list->AddRectFilled(ImVec2(cur_frame_line_x, cr_timeline_min.y + 0),
                                             ImVec2(cur_frame_line_x + 4 + ImGui::CalcTextSize(cur_frame_str.c_str()).x + 4, cr_timeline_min.y + k_top_measuring_region_height),
                                             0xFF7A50FA);
                    draw_list->AddText(ImVec2(cur_frame_line_x + 4, cr_timeline_min.y + 2),
                                       0xFFFFFFFF,
                                       cur_frame_str.c_str());
                }

                // For click-n-drag.
                static bool s_move_current_frame_to_mouse_active{ false };
                if (on_lmb_release)
                    s_move_current_frame_to_mouse_active = false;

                if (!cur_lmb_pressed &&
                    on_del_press &&
                    s_reg_sel.sel_state == Region_selecting::SELECTED)
                {   // Delete selected region.
                    assert(!s_reg_sel.sel_regs.empty());

                    std::vector<uint32_t> deleting_indexes;
                    deleting_indexes.reserve(s_reg_sel.sel_regs.size());

                    for (auto* sel_reg : s_reg_sel.sel_regs)
                        for (size_t i = afa_timeline_regions.size() - 1;; i--)
                        {
                            if (&afa_timeline_regions[i] == sel_reg)
                            {   // Found the one to delete.
                                // @NOTE: deleting is deferred to not disturb pointers.
                                deleting_indexes.emplace_back(i);
                                break;
                            }
                            if (i == 0)
                            {   // Searching failed. Abort/exit.
                                BT_ERROR("Delete selected region searching failed.");
                                assert(false);
                                break;
                            }
                        }

                    std::sort(deleting_indexes.begin(), deleting_indexes.end());
                    for (auto it = deleting_indexes.rbegin(); it != deleting_indexes.rend(); it++)
                    {
                        auto deleting_idx{ *it };
                        afa_timeline_regions.erase(afa_timeline_regions.begin() + deleting_idx);
                    }

                    // Clear selection state.
                    // (Do this right after to prevent stale pointer issues)
                    s_reg_sel.sel_state = Region_selecting::UNSELECTED;
                    s_reg_sel.sel_regs.clear();

                    // Mark working timeline as dirty.
                    anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                    s_regions_need_sorted = true;
                }
                else if ((s_move_current_frame_to_mouse_active && cur_lmb_pressed) ||
                         (on_lmb_press && ImGui::IsWindowHovered() &&
                          ImGui::IsMouseHoveringRect(
                              ImVec2(cr_timeline_min),
                              ImVec2(cr_timeline_max.x,
                                     cr_timeline_min.y + k_top_measuring_region_height + 2))))
                {   // Move current frame to mouse.
                    s_move_current_frame_to_mouse_active = true;
                    float_t zoom_relative_mouse_x{ (ImGui::GetIO().MousePos.x
                                                    - (cr_timeline_min.x + s_sequencer_x_offset))
                                                   / s_timeline_cell_size.x };
                    s_current_frame = std::roundf(zoom_relative_mouse_x);
                }
                else if (is_hovering_over_timeline)
                {
                    bool const can_do_copy_action{ s_reg_sel.sel_state <=
                                                       Region_selecting::SELECTED &&
                                                   !s_reg_sel.copied_regions.empty() };
                    bool const can_do_paste_action{ s_reg_sel.sel_state <=
                                                        Region_selecting::SELECTED &&
                                                    !s_reg_sel.copied_regions_id.empty() };

                    char const* const main_prompt{
                        is_hovering_over_timeline_region ||
                                s_reg_sel.sel_state > Region_selecting::SELECTED
                            ? "Left click to select/move.\n"
                              "Right click to edit region\'s cmd.%s%s%s"
                            : "Press Shift+A to create new region.%s%s%s"
                    };
                    char const* const sub_prompt0{
                        s_reg_sel.sel_state == Region_selecting::SELECTED
                        #if defined(__APPLE__)
                            ? "\n\nPress Cmd+C to copy selected region(s)."
                        #else
                            ? "\n\nPress Ctrl+C to copy selected region(s)."
                        #endif // defined(__APPLE__)
                            : ""
                    };
                    char const* const sub_prompt1{
                        can_do_copy_action
                        #if defined(__APPLE__)
                            ? "\n\nPress Cmd+V to paste copied region(s).\n\tcopy_id="
                        #else
                            ? "\n\nPress Ctrl+V to paste copied region(s).\n\tcopy_id="
                        #endif // defined(__APPLE__)
                            : ""
                    };
                    std::string const sub_prompt2{ can_do_paste_action ? s_reg_sel.copied_regions_id
                                                                       : "" };

                    ImGui::SetTooltip(main_prompt, sub_prompt0, sub_prompt1, sub_prompt2.c_str());

                    // Helper func.
                    auto const calc_mouse_pos_hovering_cell_fn =
                        [cr_timeline_min]() -> std::pair<uint32_t, int32_t> {
                        ImVec2 mouse_pos{ ImGui::GetIO().MousePos };
                        float_t zoom_relative_mouse_x{ (mouse_pos.x
                                                        - (cr_timeline_min.x + s_sequencer_x_offset))
                                                       / s_timeline_cell_size.x };
                        uint32_t hover_row_idx{
                            static_cast<uint32_t>((mouse_pos.y
                                                   - (cr_timeline_min.y
                                                      + s_sequencer_y_offset
                                                      + k_top_measuring_region_height + 2))
                                                  / s_timeline_cell_size.y) };
                        int32_t start_frame{
                            static_cast<int32_t>(std::floorf(zoom_relative_mouse_x)) };

                        return { hover_row_idx, start_frame };
                    };

                    // @NOTE: LMB and RMB inputs with dragging operations are handled when inside
                    //        the region's drawing code.

                    if (s_reg_sel.sel_state <= Region_selecting::SELECTED)  // Not doing a drag operation.
                    {
                        if (!is_hovering_over_timeline_region && on_a_press && cur_shift_pressed)
                        {   // Create new region since empty space selected.
                            auto [hover_row_idx, hover_start_frame] =
                                calc_mouse_pos_hovering_cell_fn();

                            afa_timeline_regions.emplace_back(hover_row_idx,
                                                              hover_start_frame,
                                                              hover_start_frame + 4);
                            afa_timeline_regions.back().ctrl_cmd.cmd_name = "nop";  // Default, no-op command.
                            afa_timeline_regions.back().ctrl_cmd.argv.clear();

                            // Immediately assign created region as selected.
                            // (Just in case there may be some kind of vector resizing
                            //  which makes the pointers stale. I hate this issue too)
                            s_reg_sel.sel_state = Region_selecting::SELECTED;
                            s_reg_sel.sel_regs.clear();
                            s_reg_sel.sel_regs.emplace_back(&afa_timeline_regions.back());

                            // Mark working timeline as dirty.
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }
                        else if (on_c_press && cur_ctrl_pressed)
                        {   // Copy selected regions.
                            s_reg_sel.copied_regions.clear();
                            s_reg_sel.copied_regions.reserve(s_reg_sel.sel_regs.size());

                            for (auto const* region : s_reg_sel.sel_regs)
                            {
                                s_reg_sel.copied_regions.emplace_back(*region);
                            }

                            s_reg_sel.copied_regions_id = []() {
                                std::string my_str(10, '_');
                                for (char& c : my_str)
                                {
                                    constexpr uint32_t k_num_alphabet{ 26 };
                                    uint8_t const letter_idx = (rand() % (k_num_alphabet * 2));
                                    c = (letter_idx < k_num_alphabet
                                             ? 'A' + letter_idx
                                             : 'a' + (letter_idx - k_num_alphabet));
                                }
                                return my_str;
                            }();

                            // Clean up region positions by cropping it to size.
                            uint32_t lowest_row_idx{ std::numeric_limits<uint32_t>::max() };
                            int32_t lowest_start_frame{ std::numeric_limits<int32_t>::max() };
                            for (auto const& region : s_reg_sel.copied_regions)
                            {
                                lowest_row_idx = std::min(lowest_row_idx, region.row_idx);
                                lowest_start_frame =
                                    std::min(lowest_start_frame, region.start_frame);
                            }
                            for (auto& region : s_reg_sel.copied_regions)
                            {
                                region.row_idx -= lowest_row_idx;
                                region.start_frame -= lowest_start_frame;
                                region.end_frame -= lowest_start_frame;
                            }
                        }
                        else if (on_v_press && cur_ctrl_pressed &&
                                 !s_reg_sel.copied_regions.empty())
                        {   // Paste selected regions.
                            auto [hover_row_idx, hover_start_frame] =
                                calc_mouse_pos_hovering_cell_fn();

                            std::vector<uint32_t> created_region_indexes;
                            created_region_indexes.reserve(s_reg_sel.copied_regions.size());

                            for (auto const& region : s_reg_sel.copied_regions)
                            {
                                created_region_indexes.emplace_back(afa_timeline_regions.size());

                                afa_timeline_regions.emplace_back(region);

                                afa_timeline_regions.back().row_idx += hover_row_idx;
                                afa_timeline_regions.back().start_frame += hover_start_frame;
                                afa_timeline_regions.back().end_frame += hover_start_frame;
                            }

                            // @NOTE: immediately assign pasted regions as selected (once they are
                            //        done being created).
                            s_reg_sel.sel_state = Region_selecting::SELECTED;
                            s_reg_sel.sel_regs.clear();
                            s_reg_sel.sel_regs.reserve(created_region_indexes.size());

                            for (uint32_t idx : created_region_indexes)
                            {
                                s_reg_sel.sel_regs.emplace_back(&afa_timeline_regions[idx]);
                            }

                            // Mark working timeline as dirty.
                            anim_frame_action::s_editor_state.is_working_afa_dirty = true;
                            s_regions_need_sorted = true;
                        }
                    }
                }

                no_regions_selected = s_reg_sel.sel_regs.empty();
            }
            ImGui::PopClipRect();

            // Update model animator.
            // (but ensure that animator doesn't update unless regions are sorted)
            if (!s_regions_need_sorted)
            {
                anim_frame_action::s_editor_state.anim_current_frame =
                    std::min(std::max(0, s_current_frame), s_final_frame);
            }
            else if (anim_frame_action::s_editor_state.anim_current_frame != s_current_frame)
            {
                static uint32_t s_error_interval{ 0 };
                if ((s_error_interval++ % 64) == 0)
                {
                    BT_ERROR(
                        "Can't set model animator `anim_current_frame`!! Turn off \"play anim "
                        "looped\" checkbox? Deselect selected AFA regions?");
                }
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();

    // Sort all regions if requested (and it's safe to do a sort).
    if (s_regions_need_sorted && no_regions_selected)
    {
        s_regions_need_sorted = false;

        // @COPYPASTA
        // Sort regions so they're sorted.
        for (auto& tmln : anim_frame_action::s_editor_state.working_afa_ctrls_copy->data
                              .anim_frame_action_timelines)
        {
            using Region = anim_frame_action::Runtime_data_controls::Data::
                Animation_frame_action_timeline::Region;
            std::sort(tmln.regions.begin(),
                      tmln.regions.end(),
                      [](Region const& a, Region const& b) -> bool {
                          // Really inefficient sorting algo but it's only for an
                          // editor tool and so fuck it.  -Thea 2026/01/16
                          if (a.row_idx != b.row_idx)
                              return a.row_idx < b.row_idx;
                          if (a.start_frame != b.start_frame)
                              return a.start_frame < b.start_frame;
                          if (a.end_frame != b.end_frame)
                              return a.end_frame < b.end_frame;

                          // These are equal, so just false it.
                          return false;
                      });
        }
    }

    // Disable mode switch if dirty.
    in_out_disable_mode_switch_flag = anim_frame_action::s_editor_state.is_working_afa_dirty;
}
