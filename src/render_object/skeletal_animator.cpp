#include "skeletal_animator.h"

#include "animation_frame_action/runtime_data_controls.h"
#include "animator_template_types.h"
#include "btdatecheck.h"
#include "btglm.h"
#include "btlogger.h"
#include "btuuid.h"
#include "render_model.h"  // for Deformed_model_data_set (@TODO: remove this after moving)
#include "txp_renderer/animation_driven_hitcapsule/hitcapsule.h"
#include "txp_renderer/animation_frame_action/runtime_data.h"
#include "txp_renderer/animator/skeletal_animator.h"
#include "txp_renderer/callbacks.h"
#include "txp_renderer/types.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tracy/Tracy.hpp>
#include <vector>


TXP::Model_joint_animation_frame::Joint_local_transform
TXP::Model_joint_animation_frame::Joint_local_transform::interpolate_fast(
    Joint_local_transform const& other,
    float_t t) const
{
    Joint_local_transform ret_trans;
#if 0  /* I removed the `STEP` interpolation type since I figured that at least for skeletal animations I'm not gonna include it  -Thea 2025/07/13 */
    switch (interp_type)
    {
        case INTERP_TYPE_LINEAR:
#endif  // 0
            glm_vec3_lerp(const_cast<float_t*>(position),
                          const_cast<float_t*>(other.position),
                          t,
                          ret_trans.position);
            glm_quat_nlerp(const_cast<float_t*>(rotation),
                           const_cast<float_t*>(other.rotation),
                           t,
                           ret_trans.rotation);
            glm_vec3_lerp(const_cast<float_t*>(scale),
                          const_cast<float_t*>(other.scale),
                          t,
                          ret_trans.scale);
#if 0
            ret_trans.interp_type = INTERP_TYPE_LINEAR;
            break;

        case INTERP_TYPE_STEP:
            glm_vec3_copy(const_cast<float_t*>(position),
                          ret_trans.position);
            glm_quat_copy(const_cast<float_t*>(rotation),
                          ret_trans.rotation);
            glm_vec3_copy(const_cast<float_t*>(scale),
                          ret_trans.scale);
            ret_trans.interp_type = INTERP_TYPE_STEP;
            break;

        default:
            assert(false);
            break;
    }
#endif  // 0
    return ret_trans;
}


TXP::Model_joint_animation::Model_joint_animation(
    Deformed_model_skin const& skin,
    std::string name,
    std::vector<Model_joint_animation_frame>&& animation_frames)
    : m_model_skin{ skin }
    , m_name{ name }
    , m_frames{ std::move(animation_frames) }
{
}

uint32_t TXP::Model_joint_animation::calc_frame_idx(float_t time,
                                                    bool loop,
                                                    Rounding_func rounding) const
{
    assert(time >= 0.0f);
    assert(m_frames.size() >= 1);

    uint32_t frame_idx;
    switch (rounding)
    {
        case FLOOR:
            frame_idx = std::floor(time * k_skeletal_anim_frames_per_second);
            break;

        case CEIL:
            frame_idx = std::ceil(time * k_skeletal_anim_frames_per_second);
            break;

        default:
            // Incorrect value entered.
            assert(false);
            break;
    }

    return normalize_frame_idx(frame_idx, loop);
}

uint32_t TXP::Model_joint_animation::normalize_frame_idx(uint32_t frame_idx, bool loop) const
{
    if (loop)
    {
        // Loop keyframes.
        frame_idx = (frame_idx % m_frames.size());
    }
    else
    {
        // Clamp keyframes to base frame.
        frame_idx = std::min(frame_idx, static_cast<uint32_t>(m_frames.size()) - 1);
    }

    return frame_idx;
}

TXP::Model_joint_animation::Joint_local_transform_set_t
TXP::Model_joint_animation::calc_joint_local_transforms_interpolated(float_t time,
                                                                     bool loop,
                                                                     bool root_motion_zeroing) const
{
    uint32_t frame_idx_a{ calc_frame_idx(time, loop, FLOOR) };
    uint32_t frame_idx_b{ calc_frame_idx(time, loop, CEIL) };

    assert(m_model_skin.joints_sorted_breadth_first.size() ==
           m_frames[frame_idx_a].joint_transforms_in_order.size());
    assert(m_model_skin.joints_sorted_breadth_first.size() ==
           m_frames[frame_idx_b].joint_transforms_in_order.size());

    float_t const interp_t{ (time * k_skeletal_anim_frames_per_second) -
                            std::floor(time * k_skeletal_anim_frames_per_second) };

    Joint_local_transform_set_t local_joint_transforms;
    local_joint_transforms.reserve(m_model_skin.joints_sorted_breadth_first.size());

    // Calculate joint transforms.
    for (size_t i = 0; i < m_model_skin.joints_sorted_breadth_first.size(); i++)
    {   // Calculate local transform.
        local_joint_transforms.emplace_back(
            m_frames[frame_idx_a].joint_transforms_in_order[i].interpolate_fast(
                m_frames[frame_idx_b].joint_transforms_in_order[i],
                interp_t));

        if (i == 0 && root_motion_zeroing)
        {   // Delete root motion (for XZ axes).
            local_joint_transforms.back().position[0] = local_joint_transforms.back().position[2] = 0;
        }
    }

    return local_joint_transforms;
}

TXP::Model_joint_animation::Joint_local_transform_set_t
TXP::Model_joint_animation::calc_joint_local_transforms_floored(float_t time,
                                                                bool loop,
                                                                bool root_motion_zeroing) const
{
    uint32_t frame_idx{ calc_frame_idx(time, loop, FLOOR) };

    assert(m_model_skin.joints_sorted_breadth_first.size() ==
           m_frames[frame_idx].joint_transforms_in_order.size());

    Joint_local_transform_set_t local_joint_transforms;
    local_joint_transforms.reserve(m_model_skin.joints_sorted_breadth_first.size());

    // Calculate joint transforms.
    for (size_t i = 0; i < m_model_skin.joints_sorted_breadth_first.size(); i++)
    {   // Calculate local transform.
        local_joint_transforms.emplace_back(m_frames[frame_idx].joint_transforms_in_order[i]);

        if (i == 0 && root_motion_zeroing)
        {   // Delete root motion (for XZ axes).
            local_joint_transforms.back().position[0] = local_joint_transforms.back().position[2] = 0;
        }
    }

    return local_joint_transforms;
}

TXP::Model_joint_animation::Joint_local_transform_set_t
TXP::Model_joint_animation::blend_joint_local_transform_sets(Joint_local_transform_set_t const& a,
                                                             Joint_local_transform_set_t const& b,
                                                             float_t blend_t)
{
    assert(a.size() == b.size());

    Joint_local_transform_set_t local_joint_transforms;
    local_joint_transforms.reserve(a.size());

    for (size_t i = 0; i < a.size(); i++)
    {
        local_joint_transforms.emplace_back(a[i].interpolate_fast(b[i], blend_t));
    }

    return local_joint_transforms;
}

void TXP::Model_joint_animation::calc_joint_matrices(
    Joint_local_transform_set_t const& joint_local_transforms,
    std::vector<mat4s>& out_joint_matrices) const
{
    assert(m_model_skin.joints_sorted_breadth_first.size() == joint_local_transforms.size());

    // Allocate calculation cache.
    std::vector<mat4s> joint_global_transform_cache;
    joint_global_transform_cache.resize(m_model_skin.joints_sorted_breadth_first.size());

    out_joint_matrices.resize(m_model_skin.joints_sorted_breadth_first.size());

    // Calculate joint matrices.
    for (size_t i = 0; i < m_model_skin.joints_sorted_breadth_first.size(); i++)
    {
        auto const& joint{ m_model_skin.joints_sorted_breadth_first[i] };
        if (i == 0 && joint.parent_idx != (uint32_t)-1)
        {
            BT_ERROR(
                "First joint\'s parent is not null. Joint list probably not sorted. Aborting.");
            assert(false);
            return;
        }

        // Calculate global transform (relative to parent bone -> model space).
        auto const& local_joint_transform{ joint_local_transforms[i] };

        mat4 global_joint_transform;
        glm_translate_make(global_joint_transform,
                           const_cast<float_t*>(local_joint_transform.position));
        glm_quat_rotate(global_joint_transform,
                        const_cast<float_t*>(local_joint_transform.rotation),
                        global_joint_transform);
        glm_scale(global_joint_transform, const_cast<float_t*>(local_joint_transform.scale));

        if (joint.parent_idx == (uint32_t)-1)
        {   // Use skin baseline transform.
            glm_mat4_mul(const_cast<vec4*>(m_model_skin.baseline_transform),
                 global_joint_transform,
                 global_joint_transform);
        }
        else
        {   // Use cached parent global trans to make global trans.
            glm_mat4_mul(joint_global_transform_cache[joint.parent_idx].raw,
                         global_joint_transform,
                         global_joint_transform);
        }

        // Insert global transform into cache.
        glm_mat4_copy(global_joint_transform, joint_global_transform_cache[i].raw);

        // Calculate joint matrix.
        // @RANT: I hate how all the glm functions don't mark the params as const,
        //   and also since they're not getting mutated! Aaaaggghhhh
        // @RANT: I hate how the rant above was a rant!!! The amount of strenuous
        //   work to get this whole shitshow working was insane!!!! Hahahahahahaha  -Thea 2025/07/20
        mat4 joint_matrix;
        glm_mat4_mul(const_cast<vec4*>(m_model_skin.inverse_global_transform),
                     global_joint_transform,
                     joint_matrix);
        glm_mat4_mul(joint_matrix,
                     const_cast<vec4*>(joint.inverse_bind_matrix),
                     out_joint_matrices[i].raw);
    }
}

void TXP::Model_joint_animation::get_root_motion_delta_pos_at_frame(
    uint32_t frame_idx,
    vec3& out_root_motion_delta_pos) const
{   // Include root motion delta position (Just XZ axes).
    glm_vec3_copy(const_cast<float_t*>(m_frames[frame_idx].root_motion_delta_pos),
                  out_root_motion_delta_pos);
    out_root_motion_delta_pos[1] = 0;
}


TXP::component_internal::Model_animator::Model_animator(
    Deformed_model_animation_set const& model_anim_set,
    Deformed_model_data_set const& deformed_model,
    bool use_root_motion)
    : m_model_anim_set{ model_anim_set }
    , m_deformed_model{ deformed_model }
    , m_is_using_root_motion{ use_root_motion }
{
}

/*static*/ auto TXP::component_internal::Model_animator::extract_internal_animator(
    TXP::Skeletal_animator& external_animator) -> Model_animator&
{
    return *external_animator.m_animator;
}

TXP::Deformed_model_data_set& TXP::component_internal::Model_animator::get_deformed_model() const
{
    return const_cast<Deformed_model_data_set&>(m_deformed_model);
}

TXP::Deformed_model_skin const& TXP::component_internal::Model_animator::get_model_skin() const
{
    return m_deformed_model.model_skin;
}

void TXP::component_internal::Model_animator::configure_animator_states(
    std::vector<anim_tmpl_types::Animator_state> animator_states,
    std::vector<anim_tmpl_types::Animator_variable> animator_variables)
{
    // Idk why I put this into a separate method instead of in the constructor but hey, here we are.
    // @NOTE: A lot of copying, but I'm @TEMP temporarily doing this for a looser interface.
    m_animator_states = animator_states;
    m_animator_variables = animator_variables;
}

auto TXP::component_internal::Model_animator::
    make_event_queue_create_list_from_anim_frame_action_controls(
        anim_frame_action::Runtime_data_controls const& anim_frame_action_controls)
        -> std::vector<Event_queue_create>
{
    std::vector<Event_queue_create> evqc;
    evqc.reserve(anim_frame_action_controls.data.anim_state_set_event_queues.size());

    for (auto const& evq : anim_frame_action_controls.data.anim_state_set_event_queues)
    {
        evqc.emplace_back(evq.name);
    }

    return evqc;
}

void TXP::component_internal::Model_animator::configure_anim_frame_action_controls(
    anim_frame_action::Runtime_data_controls const* anim_frame_action_controls,
    BT::UUID resp_entity_uuid,
    std::vector<Event_queue_create> const& event_queues)
{
    // Idk why I put this into a separate method instead of in the constructor but hey, here we are.
    m_anim_frame_action_controls = anim_frame_action_controls;

    m_anim_frame_action_data.map_animator_to_control_regions(*this, *m_anim_frame_action_controls);

    m_anim_frame_action_data.hitcapsule_group_set.replace_and_reregister(
        m_anim_frame_action_controls->data.hitcapsule_group_set_template,
        resp_entity_uuid);
    m_anim_frame_action_data.hitcapsule_group_set.connect_animator(*this);

    // Insert event queues.
    m_event_queue_name_to_event_queue_map.clear();

    for (auto const& evq : event_queues)
    {
        m_event_queue_name_to_event_queue_map.emplace(
            evq.queue_name,
            Event_queue_data{
                .is_watching = false,
                .priority = 0,
            });
    }
}

std::vector<TXP::anim_tmpl_types::Animator_state> const&
TXP::component_internal::Model_animator::get_animator_states() const
{
    return m_animator_states;
}

uint32_t TXP::component_internal::Model_animator::get_animator_state_idx(
    std::string const& state_name) const
{
    uint32_t idx{ (uint32_t)-1 };

    for (uint32_t i = 0; i < m_animator_states.size(); i++)
        if (m_animator_states[i].state_name == state_name)
        {   // Found name.
            idx = i;
            break;
        }

    if (idx == (uint32_t)-1)
    {
        BT_ERRORF(
            "Could not find animator state \"%s\". Aborting program.",
            state_name.c_str());
        abort();
    }

    return idx;
}

TXP::anim_tmpl_types::Animator_state const&
TXP::component_internal::Model_animator::get_animator_state(size_t idx) const
{
    return m_animator_states[idx];
}

TXP::anim_tmpl_types::Animator_state&
TXP::component_internal::Model_animator::get_animator_state_write_handle(size_t idx)
{
    return m_animator_states[idx];
}

void TXP::component_internal::Model_animator::change_state_set(
    Animator_state_set const& to_state_set)
{
    if (to_state_set.anim_state_indices.empty())
    {
        BT_ERROR("Supplied state set number of states is 0.");
        assert(false);
        return;
    }
    {
        std::lock_guard<std::mutex> lock{ m_current_state_set.mutex };
        m_current_state_set.state_set = to_state_set;  // Make copy of state set.

        BT_TRACEF("Inserted state-set (loop_final=%u):",
                  m_current_state_set.state_set.loop_final_state);

        for (size_t i = 0; i < m_current_state_set.state_set.anim_state_indices.size(); i++)
        {
            auto state_idx = m_current_state_set.state_set.anim_state_indices[i];
            BT_TRACEF("   state-idx[%llu]=%u", i, state_idx);
        }
    }

    (void)change_state_set_state_idx_goto_next(true);
}

size_t TXP::component_internal::Model_animator::get_model_animation_idx(std::string anim_name) const
{
    size_t idx{ (size_t)-1 };

    for (size_t i = 0; i < m_model_anim_set.animations.size(); i++)
        if (m_model_anim_set.animations[i].get_name() == anim_name)
        {   // Found name.
            idx = i;
            break;
        }

    if (idx == (size_t)-1)
    {
        BT_ERRORF(
            "Could not find model animation \"%s\" inside animator copied set of animations from "
            "the model. Aborting program.",
            anim_name.c_str());
        abort();
    }

    return idx;
}

TXP::Model_joint_animation const& TXP::component_internal::Model_animator::get_model_animation(
    size_t idx) const
{
    return m_model_anim_set.animations[idx];
}

void TXP::component_internal::Model_animator::set_float_variable(std::string const& var_name,
                                                                 float_t value)
{
    auto& var_handle{ find_animator_variable(var_name) };

    if (var_handle.type != anim_tmpl_types::Animator_variable::TYPE_FLOAT)
    {
        assert(false);
        return;
    }

    var_handle.var_value = value;
}

float_t TXP::component_internal::Model_animator::get_float_variable(
    std::string const& var_name) const
{
    auto const& var_handle{ find_animator_variable_const(var_name) };

    if (var_handle.type != anim_tmpl_types::Animator_variable::TYPE_FLOAT)
    {
        assert(false);
        return std::numeric_limits<float_t>::lowest();
    }

    return var_handle.var_value;
}

void TXP::component_internal::Model_animator::reset_time()
{
    set_time(0.0f);
    m_sim_prev_frame = (uint32_t)-1;
}

void TXP::component_internal::Model_animator::set_time(float_t time)
{
    auto time_converted_to_frame{ std::floor(time * k_skeletal_anim_frames_per_second) };

    m_sim_frame = time_converted_to_frame;
    m_rend_time = time;
}

void TXP::component_internal::Model_animator::set_paused(bool paused)
{
    m_is_paused.store(paused);
}

void TXP::component_internal::Model_animator::cache_simulation_transform(
    mat4 const simulation_transform)
{
    glm_mat4_copy(const_cast<vec4*>(simulation_transform), m_cached_simulation_transform);
}

void TXP::component_internal::Model_animator::update_state()
{   // @TODO: There needs to be some kind of time syncing between timers. Since the creation of
    //        setting triggers and variables to switch states, there will be issues when changing
    //        states.
    // @THOUGHT: Well, ig since `set_time()` will be setting all the timers, then it will start out
    //           synced up enough? Only the simulation loop is going to be changing states inside
    //           the animator.

    bool const is_paused{ m_is_paused.load() };

    animator_frame_t& frame_handle{ get_profile_frame_handle(SIMULATION_TIMER_PROFILE) };

    auto const [anim_state_idx, anim_loop]{ get_animator_state_info_from_current_state_set() };
    auto const& anim_state{ m_animator_states[anim_state_idx] };

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Process anim frame action controls.
    if (m_anim_frame_action_controls != nullptr)
    {
        // Process anim frame action runtime.
        auto const current_action_timeline_ref{
            m_anim_frame_action_data.anim_state_idx_to_timeline_ref_map.at(anim_state_idx)
        };
        auto const& afa_timeline{
            m_anim_frame_action_controls->data
                .anim_frame_action_timelines[current_action_timeline_ref.timeline_idx]
        };
        auto const* base_afa_timeline{
            current_action_timeline_ref.base_timeline_idx != -1
                ? &m_anim_frame_action_controls->data
                       .anim_frame_action_timelines[current_action_timeline_ref.base_timeline_idx]
                : nullptr
        };

        m_anim_frame_action_data.clear_all_data_overrides();
        reset_event_queue_watchlist();

        // Get anim frame idx.
        auto const& current_anim_for_state{
            m_model_anim_set.animations[anim_state.state_type == anim_state.SINGLE_ANIM
                                            ? anim_state.animation_idx
                                            : anim_state.blend_anims.front().animation_idx]
        };
        auto frame_idx{ current_anim_for_state.normalize_frame_idx(frame_handle.load(),
                                                                   anim_loop) };
        auto num_frames{ current_anim_for_state.get_num_frames() };

        // Get prev anim frame idx.
        animator_frame_t& prev_frame_handle{ get_profile_prev_frame_handle(
            SIMULATION_TIMER_PROFILE) };
        uint32_t prev_frame_idx{ prev_frame_handle };

        // Test to make sure that frames only advance one at a time.
        // Test case: ensure that
        //     (1) the animator is paused, or
        //     (2) the prev frame is unset and the current frame is 0, or
        //     (3) the prev frame is the last frame of a looping anim and the current frame is 0, or
        //     (4) the prev frame and current frame are both at the last frame of non-looped anim, or
        //     (5) the prev frame is exactly 1 behind the current frame.
        if (!(is_paused ||
              (prev_frame_idx == (uint32_t)-1 && frame_idx == 0) ||
              (anim_loop && prev_frame_idx + 1 == num_frames && frame_idx == 0) ||
              (!anim_loop && prev_frame_idx + 1 == num_frames && frame_idx + 1 == num_frames) ||
              (prev_frame_idx + 1 == frame_idx)))
        {
            BT_ERRORF(
                "Frame advanced in SIMULATION_PROFILE in an unusual way. prev_frame_idx=%u "
                "frame_idx=%u num_frames=%u",
                prev_frame_idx,
                frame_idx,
                num_frames);
            assert(false);  // Happened once (2026/08/18) just randomly. If again, investigate.
        }

        // Process timeline regions.
        uint32_t base_tmln_region_idx{ 0 };
        uint32_t tmln_region_idx{ 0 };

        for (uint32_t row_idx = 0; row_idx < 1'000; row_idx++)
        {
            using Region = anim_frame_action::Runtime_data_controls::Data::
                Animation_frame_action_timeline::Region;
            static auto const k_process_region_fn = [](Model_animator* self,
                                                       uint32_t const frame_idx,
                                                       uint32_t const row_idx,
                                                       Region const& region) {
                if (region.row_idx != row_idx)
                {
                    // Not at this priority level of processing yet.
                    return false;
                }

                // Check if within region.
                if (frame_idx >= region.start_frame && frame_idx < region.end_frame)
                {
                    self->execute_command_code(region.ctrl_cmd,
                                               region.row_idx,
                                               frame_idx == region.start_frame,
                                               frame_idx == region.end_frame - 1);
                }

                return true;
            };

            bool has_regions_to_check{ false };

            for (; base_afa_timeline != nullptr &&
                   base_tmln_region_idx < base_afa_timeline->regions.size();
                 base_tmln_region_idx++)
            {
                has_regions_to_check = true;

                if (!k_process_region_fn(this,
                                         frame_idx,
                                         row_idx,
                                         base_afa_timeline->regions[base_tmln_region_idx]))
                    break;
            }

            for (; tmln_region_idx < afa_timeline.regions.size(); tmln_region_idx++)
            {
                has_regions_to_check = true;

                if (!k_process_region_fn(this,
                                         frame_idx,
                                         row_idx,
                                         afa_timeline.regions[tmln_region_idx]))
                    break;
            }

            // Break if finished checking all timelines.
            if (!has_regions_to_check)
                break;

            // Sanity check crash.
            BT::date_deadline(2026, 12, 10);  // @TODO: actua;;y implement the sorting in the afa editor whenever dirtying the afa timeline (and so revert this bit so that it can be strict again!!)
            if (row_idx == 1'000 - 1)
            #ifdef NDEBUG
                throw std::runtime_error(
            #else
                BT_ERROR(
            #endif // NDEBUG
                    "shouldnt have made it this far");
        }

        // Update prev frame.
        prev_frame_handle = frame_idx;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Process animator state transitions.
    if (!is_paused)
    {
        bool performed_state_transition{ false };

        // Get state-set transition from watching event queues.
        // @NOTE: this must happen after all regions have processed `execute_command_code()` so that
        //        event queues are being watched/ignored correctly.  -Thea 2026/08/31
        auto trans_state_set{ pop_one_state_set() };

        // Perform actual state-set change!
        if (trans_state_set.has_value())
        {
            change_state_set(trans_state_set.value());
            performed_state_transition = true;
        }
        // Run a clear step on all event queues to prune expired items.
        else
        {
            clear_expired_event_queue_items();
        }

        // Check for end of anim case to move to next state idx.
        // @NOTE: lesser priority than state-set change.
        if (!performed_state_transition)
        {
            auto const& model_anim{
                m_model_anim_set.animations[anim_state.state_type == anim_state.SINGLE_ANIM
                                                ? anim_state.animation_idx
                                                : anim_state.blend_anims.front().animation_idx]
            };

            bool const is_at_last_frame{ model_anim.normalize_frame_idx(frame_handle.load(),
                                                                        anim_loop) ==
                                         model_anim.get_num_frames() - 1 };
            if (is_at_last_frame)
            {
                auto success = change_state_set_state_idx_goto_next(false);
                if (success)
                {   // Performed a transition!
                    performed_state_transition = true;
                }
            }
        }

        // vv (@NOTE: currently @UNUSED) vv

        // Erase all trigger activations!
        for (auto& anim_var : m_animator_variables)
        if (anim_var.type == anim_tmpl_types::Animator_variable::TYPE_TRIGGER)
        {
            anim_var.var_value = 0;
        }

        // ^^ (@NOTE: currently @UNUSED) ^^


        ////////////////////////////////////////////////////////////////////////////////////////////
        // Redo eaten `update_state()` that was for state transition.
        if (performed_state_transition)
        {
            // @NOTE: since the state transition change is "immediate" (and requires the AFA to
            //        update which event queues to watch/ignore before the transition can be
            //        processed), then this `update_state()` call was for processing the event
            //        queues and another `update_state()` is needed for the transitioned new state's
            //        first frame.
            update_state();
        }
    }
}

void TXP::component_internal::Model_animator::progress_time(Animator_timer_profile profile, float_t delta_time)
{   // @TODO: There needs to be some kind of time syncing between timers. Since the creation of
    //        setting triggers and variables to switch states, there will be issues when changing
    //        states.
    // @THOUGHT: Well, ig since `set_time()` will be setting all the timers, then it will start out
    //           synced up enough? Only the simulation loop is going to be changing states inside
    //           the animator.

    bool const is_paused{ m_is_paused.load() };
    if (is_paused)
        return;

    animator_frame_t* frame_handle{ nullptr };
    animator_time_t* time_handle{ nullptr };
    switch (profile)
    {
    case SIMULATION_TIMER_PROFILE:
        frame_handle = &get_profile_frame_handle(profile);
        break;

    case RENDERER_TIMER_PROFILE:
        time_handle = &get_profile_time_handle(profile);
        break;
    }

    switch (profile)
    {
    case SIMULATION_TIMER_PROFILE:
        (*frame_handle)++;  // @NOTE: after 828.5 days (if 60 ticks/sec), this value will wrap around.
        break;

    case RENDERER_TIMER_PROFILE:
        *time_handle += delta_time;
        break;
    }

    // @NOTE: time dilation in the simulation profile is not allowed.
    if (profile == SIMULATION_TIMER_PROFILE && delta_time != k_simulation_delta_time)
    {
        BT_ERRORF(
            "SIMULATION_PROFILE animator tick did not match simulation delta-time.  "
            "k_simulation_delta_time=%0.6f  delta_time=%0.6f",
            k_simulation_delta_time,
            delta_time);
        assert(false);
        abort();
        return;
    }
}

void TXP::component_internal::Model_animator::calc_anim_pose(
    Animator_timer_profile profile,
    bool root_motion_zeroing,
    std::vector<mat4s>& out_joint_matrices) const
{
    ZoneScoped;

    float_t time;
    switch (profile)
    {
    case SIMULATION_TIMER_PROFILE:
        time = ((get_profile_frame_handle(profile).load() + 0.5f) * k_simulation_delta_time);
        break;

    case RENDERER_TIMER_PROFILE:
        time = get_profile_time_handle(profile).load();
        break;
    }

    auto [anim_state_idx, anim_loop]{ get_animator_state_info_from_current_state_set() };
    auto const& anim_state{ m_animator_states[anim_state_idx] };

    switch (anim_state.state_type)
    {
    case anim_tmpl_types::Animator_state::SINGLE_ANIM:
    {   // Get single anim pose.
        auto joint_local_transforms{
            m_model_anim_set.animations[anim_state.animation_idx]
                .calc_joint_local_transforms_interpolated(time,
                                                          anim_loop,
                                                          root_motion_zeroing)
        };
        m_model_anim_set.animations[anim_state.animation_idx].calc_joint_matrices(
            joint_local_transforms,
            out_joint_matrices);
        break;
    }

    case anim_tmpl_types::Animator_state::BLENDTREE:
    {
        auto [anim_idx_a, anim_idx_b, blend_t]{ calc_blend_value_of_blendtree(anim_state) };

        // Calc model animations of both anims.
        constexpr size_t k_num_sets{ 2 };
        Model_joint_animation::Joint_local_transform_set_t joint_trans_sets[k_num_sets];
        for (size_t i = 0; i < k_num_sets; i++)
        {
            auto anim_idx{ i == 0 ? anim_idx_a : anim_idx_b };

            joint_trans_sets[i] =
                m_model_anim_set.animations[anim_idx].calc_joint_local_transforms_interpolated(
                    time,
                    anim_loop,
                    root_motion_zeroing);
        }

        // Blend model anims.
        auto blended_trans_set{ Model_joint_animation::blend_joint_local_transform_sets(
            joint_trans_sets[0],
            joint_trans_sets[1],
            blend_t) };

        // @NOCHECKIN: @TODO: @THEA: CHANGE THIS TO BE IN `Model_animator` INSTEAD!!!!!
        // Because now which model animation runs this doesn't matter.
        m_model_anim_set.animations[0].calc_joint_matrices(blended_trans_set, out_joint_matrices);

        break;
    }

    default: assert(false); break;  // Unsupported type.
    }
}

bool TXP::component_internal::Model_animator::get_is_using_root_motion() const
{
    return m_is_using_root_motion;
}

void TXP::component_internal::Model_animator::get_anim_floored_frame_pose(
    Animator_timer_profile profile,
    bool root_motion_zeroing,
    std::vector<mat4s>& out_joint_matrices) const
{
    float_t time;
    switch (profile)
    {
    case SIMULATION_TIMER_PROFILE:
        time = ((get_profile_frame_handle(profile).load() + 0.5f) * k_simulation_delta_time);
        break;

    case RENDERER_TIMER_PROFILE:
        time = get_profile_time_handle(profile).load();
        break;
    }

    auto [anim_state_idx, anim_loop]{ get_animator_state_info_from_current_state_set() };
    auto const& anim_state{ m_animator_states[anim_state_idx] };

    switch (anim_state.state_type)
    {
    case anim_tmpl_types::Animator_state::SINGLE_ANIM:
    {   // Get single anim pose.
        auto joint_local_transforms{
            m_model_anim_set.animations[anim_state.animation_idx].calc_joint_local_transforms_floored(
                time,
                anim_loop,
                root_motion_zeroing)
        };
        m_model_anim_set.animations[anim_state.animation_idx].calc_joint_matrices(
            joint_local_transforms,
            out_joint_matrices);
        break;
    }

    case anim_tmpl_types::Animator_state::BLENDTREE:
    {
        auto [anim_idx_a, anim_idx_b, blend_t]{ calc_blend_value_of_blendtree(anim_state) };

        // Calc model animations of both anims.
        constexpr size_t k_num_sets{ 2 };
        Model_joint_animation::Joint_local_transform_set_t joint_trans_sets[k_num_sets];
        for (size_t i = 0; i < k_num_sets; i++)
        {
            auto anim_idx{ i == 0 ? anim_idx_a : anim_idx_b };

            joint_trans_sets[i] =
                m_model_anim_set.animations[anim_idx].calc_joint_local_transforms_floored(
                    time,
                    anim_loop,
                    root_motion_zeroing);
        }

        // Blend model anims.
        auto blended_trans_set{ Model_joint_animation::blend_joint_local_transform_sets(
            joint_trans_sets[0],
            joint_trans_sets[1],
            blend_t) };

        // @NOCHECKIN: @TODO: @THEA: CHANGE THIS TO BE IN `Model_animator` INSTEAD!!!!!
        // Because now which model animation runs this doesn't matter.
        m_model_anim_set.animations[0].calc_joint_matrices(blended_trans_set, out_joint_matrices);

        break;
    }

    default: assert(false); break;  // Unsupported type.
    }
}

void TXP::component_internal::Model_animator::get_anim_root_motion_delta_pos(
    Animator_timer_profile profile,
    vec3& out_root_motion_delta_pos) const
{
    static auto const k_calc_profile_frame_idx_fn = [](Model_animator const& me,
                                                       Model_joint_animation const& anim,
                                                       Animator_timer_profile profile,
                                                       bool anim_loop) -> uint32_t {
        switch (profile)
        {
        case SIMULATION_TIMER_PROFILE:
            return anim.normalize_frame_idx(me.get_profile_frame_handle(profile).load(), anim_loop);
            break;

        case RENDERER_TIMER_PROFILE:
            return anim.calc_frame_idx(me.get_profile_time_handle(profile).load(),
                                       anim_loop,
                                       Model_joint_animation::FLOOR);
            break;
        }
    };

    auto [anim_state_idx, anim_loop]{ get_animator_state_info_from_current_state_set() };
    auto const& anim_state{ m_animator_states[anim_state_idx] };

    switch (anim_state.state_type)
    {
    case anim_tmpl_types::Animator_state::SINGLE_ANIM:
    {   // Get single anim root motion.
        uint32_t frame_idx{ k_calc_profile_frame_idx_fn(
            *this,
            m_model_anim_set.animations[anim_state.animation_idx],
            profile,
            anim_loop) };

        m_model_anim_set.animations[anim_state.animation_idx].get_root_motion_delta_pos_at_frame(
            frame_idx,
            out_root_motion_delta_pos);
        break;
    }

    case anim_tmpl_types::Animator_state::BLENDTREE:
    {
        auto [anim_idx_a, anim_idx_b, blend_t]{ calc_blend_value_of_blendtree(anim_state) };
        
        // Get root motion of both anims.
        constexpr size_t k_num_root_motions{ 2 };
        vec3 root_motions[k_num_root_motions];
        for (size_t i = 0; i < k_num_root_motions; i++)
        {
            auto anim_idx{ i == 0 ? anim_idx_a : anim_idx_b };
            auto& root_motion_ref{ root_motions[i] };

            uint32_t frame_idx{ k_calc_profile_frame_idx_fn(*this,
                                                            m_model_anim_set.animations[anim_idx],
                                                            profile,
                                                            anim_loop) };

            m_model_anim_set.animations[anim_idx].get_root_motion_delta_pos_at_frame(
                frame_idx,
                root_motion_ref);
        }

        // Blend root motions (preserving magnitude).
        vec3 lerped_root_motion;
        glm_vec3_lerp(root_motions[0], root_motions[1], blend_t, lerped_root_motion);

        if (float_t lerped_rm_magnitude{ glm_vec3_norm(lerped_root_motion) };
            lerped_rm_magnitude > 1e-6f)
        {   // Only preserve magnitude if the lerped root motion vector is not essentially zero.
            float_t magnitude_0{ glm_vec3_norm(root_motions[0]) };
            float_t magnitude_1{ glm_vec3_norm(root_motions[1]) };
            float_t target_magnitude{ glm_lerp(magnitude_0, magnitude_1, blend_t) };

            glm_vec3_scale(lerped_root_motion,
                           target_magnitude / lerped_rm_magnitude,
                           lerped_root_motion);
        }

        glm_vec3_copy(lerped_root_motion, out_root_motion_delta_pos);

        break;
    }

    default: assert(false); break;  // Unsupported type.
    }
}

TXP::anim_frame_action::Runtime_controllable_data&
TXP::component_internal::Model_animator::get_anim_frame_action_data_handle()
{
    return m_anim_frame_action_data;
}


namespace
{

void str_to_vec3(std::string const& str, vec3 out_vec3)
{
    std::istringstream iss(str);
    iss >> out_vec3[0];
    iss >> out_vec3[1];
    iss >> out_vec3[2];
}

void str_to_bone_vec3(std::string const& str, std::string& out_bone, vec3 out_vec3)
{
    // @COPYPASTA: of the editor stuff in `anim_frame_action_editor_content.cpp`
    std::istringstream iss(str);

    size_t str_len;
    iss >> str_len;

    out_bone = str.substr(static_cast<size_t>(iss.tellg()) + 1, str_len);
    iss.seekg(static_cast<size_t>(iss.tellg()) + 1 + str_len);

    iss >> out_vec3[0];
    iss >> out_vec3[1];
    iss >> out_vec3[2];
}

} // namespace


std::vector<TXP::component_internal::Model_animator::Ctrl_cmd_documentation> const&
TXP::component_internal::Model_animator::get_control_command_codes_documentation()
{
    static auto k_require_argv_count = [](std::vector<std::string> const& argv,
                                          uint32_t required_count) {
        if (argv.size() != required_count)
        {
            throw std::runtime_error("does not match required count");
        }
    };

    static std::vector<Ctrl_cmd_documentation> const k_all_cmd_docs{
        {
            .cmd{
                .name = "nop",
                .desc = "No operation"
            },
            .argv{},
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 0);
                BT_WARN("nop() executed.");
            }
        },
        {
            .cmd{
                .name = "var_ov",
                .desc = "Sets a variable temporarily for the frame, effectively overriding the "
                        "default value for just the frame(s) this ctrl cmd is active."
            },
            .argv{
                {
                    .name = "var_name",
                    .desc = "Variable name to mutate",
                    .type = "str"
                },
                {
                    .name = "value",
                    .desc = "Value to set (will be casted depending on var-type)",
                    .type = "str"
                },
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 2);

                auto& afa_data{ animator.m_anim_frame_action_data };
                auto label{ afa_data.str_label_to_enum(argv[0]) };
                switch (afa_data.get_data_type(label))
                {
                    using CD_t = TXP::anim_frame_action::Runtime_controllable_data::Controllable_data_type;

                    case CD_t::CTRL_DATA_TYPE_FLOAT:
                        afa_data.get_float_data_handle(label).override_val(std::stof(argv[1]));
                        break;

                    case CD_t::CTRL_DATA_TYPE_BOOL:
                        afa_data.get_bool_data_handle(label).override_val(argv[1] == "true");
                        break;

                    default: assert(false); break;
                }
            }
        },
        {
            .cmd{
                .name = "var_wr",
                .desc = "Sets a variable, writing it."
            },
            .argv{
                {
                    .name = "var_name",
                    .desc = "Variable name to mutate",
                    .type = "str"
                },
                {
                    .name = "value",
                    .desc = "Value to set (will be casted depending on var-type)",
                    .type = "str"
                },
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 2);

                auto& afa_data{ animator.m_anim_frame_action_data };
                auto label{ afa_data.str_label_to_enum(argv[0]) };

                if (afa_data.str_label_as_enum_exists(argv[1]))
                {
                    auto other_label{ afa_data.str_label_to_enum(argv[1]) };
                    assert(afa_data.get_data_type(label) == afa_data.get_data_type(other_label));

                    switch (afa_data.get_data_type(label))
                    {
                    using CD_t = TXP::anim_frame_action::Runtime_controllable_data::
                        Controllable_data_type;

                    case CD_t::CTRL_DATA_TYPE_FLOAT:
                        afa_data.get_float_data_handle(label).write_val(
                            afa_data.get_float_data_handle(other_label).get_val());
                        break;

                    case CD_t::CTRL_DATA_TYPE_BOOL:
                        afa_data.get_bool_data_handle(label).write_val(
                            afa_data.get_bool_data_handle(other_label).get_val());
                        break;

                    default:
                        assert(false);
                        break;
                    }
                }
                else
                {
                    switch (afa_data.get_data_type(label))
                    {
                    using CD_t = TXP::anim_frame_action::Runtime_controllable_data::
                        Controllable_data_type;

                    case CD_t::CTRL_DATA_TYPE_FLOAT:
                        afa_data.get_float_data_handle(label).write_val(std::stof(argv[1]));
                        break;

                    case CD_t::CTRL_DATA_TYPE_BOOL:
                        afa_data.get_bool_data_handle(label).write_val(argv[1] == "true");
                        break;

                    default:
                        assert(false);
                        break;
                    }
                }
            }
        },
        {
            .cmd{
                .name = "var_mark_reeve",
                .desc = "Marks a rising-edge event."
            },
            .argv{
                {
                    .name = "var_name",
                    .desc = "Variable name to mark the rising-edge event of",
                    .type = "str"
                },
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 1);

                if (!is_first_frame)
                    return;  // Exit early if not rising edge.

                auto& afa_data{ animator.m_anim_frame_action_data };
                auto label{ afa_data.str_label_to_enum(argv[0]) };
                switch (afa_data.get_data_type(label))
                {
                    using CD_t = TXP::anim_frame_action::Runtime_controllable_data::Controllable_data_type;

                    case CD_t::CTRL_DATA_TYPE_RISING_EDGE_EVENT:
                            afa_data.get_reeve_data_handle(label).mark_rising_edge();
                        break;

                    default: assert(false); break;
                }
            }
        },
        {
            .cmd{
                .name = "blend",
                .desc = "Blends current animation with previous one set as an anchor pose, lerping "
                        "from 0-1 over the cmd region."
            },
            .argv{},
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 22222);

                BT_ERROR("NOT IMPLEMENTED YET: blend().");
                assert(false);
            }
        },
        {
            .cmd{
                .name = "watch_event_queue",
                .desc = "Checks the specified (`anim_state_queue`) event queue to see if an event "
                        "occurred, and if so, changes the state set to the one specified."
            },
            .argv{
                {
                    .name = "anim_state_queue",
                    .desc = "Queue to check for anim state queues this frame",
                    .type = "str"
                },
                {
                    .name = "trans_state_set",
                    .desc = "If an event is found, transition to this state set (comma delimited)",
                    .type = "str"
                },
                {
                    .name = "loop_final_state_set_state",
                    .desc = "Whether to loop final state set's state.",
                    .type = "bool"
                }
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 3);

                if (!animator.m_is_paused)
                {
                    // Add `anim_state_queue` for watching this frame.
                    bool loop_final_state_set_state{ argv[2] == "1" };

                    bool changed = animator.set_watch_event_queue(argv[0],
                                                                  row_idx,
                                                                  argv[1],
                                                                  loop_final_state_set_state);
                    if (!changed)
                        throw std::runtime_error(
                            "Event queue is already set to the wanted watch way.");
                }
            }
        },
        {
            .cmd{
                .name = "play_sfx_oneshot",
                .desc = "Plays an SFX at a position one time."
            },
            .argv{
                {
                    .name = "sfx_fname",
                    .desc = "Filename for SFX",
                    .type = "str"
                },
                {
                    .name = "position",
                    .desc = "Position to play SFX (world space if bone_name is blank), also has "
                            "optional name of which bone the bone space is based",
                    .type = "bone_vec3"
                },
                {
                    .name = "volume",
                    .desc = "Volume of sound to play (probably 0.0 - 1.0)",
                    .type = "float"
                },
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 3);

                if (!is_first_frame)
                    return;

                std::string bone_name;
                vec3 position;
                str_to_bone_vec3(argv[1], bone_name, position);

                if (!bone_name.empty())
                {
                    // Transform into bone space.
                    // @TODO: cache this!!!
                    std::vector<mat4s> joint_matrices;
                    animator.get_anim_floored_frame_pose(SIMULATION_TIMER_PROFILE,
                                                         animator.get_is_using_root_motion(),
                                                         joint_matrices);

                    uint32_t joint_idx{ animator.get_model_skin().joint_name_to_idx.at(bone_name) };

                    glm_mat4_mulv3(joint_matrices[joint_idx].raw, position, 1, position);
                }

                // @NOTE: `simulation_transform` could just be MAT4_IDENTITY bc root motion is off.
                //        this would happen if the root motion is on during normal gameplay but off
                //        bc the AFA editor turns off root motion.  -Thea 2026/09/26
                glm_mat4_mulv3(const_cast<vec4*>(simulation_transform), position, 1, position);

                Skeletal_animator::s_play_audio_at_pos_oneshot_fn(argv[0],
                                                                  position,
                                                                  std::stof(argv[2]));
            }
        },
        {
            .cmd{
                .name = "hurtcapsule_attack",
                .desc = "Creates a hurtcapsule and assigns it attack properties."
            },
            .argv{
                {
                    .name = "attack_is_honed",
                    .desc = "if honed, chip damage is taken if not perfectly parried",
                    .type = "bool"
                },
                {
                    .name = "attack_is_unparryable",
                    .desc = "whether can parry the attack",
                    .type = "bool"
                },
                {
                    .name = "attack_is_unguardable",
                    .desc = "whether can guard the attack",
                    .type = "bool"
                },
                {
                    .name = "attack_is_mikiriable",
                    .desc = "whether can mikiri the attack",
                    .type = "bool"
                },
                {
                    .name = "attack_damage",
                    .desc = "damage points",
                    .type = "int"
                },
                {
                    .name = "attack_physical_type",
                    .desc = "0:metalblade  1:metalblademaster  2:woodclub  3:fist",
                    .type = "int"
                },
                {
                    .name = "attack_direction_type",
                    .desc = "0:left  1:right  2:center  3:heavycenter  4:above  5:below",
                    .type = "int"
                },
                {
                    .name = "attack_send_root_motion_multi",
                    .desc = "Multiplier for root motion to send to other char if they take this "
                            "attack",
                    .type = "float"
                },
                {
                    .name = "origin_a",
                    .desc = "First origin of sphere of capsule. Optional bone name to put the vec3 "
                            "in bone space",
                    .type = "bone_vec3"
                },
                {
                    .name = "origin_b",
                    .desc = "Second origin of sphere of capsule. Optional bone name to put the "
                            "vec3 in bone space",
                    .type = "bone_vec3"
                },
                {
                    .name = "radius",
                    .desc = "Radius of capsule",
                    .type = "float"
                },
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 11);

                bool const attack_is_honed{ argv[0] == "1" };
                bool const attack_is_unparryable{ argv[1] == "1" };
                bool const attack_is_unguardable{ argv[2] == "1" };
                bool const attack_is_mikiriable{ argv[3] == "1" };
                int32_t const attack_damage{ std::stoi(argv[4]) };
                int32_t const attack_physical_type{ std::stoi(argv[5]) };
                int32_t const attack_direction_type{ std::stoi(argv[6]) };
                float_t const attack_send_root_motion_multi{ std::stof(argv[7]) };

                std::string origin_a_bone_name;
                vec3 origin_a;
                str_to_bone_vec3(argv[8], origin_a_bone_name, origin_a);

                std::string origin_b_bone_name;
                vec3 origin_b;
                str_to_bone_vec3(argv[9], origin_b_bone_name, origin_b);

                float_t const radius{ std::stof(argv[10]) };

                // Add this to hurtcapsules in animator.
                animator.get_anim_frame_action_data_handle().add_hurtcapsule_for_this_tick(
                    animator,
                    Hitcapsule{
                        .origin_a{ origin_a[0], origin_a[1], origin_a[2] },
                        .origin_b{ origin_b[0], origin_b[1], origin_b[2] },
                        .radius = radius,
                        .connecting_bone_name = origin_a_bone_name,
                        .connecting_bone_name_2 = origin_b_bone_name,
                    },
                    Hurtcapsule_info{
                        .is_persistent = false,
                        .attack_is_honed = attack_is_honed,
                        .attack_is_unparryable = attack_is_unparryable,
                        .attack_is_unguardable = attack_is_unguardable,
                        .attack_is_mikiriable = attack_is_mikiriable,
                        .attack_damage = attack_damage,
                        .attack_physical_type = Hurtcapsule_info::Atk_type(attack_physical_type),
                        .attack_direction_type = Hurtcapsule_info::Atk_dir(attack_direction_type),
                        .attack_send_root_motion_multi = attack_send_root_motion_multi,
                    });
            }
        },
        {
            .cmd{
                .name = "signal_perilous",
                .desc = "Signals that a perilous attack will happen"
            },
            .argv{},
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {
                k_require_argv_count(argv, 0);

                if (!is_first_frame)
                    return;

                Skeletal_animator::s_play_audio_2d_oneshot_fn("perilous.mp3", 1);
                Skeletal_animator::s_signal_perilous_fn();
            }
        },
        {
            .cmd{
                .name = "TEST CMD",
                .desc = "test cmd's desc"
            },
            .argv{
                {
                    .name = "asdasdfasdf",
                    .desc = "jkljkljkl",
                    .type = "bone_vec3"
                },
            },
            .exec_fn = [](Model_animator& animator,
                          uint32_t row_idx,
                          bool is_first_frame,
                          bool is_last_frame,
                          mat4 const simulation_transform,
                          std::vector<std::string> const& argv) {}
        },
    };

    return k_all_cmd_docs;
}

namespace
{
    static std::atomic<double_t> s_sim_timer{ 0 };
}

void TXP::component_internal::Model_animator::advance_sim_timer(float_t delta_time)
{   // @NOTE: this does not pay attention to time-scale (if it is ever implemented) because
    //        `s_sim_timer` is used for expiring queue items, not for the actual animator.
    //          -Thea 2026/01/25
    s_sim_timer += delta_time;
}

std::vector<std::string> TXP::component_internal::Model_animator::get_event_queue_names() const
{
    assert(false);  // hello??? are you used???

    std::vector<std::string> evq_names;
    evq_names.reserve(m_event_queue_name_to_event_queue_map.size());

    for (auto const& [evq_name, _] : m_event_queue_name_to_event_queue_map)
    {
        evq_names.emplace_back(evq_name);
    }

    std::sort(evq_names.begin(), evq_names.end());
    return evq_names;
}

void TXP::component_internal::Model_animator::emplace_event(std::string const& event_queue_name,
                                                            float_t queue_expire_time,
                                                            Event_action_map_arg&& event_action_arg)
{
    auto& ev_queue_queue_items{
        m_event_queue_name_to_event_queue_map.at(event_queue_name).queue_items
    };
    ev_queue_queue_items.emplace_back(s_sim_timer.load() + queue_expire_time,
                                      std::move(event_action_arg));

    if (ev_queue_queue_items.size() > 10)
    {
        // Leave out this calc if this is too expensive.
        size_t stale_item_cnt{ 0 };
        auto const sim_timer_time{ s_sim_timer.load() };

        for (auto const& item : ev_queue_queue_items)
            if (item.queue_expire_time_absolute < sim_timer_time)
                stale_item_cnt++;

        BT_WARNF(
            "Event queue \"%s\" has grown to have a lot of events (maybe flush? or maybe look into "
            "this?).\n"
            "  num items:       %zu\n"
            "  num stale items: %zu",
            event_queue_name.c_str(),
            ev_queue_queue_items.size(),
            stale_item_cnt);
    }
}

void TXP::component_internal::Model_animator::reset_event_queue_watchlist()
{   // Reset back to defaults.
    for (auto& [_, evq] : m_event_queue_name_to_event_queue_map)
    {
        evq.is_watching = false;
        evq.priority = 0;
        evq.event_transition_state_set_as_str = "";
        evq.loop_final_ev_trans_state_set_state = false;
    }
}

bool TXP::component_internal::Model_animator::set_watch_event_queue(
    std::string const& event_queue_name,
    uint32_t priority,
    std::string const& event_transition_state_set_as_str,
    bool loop_final_ev_trans_state_set_state)
{
    auto& evq{ m_event_queue_name_to_event_queue_map.at(event_queue_name) };
    if (!evq.is_watching)
    {
        evq.is_watching = true;
        evq.priority = priority;
        evq.event_transition_state_set_as_str = event_transition_state_set_as_str;
        evq.loop_final_ev_trans_state_set_state = loop_final_ev_trans_state_set_state;
        return true;
    }
    else
    {
        BT_ERRORF(
            "Event queue is already being watched (row %u) while trying to watch it again on row "
            "%u",
            evq.priority,
            priority);
        return false;
    }
}

std::optional<TXP::Animator_state_set> TXP::component_internal::Model_animator::pop_one_state_set()
{
    std::optional<Animator_state_set> state_set{ std::nullopt };

    // Collect watching event queues sorted by priority.
    std::map<uint32_t, Event_queue_data*> sorted_priority_to_state_set_queue;
    for (auto& [_, evq] : m_event_queue_name_to_event_queue_map)
    {
        if (evq.is_watching)
        {
            bool success =
                sorted_priority_to_state_set_queue.emplace(evq.priority, &evq).second;
            if (!success)
            {
                BT_ERRORF("Doubled-up priority level: %u", evq.priority);
                assert(false);
            }
        }
    }

    // Fetch first non-expired state-set (lowest is highest priority).
    auto const sim_timer_time{ s_sim_timer.load() };

    for (auto const& [_, evq] : sorted_priority_to_state_set_queue)
    {
        for (size_t i = 0; i < evq->queue_items.size(); i++)
        {
            if (sim_timer_time <= evq->queue_items[i].queue_expire_time_absolute)
            {
                // Convert state strings to state indices.
                std::string const* state_set_str{ nullptr };

                if (evq->event_transition_state_set_as_str.starts_with("ACTION_MAP_"))
                {
                    bool found_action_map{ false };
                    for (auto const& action_map : m_anim_frame_action_controls->data.action_maps)
                    {
                        if (evq->event_transition_state_set_as_str == action_map.name)
                        {
                            found_action_map = true;

                            auto const& ev_act_arg{ evq->queue_items[i].event_action_arg };
                            int32_t const action_idx{
                                ev_act_arg.action_idx < 0
                                    ? calc_action_map_weighted_action_idx(
                                          action_map,
                                          ev_act_arg.distance_to_target,
                                          callback::calc_random_value_01_exclusive_callback())
                                    : ev_act_arg.action_idx
                            };

                            if (action_idx >= 0)
                                state_set_str = &action_map.actions[action_idx].state_set;
                            break;
                        }
                    }

                    if (!found_action_map)
                    {
                        throw std::runtime_error("Not a valid ACTION MAP");
                    }
                }
                else
                {
                    state_set_str = &evq->event_transition_state_set_as_str;
                }

                if (state_set_str != nullptr)
                {
                    std::vector<uint32_t> anim_state_indices;

                    int32_t str_head{ 0 };
                    for (int32_t str_i = 0; str_i <= state_set_str->size(); str_i++)
                    {
                        switch ((*state_set_str)[str_i])
                        {
                        case ',':
                        case '\0':
                        {
                            // Try emplacing new entry!
                            int32_t str_length{ str_i - str_head };
                            if (str_length >= 1)
                            {
                                uint32_t new_state_idx{ get_animator_state_idx(
                                    state_set_str->substr(str_head, str_length)) };
                                anim_state_indices.emplace_back(new_state_idx);
                            }

                            // Start a new string head now.
                            str_head = str_i + 1;
                            break;
                        }
                        }
                    }
                    anim_state_indices.shrink_to_fit();

                    // Construct state set!!
                    state_set = {
                        .anim_state_indices = std::move(anim_state_indices),
                        .loop_final_state = evq->loop_final_ev_trans_state_set_state,
                    };
                    assert(!state_set->anim_state_indices.empty());
                }

                // Delete this event queue's queue item.
                evq->queue_items.erase(evq->queue_items.begin() + i);
                break;
            }
        }

        // Exit early if state set is found.
        if (state_set.has_value())
            break;
    }

    return state_set;
}


void TXP::component_internal::Model_animator::clear_expired_event_queue_items()
{
    auto sim_timer_time{ s_sim_timer.load() };

    for (auto& [_, evq] : m_event_queue_name_to_event_queue_map)
    {
        size_t pre_delete_size{ evq.queue_items.size() };

        // Remove expired queue items.
        for (int32_t i = evq.queue_items.size() - 1; i >= 0; i--)
        {
            if (sim_timer_time > evq.queue_items[i].queue_expire_time_absolute)
                evq.queue_items.erase(evq.queue_items.begin() + i);
        }

        size_t post_delete_size{ evq.queue_items.size() };
        if (pre_delete_size != post_delete_size)
        {
            BT_TRACEF("Event queue %s : size %zu -> %zu",
                      _.c_str(),
                      pre_delete_size,
                      post_delete_size);
        }
    }
}

// Please ignore the const_cast's below!! (^_^;)

auto TXP::component_internal::Model_animator::get_profile_time_handle(
    Animator_timer_profile profile) const -> animator_time_t&
{
    switch (profile)
    {
    case RENDERER_TIMER_PROFILE:   return const_cast<animator_time_t&>(m_rend_time);

    default:
        assert(false);
        return *reinterpret_cast<animator_time_t*>(0xDEADBEEF);
        break;
    }
}

auto TXP::component_internal::Model_animator::get_profile_frame_handle(
    Animator_timer_profile profile) const -> animator_frame_t&
{
    switch (profile)
    {
    case SIMULATION_TIMER_PROFILE: return const_cast<animator_frame_t&>(m_sim_frame);

    default:
        assert(false);
        return *reinterpret_cast<animator_frame_t*>(0xDEADBEEF);
        break;
    }
}

auto TXP::component_internal::Model_animator::get_profile_prev_frame_handle(
    Animator_timer_profile profile) const -> animator_frame_t&
{
    switch (profile)
    {
    case SIMULATION_TIMER_PROFILE: return const_cast<animator_frame_t&>(m_sim_prev_frame);

    default:
        assert(false);
        return *reinterpret_cast<animator_frame_t*>(0xDEADBEEF);
        break;
    }
}

void TXP::component_internal::Model_animator::execute_command_code(cmd_code_t const& cmd_code,
                                                                   uint32_t row_idx,
                                                                   bool is_reg_first_frame,
                                                                   bool is_reg_last_frame)
{
    auto const& cmd_docs{ get_control_command_codes_documentation() };
    bool executed{ false };
    for (auto const& cmd_doc : cmd_docs)
    {
        if (cmd_code.cmd_name == cmd_doc.cmd.name)
        {   // Execute this cmd.
            cmd_doc.exec_fn(*this,
                            row_idx,
                            is_reg_first_frame,
                            is_reg_last_frame,
                            m_cached_simulation_transform,
                            cmd_code.argv);
            executed = true;
            break;
        }
    }

    if (!executed)
    {
        BT_ERRORF("Executing cmd code not found: \"%s\"", cmd_code.cmd_name.c_str());
        assert(false);
    }
}

bool TXP::component_internal::Model_animator::change_state_set_state_idx_goto_next(bool reset_count)
{
    uint32_t from_state_copy{ m_current_state_set_state_idx.load() };
    uint32_t to_state{ reset_count ? 0 : from_state_copy + 1 };

    std::lock_guard<std::mutex> lock{ m_current_state_set.mutex };
    uint32_t num_states_in_state_set = m_current_state_set.state_set.anim_state_indices.size();
    assert(num_states_in_state_set >= 1);

    if (!reset_count && to_state >= num_states_in_state_set)
    {   // No transition.
        // @NOTE: no transition for last transition since animator will detect whether to loop or
        //   pause at end, with this function having no responsibility in that.
        //     -Thea 2026/01/23
        return false;
    }

    // Do state idx transition.
    if (!(to_state < num_states_in_state_set))
    {
        BT_ERRORF("Invalid state-set state idx: %u (when there are %u in the state-set)",
                  to_state,
                  num_states_in_state_set);
        assert(false);
        return false;
    }
    if (m_current_state_set_state_idx
            .compare_exchange_strong(from_state_copy,
                                     to_state))
    {   // Reset all time profiles.
        reset_time();
    }

    // Successful transition!
    return true;
}

int32_t TXP::component_internal::Model_animator::calc_action_map_weighted_action_idx(
    anim_frame_action::Runtime_data_controls::Data::Action_map const& action_map,
    float_t const distance_to_target,
    float_t const random_value_01) const
{
    assert(random_value_01 >= 0 && random_value_01 < 1);

    // Find the action index.
    float_t weights_total{ 0 };
    for (auto const& action : action_map.actions)
        if (action.min_max_range.first <= distance_to_target &&
            distance_to_target <= action.min_max_range.second && action.weight >= 1e-6f)
            weights_total += action.weight;

    float_t random_scaled{ random_value_01 * weights_total };
    for (int32_t i = 0; i < action_map.actions.size(); i++)
    {
        auto const& action{ action_map.actions[i] };

        if (action.min_max_range.first <= distance_to_target &&
            distance_to_target <= action.min_max_range.second && action.weight >= 1e-6f)
        {
            float_t const action_weight{ action.weight };

            if (random_scaled <= action_weight)
                return i;

            random_scaled -= action_weight;
        }
    }

    // No action possible.
    BT_WARNF("No action possible at distance %.3f", distance_to_target);
    return -1;
}

auto TXP::component_internal::Model_animator::get_animator_state_info_from_current_state_set() const
    -> Pair_state_set_info
{
    std::lock_guard<std::mutex> lock{ m_current_state_set.mutex };

    auto const& sss_indices{ m_current_state_set.state_set.anim_state_indices };

    // In case of bad/unset state-set, return invalid info.
    if (sss_indices.empty())
    {
        BT_WARN("Empty state-set detected!");
        return { .animator_state_idx = (uint32_t)-1,
                 .loop = false };
    }

    auto cur_sss_idx{ m_current_state_set_state_idx.load() };
    auto is_final_state{ cur_sss_idx == sss_indices.size() - 1 };

    return { .animator_state_idx = sss_indices[cur_sss_idx],
             .loop = is_final_state && m_current_state_set.state_set.loop_final_state };
}

TXP::anim_tmpl_types::Animator_variable&
TXP::component_internal::Model_animator::find_animator_variable(std::string const& var_name)
{
    return const_cast<anim_tmpl_types::Animator_variable&>(find_animator_variable_const(var_name));
}

TXP::anim_tmpl_types::Animator_variable const&
TXP::component_internal::Model_animator::find_animator_variable_const(
    std::string const& var_name) const
{
    for (auto& anim_var : m_animator_variables)
        if (anim_var.var_name == var_name)
        {   // Found variable!
            return anim_var;
        }

    // Crash the program when don't find the var.
    assert(false);
    throw std::runtime_error(("Did not find var name: " + var_name).c_str());
}

auto TXP::component_internal::Model_animator::calc_blend_value_of_blendtree(
    anim_tmpl_types::Animator_state const& anim_state) const -> Blend_value_result
{   // Look for two animations that are closest.
    float_t blend_var_value{ get_float_variable(anim_state.blend_var) };

    std::map<float_t, uint32_t> distance_to_anim_idx_map;
    for (auto const& blend_anim : anim_state.blend_anims)
    {
        distance_to_anim_idx_map.emplace(std::abs(blend_anim.value - blend_var_value),
                                            blend_anim.animation_idx);
    }
    assert(distance_to_anim_idx_map.size() >= 2);

    std::vector<std::pair<float_t, uint32_t>> influencing_distance_and_anim_idx_pairs;
    influencing_distance_and_anim_idx_pairs.reserve(2);
    for (auto it : distance_to_anim_idx_map)
    {
        influencing_distance_and_anim_idx_pairs.emplace_back(it.first, it.second);
        if (influencing_distance_and_anim_idx_pairs.size() >= 2)
            break;
    }

    // Blend motions.
    float_t blend_t;
    {
        float_t total_weight{ influencing_distance_and_anim_idx_pairs[0].first +
                                influencing_distance_and_anim_idx_pairs[1].first };
        blend_t = (influencing_distance_and_anim_idx_pairs[0].first / total_weight);
    }

    return { influencing_distance_and_anim_idx_pairs[0].second,
             influencing_distance_and_anim_idx_pairs[1].second,
             blend_t };
}
