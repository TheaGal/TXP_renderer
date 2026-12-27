#pragma once

#include "btglm.h"
#include "entt/entity/fwd.hpp"

#include <string>


namespace TXP
{
namespace debug
{

// Callbacks.
void set_callbacks_and_references(entt::registry& reg,
                                  std::function<entt::entity()>&& create_ecs_entity_callback,
                                  std::function<void(entt::entity)>&& destroy_ecs_entity_callback);

using debug_model_id_t = uint64_t;

enum Material_type : uint32_t
{
    PHYSICS_STANDABLE_WIREFRAME,
    PHYSICS_UNSTANDABLE_WIREFRAME,
    SELECTED_WIREFRAME,

    NUM_MATERIAL_TYPES
};

/// Adds render job for a model.
debug_model_id_t emplace_debug_model(std::string const& model_name, Material_type material);

/// Adds render job for a model's submesh.
debug_model_id_t emplace_debug_model_submesh(std::string const& model_name,
                                             std::string const& submesh_name,
                                             Material_type material);

/// Removes render job for a model.
void remove_debug_model(debug_model_id_t model_id);

/// Updates transform of model.
void update_debug_model_transform(debug_model_id_t model_id, mat4 transform);

/// Line struct.
struct Debug_line
{
    vec3 pos1;
    vec3 pos2;
    vec4 color1;
    vec4 color2;
};
static_assert(offsetof(Debug_line, color1) % k_vec4_alignment == 0);
static_assert(offsetof(Debug_line, color2) % k_vec4_alignment == 0);

/// Submits one debug line for a certain amount of time.
void emplace_debug_line(Debug_line&& line, float_t timeout);

/// Submits a set of debug lines for a grid for a certain amount of time.
void emplace_debug_line_based_grid(vec3 const origin,
                                   float_t const rot_euler_y,
                                   float_t timeout);

/// Emplaces a capsule made up of a bunch of debug lines in a batch into the pool. Only one color
/// param is provided for consistency.
///
/// @NOTE: `origin_a` and `origin_b` are the same operation of `BT::Hitcapsule`, in that
/// imagining the capsule as a sphere with `radius` that glides along a line segment with start
/// and end points `origin_a` and `origin_b` is the best way to imagine how the params work.
void emplace_debug_line_based_capsule(vec3 const origin_a,
                                      vec3 const origin_b,
                                      float_t radius,
                                      vec4 const color,
                                      float_t timeout);

/// Updates timeout times and swap buffers.
void update_debug_render_jobs_threadsafe(float_t delta_time);

} // namespace debug
} // namespace TXP
