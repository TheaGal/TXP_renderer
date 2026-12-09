#language slang 2026

cbuffer Uniforms
{
    Texture3D<float4> volum_fog_per_depth_slice_image;
    WTexture3D<float4> dest_image;
}


// float3 calc_raymarch_pos_at_depth(float4x4 inv_cam_projview,
//                                   float2 screen_pos,
//                                   float depth)
// {
//     float4 raymarch_pos;
//     {
//         raymarch_pos = float4(screen_pos, depth, 1);
//         raymarch_pos = mul(inv_cam_projview, raymarch_pos);
//         raymarch_pos /= raymarch_pos.w;
//     }

//     return raymarch_pos.xyz;
// }

// float calc_depth_at_screen_pos(uint3 thread_idx)
// {
//     // Get nearest z value in depth image.
//     // @TODO: if this is already precalc then this wouldn't be needed!
//     const int3 sample_pos = int3(thread_idx.x * 12, thread_idx.y * 12, 0);  // since 1/12 of the size
//     // const int3 sample_pos = int3(thread_idx.x * 2, thread_idx.y * 2, 0);

//     float depth = -1;
//     depth = max(depth, depth_image.Load(sample_pos, int2(0, 0)));
//     // depth = max(depth, depth_image.Load(sample_pos, int2(1, 0)));
//     // depth = max(depth, depth_image.Load(sample_pos, int2(0, 1)));
//     // depth = max(depth, depth_image.Load(sample_pos, int2(1, 1)));

//     // @NOTE: going to just sample the one spot in depth here and if there are visual bugs or anything, they should be easier to spot with this.

//     return depth;
// }

// float inverse_lerp(float min_val, float max_val, float lerp_result_val)
// {
//     float lerp_t = (lerp_result_val - min_val) / (max_val - min_val);
//     return saturate(lerp_t);
// }

// float2 convert_ray_dir_to_lut_uv(const float3 ray_dir)  // @NOTE: `ray_dir` is normalized
// {
//     const float2 euler_angle_x_cossin = float2(length(float2(ray_dir.x, ray_dir.z)), ray_dir.y);
//     const float euler_angle_x = atan2(euler_angle_x_cossin.y, euler_angle_x_cossin.x);

//     float euler_angle_y = atan2(ray_dir.z, ray_dir.x);
//     if (euler_angle_y < radians(0))
//         euler_angle_y += radians(360);

//     // Convert euler angles to uv coords.
//     return float2(inverse_lerp(radians(-90), radians(90), euler_angle_x),
//                   inverse_lerp(radians(0), radians(360), euler_angle_y));
// }

// float4 sample_atmos_scat_lut_at_depth(const float2 uv,
//                                       const float depth,
//                                       const float step_distance,
//                                       const float lut_max_depth,
//                                       const uint32_t3 lut_image_dimensions)
// {
//     // @NOTE: RGB is color, A is density which affects transmission.
//     return float4(1, 0, 1, 1);
// }


float density_to_transmittance(const float density)
{
    return exp(-density);
}


[shader("compute")]
[numthreads(16, 16, 1)]
void compute_main(uint3 thread_idx : SV_DispatchThreadID,
                  uint3 local_thread_idx : SV_GroupThreadID)
{
    uint dest_image_w, dest_image_h, dest_image_d;
    dest_image.GetDimensions(dest_image_w, dest_image_h, dest_image_d);

    if (thread_idx.x < dest_image_w && thread_idx.y < dest_image_h && thread_idx.z < 1)
    {
        float4 accum_color_rgb_density_a = float4(0);

        [unroll]  // @NOTE: though `dest_image_d` is unknown technically, maybe a compile-time constant can be supplied??
        for (uint32_t i = 0; i < dest_image_d; i++)
        {
            const uint3 sample_pos = uint3(thread_idx.x, thread_idx.y, i);

            accum_color_rgb_density_a += volum_fog_per_depth_slice_image.Load(int4(sample_pos, 0));

            dest_image.Store(sample_pos,
                             float4(accum_color_rgb_density_a.rgb,
                                    density_to_transmittance(accum_color_rgb_density_a.a)));
        }
    }
}
