#include "camera_internal.h"

#include "btdatecheck.h"
#include "btglm.h"
#include "btlogger.h"
#include "btservice_finder.h"
#include "renderer/types.h"
#include "txp_renderer/input_handler/input_handler.h"
#include "txp_renderer/input_handler/input_key_codes.h"

#include <cassert>
#include <stdexcept>
#include <tracy/Tracy.hpp>
#include <vector>


namespace TXP
{

Camera_internal::Camera_internal()
    : m_input_handler(BT::service_finder::find_service<Input::Input_handler>())
{
    BT_SERVICE_FINDER_ADD_SERVICE(Camera_internal, this);
}

void Camera_internal::set_render_view_sizes(std::vector<Render_view_size> const& rend_view_sizes)
{
    ZoneScoped;

    size_t prev_size{ m_camera_states.size() };

    m_camera_states.resize(rend_view_sizes.size());
    for (size_t i = 0; i < m_camera_states.size(); i++)
    {
        auto& cam_state{ m_camera_states[i] };
        auto const& rend_view_size{ rend_view_sizes[i] };

        if (prev_size < i + 1)
        {   // New camera state needs to be initialized.
            if (i == 0)
            {   // Default for main state.
                cam_state.position = { 0.0, 1.0, -10.0 };
                cam_state.view_direction = { 0.0f, 0.0f, 1.0f };
                cam_state.is_ortho = false;
                cam_state.ortho_size = 10.0f;
                cam_state.z_near = 0.1f;
                cam_state.z_far = 1000.0f;
                cam_state.fov = glm_rad(90.0f);
            }
            else
            {   // Copy from previous valid state.
                size_t copy_idx{ prev_size == 0 ? 0 : prev_size - 1 };
                cam_state = m_camera_states[copy_idx];
            }
        }

        cam_state.aspect = (static_cast<float_t>(rend_view_size.width) /
                            static_cast<float_t>(rend_view_size.height));
    }
}

void Camera_internal::set_controlling_camera(size_t camera_idx)
{
    assert(camera_idx < m_camera_states.size() || camera_idx == k_controlling_camera_state_none);
    m_controlling_camera_state_idx = camera_idx;
    m_ignore_mouse_delta_frames = 1;
}

size_t Camera_internal::get_controlling_camera() const
{
    return m_controlling_camera_state_idx;
}

void Camera_internal::update(float_t delta_time)
{
    ZoneScoped;

    if (m_controlling_camera_state_idx >= m_camera_states.size())
    {
        m_controlling_camera_state_idx = k_controlling_camera_state_none;  // In case dangling, reset.
        return;  // Exit early since camera doesn't exist.
    }

    // Calc look delta.
    vec2 look_delta_raw;
    {
        auto cursor_state{ m_input_handler.get_cursor_pos_state() };
        Input::Cursor_pos_state cursor_delta{ cursor_state.xpos - m_prev_cursor_state.xpos,
                                              cursor_state.ypos - m_prev_cursor_state.ypos };

        if (!m_prev_cursor_state.valid)
        {   // Clear delta.
            cursor_delta.xpos = 0;
            cursor_delta.ypos = 0;
        }

        if (m_ignore_mouse_delta_frames > 0)
        {
            m_ignore_mouse_delta_frames--;

            // Clear delta.
            cursor_delta.xpos = 0;
            cursor_delta.ypos = 0;
        }

        look_delta_raw[0] = cursor_delta.xpos;
        look_delta_raw[1] = cursor_delta.ypos;

        // Update previous state.
        m_prev_cursor_state = cursor_state;
    }

    // Tick camera controls.
    if (m_controlling_camera_state_idx == 0)
        update_orbit_cam(look_delta_raw);
    else
        update_fly_cam(look_delta_raw, delta_time);

    // Update bound cams if the setting is checked.
    if (m_bind_main_cam_and_first_scene_cam && m_controlling_camera_state_idx <= 1)
    {
        bool const success = copy_cam_transform(m_controlling_camera_state_idx == 0 ? 0 : 1,
                                                m_controlling_camera_state_idx == 0 ? 1 : 0);
        if (!success)
        {
            BT_WARN("Canceling main cam and first scene cam binding.");
            m_bind_main_cam_and_first_scene_cam = false;
        }
    }
}

void Camera_internal::calc_cam_matrices()
{
    ZoneScoped;

    std::vector<Cam_matrix> cam_matrices;
    cam_matrices.reserve(m_camera_states.size());

    for (auto const& cam : m_camera_states)
    {
        Cam_matrix new_cam_matrix;

        if (cam.is_ortho)
        {   // Calculate orthographic projection matrix.
            glm_ortho(-cam.ortho_size * cam.aspect,
                      cam.ortho_size * cam.aspect,
                      -cam.ortho_size,
                      cam.ortho_size,
                      cam.z_far,  // Reverse depth.
                      cam.z_near,
                      new_cam_matrix.projection);
            new_cam_matrix.projection[1][1] *= -1.0f;  // Fix neg-Y issue.
        }
        else
        {   // Calculate projection matrix.
            glm_perspective(cam.fov,
                            cam.aspect,
                            cam.z_far,  // Reverse depth.
                            cam.z_near,
                            new_cam_matrix.projection);
            new_cam_matrix.projection[1][1] *= -1.0f;  // Fix neg-Y issue.
        }

        // Calculate view matrix.
        vec3 up{ 0.0f, 1.0f, 0.0f };
        if (std::abs(cam.view_direction.x) < 1e-6f &&
            std::abs(cam.view_direction.y) > 0.5f &&
            std::abs(cam.view_direction.z) < 1e-6f)
        {
            glm_vec3_copy(vec3{ 0.0f, 0.0f, 1.0f }, up);
        }

        vec3 cam_position;
        btglm_rvec3_to_vec3(cam.position.raw, cam_position);

        if (glm_vec3_max(cam_position) > 2500.0f ||
            glm_vec3_min(cam_position) < -2500.0f)  // @NOTE: this is a forced crash to ensure that I work on this issue someday in the future.  -Thea 2026/03/03
            throw std::runtime_error(
                "@THEA: you need to figure out origin shifting for the camera position. It's "
                "degraded too much at this point.");

        vec3 center;
        glm_vec3_add(cam_position, const_cast<float_t*>(cam.view_direction.raw), center);
        glm_lookat(cam_position, center, up, new_cam_matrix.view);

        // Write camera position.
        glm_vec3_copy(cam_position, new_cam_matrix.camera_position);

        cam_matrices.emplace_back(std::move(new_cam_matrix));
    }

    m_camera_matrices = std::move(cam_matrices);
}

std::vector<Cam_matrix> const& Camera_internal::get_calcd_cam_matrices() const
{
    return m_camera_matrices;
}

float_t Camera_internal::get_main_cam_aspect() const
{
    if (m_camera_states.empty())
    {
        BT_WARN("No camera states, just going to use 1 as default. Fix this if you feel like it.");
        return 1;
    }

    return m_camera_states.front().aspect;
}

void Camera_internal::get_main_cam_znear_zfar(vec2 out_znear_zfar) const
{
    if (m_camera_states.empty())
    {
        BT_WARN("No camera states, just going to return. Fix this if you feel like it.");
        return;
    }

    out_znear_zfar[0] = m_camera_states.front().z_near;
    out_znear_zfar[1] = m_camera_states.front().z_far;
}

void Camera_internal::set_position(size_t const idx, rvec3 const position)
{
    if (m_camera_states.empty())
    {
        BT_ERROR("No camera states, cant set cam pos. Canceling.");
        return;
    }

    btglm_rvec3_copy(position, m_camera_states[idx].position.raw);
}

void Camera_internal::get_position(size_t const idx, rvec3 out_position) const
{
    if (m_camera_states.empty())
    {
        BT_WARN(
            "No camera states, just going to use zero vector as default. Fix this if you feel like "
            "it.");
        btglm_rvec3_copy(rvec3{ 0, 0, 0 }, out_position);
        return;
    }

    btglm_rvec3_copy(m_camera_states[idx].position.raw, out_position);
}

void Camera_internal::set_view_direction(size_t const idx, vec3 const direction)
{
    if (m_camera_states.empty())
    {
        BT_ERROR("No camera states, cant set view dir. Canceling.");
        return;
    }

    glm_vec3_copy(const_cast<float_t*>(direction), m_camera_states[idx].view_direction.raw);
}

void Camera_internal::get_view_direction(size_t const idx, vec3 out_cam_view_direction) const
{
    if (m_camera_states.empty())
    {
        BT_WARN(
            "No camera states, just going to use Z-forward vector as default. Fix this if you feel "
            "like it.");
        glm_vec3_copy(vec3{ 0, 0, 1 }, out_cam_view_direction);
        return;
    }

    glm_vec3_copy(const_cast<float_t*>(m_camera_states[idx].view_direction.raw),
                  out_cam_view_direction);
}

bool Camera_internal::is_main_cam_follow_orbit() const
{
    return (get_controlling_camera() == 0);
}

void Camera_internal::set_main_cam_follow_orbit_cam_offset_distance(float_t const offset_distance)
{
    m_orbit_cam_offset_distance = offset_distance;
}

float_t Camera_internal::get_main_cam_follow_orbit_cam_offset_distance() const
{
    return m_orbit_cam_offset_distance;
}

void Camera_internal::set_main_cam_follow_orbit_follow_pos(vec3 const follow_position)
{
    glm_vec3_copy(const_cast<float_t*>(follow_position), m_orbit_follow_position);
}

void Camera_internal::get_main_cam_follow_orbit_follow_pos(vec3 out_position) const
{
    glm_vec3_copy(const_cast<float_t*>(m_orbit_follow_position), out_position);
}

void Camera_internal::set_main_cam_follow_orbit_orbits(vec2 const orbit_angles)
{
    glm_vec2_copy(const_cast<float_t*>(orbit_angles), m_orbits);

    m_orbits[1] = glm_clamp(m_orbits[1],
                            -m_max_orbit_y - m_orbit_cam_angle_offset_y,
                            m_max_orbit_y - m_orbit_cam_angle_offset_y);
}

void Camera_internal::get_main_cam_follow_orbit_orbits(vec2 out_orbit_angles) const
{
    glm_vec2_copy(const_cast<float_t*>(m_orbits), out_orbit_angles);
}

void Camera_internal::set_main_cam_follow_orbit_cam_angle_offset_euler(vec3 const offset_angles)
{
    m_orbit_cam_angle_offset_y = offset_angles[0];
    glm_euler_yxz(const_cast<float_t*>(offset_angles), m_orbit_cam_angle_offset_rotation);
}

bool Camera_internal::copy_cam_transform(uint32_t const src_cam_idx, uint32_t const dest_cam_idx)
{
    if (m_camera_states.size() <= std::max(src_cam_idx, dest_cam_idx))
    {
        BT_WARN("Not enough camera states to copy camera transform. Canceling.");
        return false;
    }

    auto const& src_cam{ m_camera_states[src_cam_idx] };
    auto& dest_cam{ m_camera_states[dest_cam_idx] };

    btglm_rvec3_copy(src_cam.position.raw, dest_cam.position.raw);
    glm_vec3_copy(const_cast<float_t*>(src_cam.view_direction.raw), dest_cam.view_direction.raw);

    return true;
}

bool& Camera_internal::bind_main_cam_and_first_scene_cam_handle()
{
    return m_bind_main_cam_and_first_scene_cam;
}

void Camera_internal::update_fly_cam(vec2 look_delta_raw, float_t delta_time)
{
    auto& camera{ m_camera_states[m_controlling_camera_state_idx] };

    // Get input.
    auto key_w_state{ m_input_handler.get_keyboard_key_state(BT_KEY_W) };
    auto key_a_state{ m_input_handler.get_keyboard_key_state(BT_KEY_A) };
    auto key_s_state{ m_input_handler.get_keyboard_key_state(BT_KEY_S) };
    auto key_d_state{ m_input_handler.get_keyboard_key_state(BT_KEY_D) };
    auto key_e_state{ m_input_handler.get_keyboard_key_state(BT_KEY_E) };
    auto key_q_state{ m_input_handler.get_keyboard_key_state(BT_KEY_Q) };

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Move camera with camera delta.
    vec2 cooked_cam_delta;
    glm_vec2_scale(look_delta_raw, m_look_sensitivity, cooked_cam_delta);

    vec3 world_up{ 0.0f, 1.0f, 0.0f };
    vec3 world_down{ 0.0f, -1.0f, 0.0f };

    // Update camera view direction with input.
    vec3 facing_direction_right;
    glm_cross(camera.view_direction.raw,
              world_up,
              facing_direction_right);
    glm_normalize(facing_direction_right);

    mat4 rotation = GLM_MAT4_IDENTITY_INIT;
    glm_rotate(rotation, glm_rad(-cooked_cam_delta[1]), facing_direction_right);

    vec3 new_view_direction;
    glm_mat4_mulv3(rotation,
                   camera.view_direction.raw,
                   0.0f,
                   new_view_direction);

    if (glm_vec3_angle(new_view_direction, world_up) > glm_rad(5.0f) &&
        glm_vec3_angle(new_view_direction, world_down) > glm_rad(5.0f))
    {
        glm_vec3_copy(new_view_direction, camera.view_direction.raw);
    }

    glm_mat4_identity(rotation);
    glm_rotate(rotation, glm_rad(-cooked_cam_delta[0]), world_up);
    glm_mat4_mulv3(rotation,
                   camera.view_direction.raw,
                   0.0f,
                   camera.view_direction.raw);

    // @NOTE: Need a normalization step at the end to prevent float inaccuracy over time.
    glm_vec3_normalize(camera.view_direction.raw);

    ////////////////////////////////////////////////////////////////////////////////////////////////
    // Move camera position with keys.
    vec2 cooked_mvt;
    glm_vec2_scale(
        vec2{ key_d_state.pressed == key_a_state.pressed ? 0.0f
                                                         : (key_d_state.pressed ? 1.0f : -1.0f),
              key_w_state.pressed == key_s_state.pressed ? 0.0f
                                                         : (key_w_state.pressed ? 1.0f : -1.0f) },
        m_fly_speed * delta_time,
        cooked_mvt);

    vec3 cam_delta_f;
    glm_vec3_scale(camera.view_direction.raw, cooked_mvt[1], cam_delta_f);
    rvec3 cam_delta_r;
    cam_delta_r[0] = cam_delta_f[0];
    cam_delta_r[1] = cam_delta_f[1];
    cam_delta_r[2] = cam_delta_f[2];
    btglm_rvec3_add(camera.position.raw, cam_delta_r, camera.position.raw);

    glm_vec3_scale(facing_direction_right, cooked_mvt[0], cam_delta_f);
    cam_delta_r[0] = cam_delta_f[0];
    cam_delta_r[1] = cam_delta_f[1];
    cam_delta_r[2] = cam_delta_f[2];
    btglm_rvec3_add(camera.position.raw, cam_delta_r, camera.position.raw);

    // Moving camera along Y-axis directly.
    camera.position.y +=
        (key_e_state.pressed == key_q_state.pressed ? 0.0f : (key_e_state.pressed ? 1.0f : -1.0f)) *
        m_fly_speed * delta_time;
}

void Camera_internal::update_orbit_cam(vec2 look_delta_raw)
{
    auto& camera{ m_camera_states[m_controlling_camera_state_idx] };

    // Set new orbit values.
    float_t look_delta_x{ look_delta_raw[0] * m_orbit_sensitivity_x };
    float_t look_delta_y{ look_delta_raw[1] * m_orbit_sensitivity_y };

    m_orbits[0] -= look_delta_x;
    btglm_angle_normalize(m_orbits[0], glm_rad(0.0f), glm_rad(360.0f));

    m_orbits[1] += look_delta_y;
    m_orbits[1] = glm_clamp(m_orbits[1],
                            -m_max_orbit_y - m_orbit_cam_angle_offset_y,
                            m_max_orbit_y - m_orbit_cam_angle_offset_y);

    // Calculate look offset.
    vec3 const cam_offset_pos{ 0, 0, -m_orbit_cam_offset_distance };

    vec3 offset_from_follow_obj;
    glm_vec3_copy(const_cast<float_t*>(cam_offset_pos), offset_from_follow_obj);

    mat4 look_rotation;
    glm_euler_yxz(vec3{ m_orbits[1], m_orbits[0], 0.0f }, look_rotation);
    glm_mat4_mulv3(look_rotation, offset_from_follow_obj, 0.0f, offset_from_follow_obj);

    // Position camera transform.
    vec3 temp_cam_position;
    glm_vec3_copy(m_orbit_follow_position, temp_cam_position);
    glm_vec3_add(temp_cam_position, offset_from_follow_obj, temp_cam_position);
    btglm_vec3_to_rvec3(temp_cam_position, camera.position.raw);

    glm_vec3_negate_to(const_cast<float_t*>(cam_offset_pos), camera.view_direction.raw);
    glm_mat4_mulv3(m_orbit_cam_angle_offset_rotation,
                   camera.view_direction.raw,
                   0.0f,
                   camera.view_direction.raw);
    glm_mat4_mulv3(look_rotation, camera.view_direction.raw, 0.0f, camera.view_direction.raw);
    glm_vec3_normalize(camera.view_direction.raw);
}

}  // namespace TXP
