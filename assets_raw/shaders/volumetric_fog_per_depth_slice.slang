#language slang 2026

cbuffer Uniforms
{
    Texture3D<float4> atmos_scat_lut_image;
    Texture2D<float> depth_image;  // @TODO: make this half res in the future!
    WTexture3D<float4> dest_image;
}


// float3 calc_start_raymarch_pos(//float3 voxel_grid_origin,
//                                float4x4 inv_cam_projview,
//                                float2 screen_pos)
// {
//     return calc_end_raymarch_pos(//voxel_grid_origin,
//                                  inv_cam_projview,
//                                  screen_pos,
//                                  1.0);  // 1 for reverse depth
// }

float3 calc_raymarch_pos_at_depth(//float3 voxel_grid_origin,
// float3 calc_end_raymarch_pos(//float3 voxel_grid_origin,
                             float4x4 inv_cam_projview,
                             float2 screen_pos,
                             float depth)
{
    float4 raymarch_pos;
    {
        raymarch_pos = float4(screen_pos, depth, 1);
        raymarch_pos = mul(inv_cam_projview, raymarch_pos);
        raymarch_pos /= raymarch_pos.w;
    }

    return raymarch_pos.xyz;
    // return (raymarch_pos.xyz - voxel_grid_origin);
}

float calc_depth_at_screen_pos(uint3 thread_idx)
{
    // Get nearest z value in depth image.
    // @TODO: if this is already precalc then this wouldn't be needed!
    const int3 sample_pos = int3(thread_idx.x * 12, thread_idx.y * 12, 0);  // since 1/12 of the size
    // const int3 sample_pos = int3(thread_idx.x * 2, thread_idx.y * 2, 0);

    float depth = -1;
    depth = max(depth, depth_image.Load(sample_pos, int2(0, 0)));
    // depth = max(depth, depth_image.Load(sample_pos, int2(1, 0)));
    // depth = max(depth, depth_image.Load(sample_pos, int2(0, 1)));
    // depth = max(depth, depth_image.Load(sample_pos, int2(1, 1)));

    // @NOTE: going to just sample the one spot in depth here and if there are visual bugs or anything, they should be easier to spot with this.

    return depth;
}

// float2 intersect_aabb(float3 ray_origin, float3 one_over_ray_dir, float3 aabb_min, float3 aabb_max)
// {
//     float2 t_minmax = float2(0, 1.#INF);

//     [unroll]
//     for (uint i = 0; i < 3; i++)
//     {
//         float t1 = (aabb_min[i] - ray_origin[i]) * one_over_ray_dir[i];
//         float t2 = (aabb_max[i] - ray_origin[i]) * one_over_ray_dir[i];
//         t_minmax.x = max(t_minmax.x, min(t1, t2));
//         t_minmax.y = min(t_minmax.y, max(t1, t2));
//     }

//     return t_minmax;
// }

float inverse_lerp(float min_val, float max_val, float lerp_result_val)
{
    float lerp_t = (lerp_result_val - min_val) / (max_val - min_val);
    return saturate(lerp_t);
}

float2 convert_ray_dir_to_lut_uv(const float3 ray_dir)  // @NOTE: `ray_dir` is normalized
{
    const float2 euler_angle_x_cossin = float2(length(float2(ray_dir.x, ray_dir.z)), ray_dir.y);
    const float euler_angle_x = atan2(euler_angle_x_cossin.y, euler_angle_x_cossin.x);

    float euler_angle_y = atan2(ray_dir.z, ray_dir.x);
    if (euler_angle_y < radians(0))
        euler_angle_y += radians(360);

    // Convert euler angles to uv coords.
    return float2(inverse_lerp(radians(-90), radians(90), euler_angle_x),
                  inverse_lerp(radians(0), radians(360), euler_angle_y));
}

float4 sample_atmos_scat_lut_at_depth(const float2 uv,
                                      const float depth,
                                      const float step_distance,
                                      const float lut_max_depth,
                                      const uint32_t3 lut_image_dimensions)
{
    // @NOTE: RGB is color, A is density which affects transmission.
}

// struct Voxel_grid_info
// {
//     uint3 grid_dimensions;
//     float voxel_size;
//     float one_over_voxel_size;
// };

// uint3 calc_voxel_coord(Voxel_grid_info voxel_grid_info, float3 raymarch_pos)
// {
//     float3 grid_pos_f = (raymarch_pos * voxel_grid_info.one_over_voxel_size);

//     int3 grid_pos_i = int3(grid_pos_f);
//     max(grid_pos_i, int3(0));
//     min(grid_pos_i, voxel_grid_info.grid_dimensions - int3(1));

//     return uint3(grid_pos_i);
// }

// uint sample_voxel_at_coord(uint3 voxel_coord)
// {
//     const int4 sample_pos = int4(voxel_coord.x, voxel_coord.y, voxel_coord.z, 0);

//     float raw_val = voxel_grid.Load(sample_pos);
//     return uint(raw_val * 255);
// }

// float traverse(inout uint3 voxel_coord,
//                float voxel_size,
//                float3 raymarch_pos,
//                float3 raymarch_dir,
//                float3 one_over_raymarch_dir)
// {
//     // Find target planes.
//     float3 target_planes = float3(voxel_coord * voxel_size);
//     if (raymarch_dir.x > 0)
//         target_planes.x += voxel_size;
//     if (raymarch_dir.y > 0)
//         target_planes.y += voxel_size;
//     if (raymarch_dir.z > 0)
//         target_planes.z += voxel_size;

//     // Find intersect t for each plane.
//     float3 t_max = float3(
//         (target_planes.x - raymarch_pos.x) * one_over_raymarch_dir.x,
//         (target_planes.y - raymarch_pos.y) * one_over_raymarch_dir.y,
//         (target_planes.z - raymarch_pos.z) * one_over_raymarch_dir.z);
    
//     float chosen_t_max_abs;
//     if (t_max.x < t_max.y)
//     {
//         if (t_max.x < t_max.z)
//         {
//             chosen_t_max_abs = abs(t_max.x);
//             voxel_coord.x += sign(raymarch_dir.x);
//         }
//         else // t_max.z <= t_max.x
//         {
//             chosen_t_max_abs = abs(t_max.z);
//             voxel_coord.z += sign(raymarch_dir.z);
//         }
//     }
//     else // t_max.y <= t_max.x
//     {
//         if (t_max.y < t_max.z)
//         {
//             chosen_t_max_abs = abs(t_max.y);
//             voxel_coord.y += sign(raymarch_dir.y);
//         }
//         else // t_max.z <= t_max.y
//         {
//             chosen_t_max_abs = abs(t_max.z);
//             voxel_coord.z += sign(raymarch_dir.z);
//         }
//     }

//     return chosen_t_max_abs;
// }


static const uint k_debug_render = 1;  // @DEBUG


[shader("compute")]
[numthreads(16, 16, 16)]
void compute_main(uniform float4x4 inv_cam_projview,
                  uniform float3 cam_position,
                  uniform float cam_z_far,  // @NOTE: this is how far out the LUT goes
                  uint3 thread_idx : SV_DispatchThreadID,
                  uint3 local_thread_idx : SV_GroupThreadID)
{
    // Voxel_grid_info voxel_grid_info;
    // voxel_grid_info.voxel_size = voxel_size;
    // voxel_grid_info.one_over_voxel_size = (1.0 / voxel_size);

    // voxel_grid.GetDimensions(voxel_grid_info.grid_dimensions.x,
    //                          voxel_grid_info.grid_dimensions.y,
    //                          voxel_grid_info.grid_dimensions.z);

    uint dest_image_w, dest_image_h, dest_image_d;
    dest_image.GetDimensions(dest_image_w, dest_image_h, dest_image_d);

    if (thread_idx.x < dest_image_w && thread_idx.y < dest_image_h && thread_idx.z < dest_image_d)
    {
        const float2 screen_pos = float2(((float)thread_idx.x / (float)dest_image_w) * 2 - 1,
                                         ((float)thread_idx.y / (float)dest_image_h) * 2 - 1);

        // Calc raymarching start props.
        // float3 raymarch_pos;
        // float3 raymarch_dir;
        // float3 one_over_raymarch_dir;
        // float raymarch_dist;
        uint32_t raymarch_num_steps;
        float raymarch_pos_z;
        float3 raymarch_dir;
        float raymarch_step_dist;
        {
            // 1 for reverse depth
            float start_depth = lerp(1.0, 0.0, (float)thread_idx.z / (float)dest_image_d);
            float end_depth = lerp(1.0, 0.0, (float)(thread_idx.z + 1) / (float)dest_image_d);

            const float depth = calc_depth_at_screen_pos(thread_idx);

            start_depth = max(start_depth, depth);  // get closer-to-camera depth val
            end_depth = max(end_depth, depth);

            const float3 raymarch_start_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
                                                                         screen_pos,
                                                                         start_depth);
            const float3 raymarch_end_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
                                                                       screen_pos,
                                                                       end_depth);

            const float raymarch_start_dist = distance(cam_position, raymarch_start_pos);
            const float raymarch_end_dist = distance(cam_position, raymarch_end_pos);

            // Prep this raymarch.
            static const float k_step_distance = 1;  // @TODO: have this increase distance if started raymarch beyond a certain distance
            raymarch_num_steps =
                (uint32_t)ceil((raymarch_end_dist - 1e-3 - raymarch_start_dist) /
                                   k_step_distance);
            
            if (raymarch_num_steps > 0)
            {
                raymarch_pos_z = raymarch_start_dist;
                raymarch_dir = normalize(raymarch_end_pos - raymarch_start_pos);
                raymarch_step_dist = (raymarch_end_dist - raymarch_start_dist) / raymarch_num_steps;
            }

            // // // Ensure that depth used is marginally closer than the camera's z-near.
            // // if (depth > 1.0 - 1e-6)
            // //     return;

            // float3 raymarch_end_pos = calc_end_raymarch_pos(inv_cam_projview,
            //                                                 screen_pos,
            //                                                 depth);

            // raymarch_dir = normalize(raymarch_end_pos - raymarch_pos);

            // [unroll]
            // for (uint i = 0; i < 3; i++)
            // {
            //     one_over_raymarch_dir[i] =
            //         (abs(raymarch_dir[i]) < 1e-9 ? 1.#INF : 1.0 / raymarch_dir[i]);
            // }

        }

        // // Find intersection w AABB for voxel field.
        // float2 aabb_t_minmax = intersect_aabb(raymarch_pos,
        //                                       one_over_raymarch_dir,
        //                                       float3(0),
        //                                       voxel_grid_info.voxel_size *
        //                                           voxel_grid_info.grid_dimensions);
        // if (aabb_t_minmax.x > aabb_t_minmax.y ||
        //     aabb_t_minmax.x > raymarch_dist)
        // {
        //     // No intersection w aabb or blocked by depth.
        //     dest_image.Store(thread_idx.xy, float4(0, 0, 0, 0));
        //     return;
        // }

        // raymarch_dist = min(raymarch_dist, aabb_t_minmax.y);

        // // Get first voxel position.
        // raymarch_pos += (raymarch_dir * aabb_t_minmax.x);
        // float traversed_dist = aabb_t_minmax.x;

        // uint3 voxel_coord = calc_voxel_coord(voxel_grid_info, raymarch_pos);
        // uint voxel_value = 0;
        // float transmittance = 1;
        // uint32_t iters = 0;

        // [loop]
        // while (iters < 1000 && traversed_dist <= raymarch_dist && (k_debug_render != 1 || voxel_value == 0))
        // {
        //     // @NOTE: sample before traversal to prevent samples when traveling too far.
        //     voxel_value = sample_voxel_at_coord(voxel_coord);
        //     if (k_debug_render == 1 && voxel_value != 0)
        //         break;  // found a hit!

        //     // March forward~!
        //     float t = traverse(voxel_coord,
        //                        voxel_grid_info.voxel_size,
        //                        raymarch_pos,
        //                        raymarch_dir,
        //                        one_over_raymarch_dir);
        //     t = min(t, max(0, raymarch_dist - traversed_dist) + 1e-3);

        //     raymarch_pos += (raymarch_dir * t);
        //     traversed_dist += t;

        //     if (voxel_value != 0)
        //     {
        //         // Mix in density.
        //         const float k_voxel_density = 0.1;
        //         const float light_absorption_through_cloud = 0.2;

        //         const float d = (k_voxel_density * t * light_absorption_through_cloud);

        //         // lightEnergy += density * stepSize * transmittance * (1.0 - exp(-d * 2.0)) * inScatterTransmittance * phaseValue;       // Beer's-Powder approximation (https://www.guerrilla-games.com/media/News/Files/The-Real-time-Volumetric-Cloudscapes-of-Horizon-Zero-Dawn.pdf PAGE 64)
        //         transmittance *= exp(-d);

        //         if (transmittance < 1e-2)
        //             break;
        //     }

        //     iters++;
        // }

        // Do raymarch, collecting color and density.
        const float2 lut_uv = convert_ray_dir_to_lut_uv(raymarch_dir);

        uint lut_image_w, lut_image_h, lut_image_d;
        atmos_scat_lut_image.GetDimensions(lut_image_w, lut_image_h, lut_image_d);

        float4 color_rgb_density_a = float4(0);

        [loop]
        for (uint32_t i = 0; i < raymarch_num_steps; i++)
        {
            color_rgb_density_a +=
                sample_atmos_scat_lut_at_depth(lut_uv,
                                               raymarch_pos_z,
                                               raymarch_step_dist,
                                               cam_z_far,
                                               uint32_t3(lut_image_w, lut_image_h, lut_image_d));
            raymarch_pos_z += raymarch_step_dist;
        }

        if (k_debug_render == 0)
        {
            // Normal render.
            dest_image.Store(thread_idx.xyz, color_rgb_density_a);
        }
        else if (k_debug_render == 1)
        {
            // Error color.
            dest_image.Store(thread_idx.xyz, float4(1, 0, 1, 1));
        }
        // else if (k_debug_render == 1)
        // {
        //     // @DEBUG: just write a debug value of the collided voxel.
        //     dest_image.Store(thread_idx.xy,
        //                     float4((float)voxel_coord.x / (float)voxel_grid_info.grid_dimensions.x,
        //                            (float)voxel_coord.y / (float)voxel_grid_info.grid_dimensions.y,
        //                            (float)voxel_coord.z / (float)voxel_grid_info.grid_dimensions.z,
        //                            voxel_value == 0 ? 0 : 1));
        // }
        // else if (k_debug_render == 2)
        // {
        //     // @DEBUG: show transmittance as fluffy green ball.
        //     // dest_image.Store(thread_idx.xy,
        //     //                 float4(float3(raymarch_dist / 3000.0),
        //     //                        1));
        //     // dest_image.Store(thread_idx.xy,
        //     //                 float4(float3(iters / 1000.0),
        //     //                        1));
        //     dest_image.Store(thread_idx.xy,
        //                     float4(0.5,
        //                            0.75,
        //                            0.25,
        //                            1.0 - transmittance));
        // }
    }
}
