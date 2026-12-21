#language slang 2026

cbuffer Uniforms
{
    Texture3D<half4> atmos_scat_lut_image;
    Texture2D<float> depth_image;
    Texture2D<float> shadow_atlas_texture;
    WTexture3D<half4> dest_image;
}


struct Directional_light
{
    float4 direction_xyz_intensity_w;
    float4 color;
};

struct Directional_light_shadow
{
    float4x4 light_projection;
    float4x4 light_view;
    float2 shadow_atlas_uv_min;
    float2 shadow_atlas_uv_max;
    uint32_t pcf_radius;
    uint32_t pad0[3];
};

struct Point_light
{
    float4 position_xyz_intensity_w;
    float4 color;
};

struct Lighting_data
{
    Directional_light directional_light;
    Directional_light_shadow directional_shadows[4];
    float4 directional_shadow_splits;
    float4 directional_shadow_split_band_widths;
    Point_light point_lights[128];
    uint32_t num_point_lights;
};


float3 calc_raymarch_pos_at_depth(float4x4 inv_cam_projview,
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
}

float calc_depth_at_screen_pos(uint3 thread_idx)
{
    // Get _furthest_ z value in depth image.
    // @TODO: if this is already precalc then this wouldn't be needed!

    float depth = 1;
    [unroll]
    for (uint i = 0; i <= 12; i++)
        [unroll]
        for (uint j = 0; j <= 12; j++)
        {
            const int3 sample_pos = int3((thread_idx.x * 12) + i, (thread_idx.y * 12) + j, 0);  // since 1/12 of the size
            depth = min(depth, depth_image.Load(sample_pos));  // @NOTE: min() for furthest
        }

    return depth;
}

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


/// Interleaved gradient noise.
// @COPYPASTA
float compute_interleaved_gradient_noise(const float2 fragcoord)
{
    return frac(52.9829189 * frac(0.06711056 * fragcoord.x + 0.00583715 * fragcoord.y));
}

static const float PI = 3.14159265359;

/// Samples shadow.
// @COPYPASTA
// @NOTE: not pcf!!
float sample_shadow_pcf(const float2 uv_coords,
                        const int32_t pcf_radius,
                        const float light_view_space_depth)
{
    float shadow = 1;

    constexpr float one_texel = 1.0 / 4096.0;  // @HARDCODE

    constexpr uint32_t k_num_vogel_samples = 1;  // @CHANGED
    constexpr float k_vogel_sample_factor = 1.0 / k_num_vogel_samples;

    // @CHANGED
    uint2 shad_atlas_tex_size;
    shadow_atlas_texture.GetDimensions(shad_atlas_tex_size.x, shad_atlas_tex_size.y);

    [unroll]
    for (uint32_t i = 0; i < k_num_vogel_samples; i++)
    {
        // @CHANGED
        const float shadow_tex_depth =
            shadow_atlas_texture.Load(int3(int2(uv_coords * shad_atlas_tex_size), 0)).r;
        // const float shadow_tex_depth =
        //     shadow_atlas_texture.SampleLevelZero(
        //         uv_coords + float2(vogel_pos.x * one_texel, vogel_pos.y * one_texel)).r;

        if (shadow_tex_depth < light_view_space_depth)
            shadow -= k_vogel_sample_factor;  // in shadow!
    }

    return shadow;
}

/// Calculates UV coords and samples a cascade's shadow.
// @COPYPASTA
float sample_shadow_at_cascade(float3 world_pos,
                               Directional_light_shadow directional_shadows[4],
                               uint32_t cascade_idx)
{
    // Calc shadow depth.
    const float4 frag_pos = mul(directional_shadows[cascade_idx].light_view,
                                float4(world_pos, 1));
    const float light_view_space_depth = frag_pos.z;

    // Calc shadow uv.
    const float4 clip_pos = mul(directional_shadows[cascade_idx].light_projection, frag_pos);

    const float2 uv_raw = clip_pos.xy * 0.5 + float2(0.5);

    const float2 uv_coords = lerp(directional_shadows[cascade_idx].shadow_atlas_uv_min,
                                  directional_shadows[cascade_idx].shadow_atlas_uv_max,
                                  uv_raw);

    // Check if in shadow.
    const int32_t pcf_radius = directional_shadows[cascade_idx].pcf_radius;
    return sample_shadow_pcf(uv_coords, pcf_radius, light_view_space_depth);
}

/// Calculates shadow of directional light.
// @COPYPASTA
float calc_directional_shadow_cheap(float3 world_pos,
                                    const float eye_depth,
                                    const float raymarch_step_size,
                                    Directional_light_shadow directional_shadows[4],
                                    float4 directional_shadow_splits,
                                    const float2 fragcoord)
{
    const float view_depth = eye_depth +
                                 (raymarch_step_size *
                                      compute_interleaved_gradient_noise(fragcoord));

    float shadow = 1;
    if (view_depth < directional_shadow_splits.w)
    {
        // Calc which cascade to look.
        uint32_t cascade_idx;

        [unroll]
        for (int32_t i = 4 - 1; i >= 0; i--)
        {
            if (i == 4 - 1 || view_depth < directional_shadow_splits[i])
            {
                cascade_idx = i;
            }
        }

        shadow = sample_shadow_at_cascade(world_pos, directional_shadows, cascade_idx);
    }

    return shadow;
}


half4 sample_3d_texture_trilinear(const Texture3D<half4> image,
                                  const float3 sample_uvw,
                                  const uint3 lut_image_dimensions)
{
    const float3 sample_uvw_inflated = (sample_uvw * lut_image_dimensions) + float3(0.5);
    const int3 sample_uvw_inflated_floored = (int3)floor(sample_uvw_inflated);
    const int3 sample_uvw_inflated__ceiled = (int3)ceil(sample_uvw_inflated);

    const float3 interps = (sample_uvw_inflated - sample_uvw_inflated_floored);  // gives just the decimal part

    const int3 sam_uvw_inf_f_mod = (sample_uvw_inflated_floored % lut_image_dimensions);
    const int3 sam_uvw_inf_c_mod = (sample_uvw_inflated__ceiled % lut_image_dimensions);

    const half4 c000 = image.Load(int4(sam_uvw_inf_f_mod.x, sam_uvw_inf_f_mod.y, sam_uvw_inf_f_mod.z, 0));
    const half4 c010 = image.Load(int4(sam_uvw_inf_f_mod.x, sam_uvw_inf_c_mod.y, sam_uvw_inf_f_mod.z, 0));
    const half4 c100 = image.Load(int4(sam_uvw_inf_c_mod.x, sam_uvw_inf_f_mod.y, sam_uvw_inf_f_mod.z, 0));
    const half4 c110 = image.Load(int4(sam_uvw_inf_c_mod.x, sam_uvw_inf_c_mod.y, sam_uvw_inf_f_mod.z, 0));
    const half4 c001 = image.Load(int4(sam_uvw_inf_f_mod.x, sam_uvw_inf_f_mod.y, sam_uvw_inf_c_mod.z, 0));
    const half4 c011 = image.Load(int4(sam_uvw_inf_f_mod.x, sam_uvw_inf_c_mod.y, sam_uvw_inf_c_mod.z, 0));
    const half4 c101 = image.Load(int4(sam_uvw_inf_c_mod.x, sam_uvw_inf_f_mod.y, sam_uvw_inf_c_mod.z, 0));
    const half4 c111 = image.Load(int4(sam_uvw_inf_c_mod.x, sam_uvw_inf_c_mod.y, sam_uvw_inf_c_mod.z, 0));

    const float4 c00 = lerp(c000, c001, interps.z);
    const float4 c01 = lerp(c010, c011, interps.z);
    const float4 c10 = lerp(c100, c101, interps.z);
    const float4 c11 = lerp(c110, c111, interps.z);

    const float4 c0 = lerp(c00, c01, interps.y);
    const float4 c1 = lerp(c10, c11, interps.y);

    const float4 c = lerp(c0, c1, interps.x);

    return (half4)c;
}

half4 sample_atmos_scat_lut_at_depth(const float3 world_pos,
                                     const float2 uv,
                                     const float eye_depth,
                                     Lighting_data* light_data,
                                     const float step_distance,
                                     const float lut_max_depth,
                                     const uint32_t3 lut_image_dimensions)
{
    // @NOTE: RGB is color, A is density which affects transmission.
    half4 color_transmission;

    static const uint32_t k_atmos_scat_sample_mode = 0;
    if (k_atmos_scat_sample_mode == 0)
    {
        // Normal render.
        const float3 sample_uvw = float3(uv, eye_depth / lut_max_depth);
        color_transmission = sample_3d_texture_trilinear(atmos_scat_lut_image,
                                                         sample_uvw,
                                                         lut_image_dimensions);
        // color_transmission = atmos_scat_lut_image.Load(uint4(lut_image_dimensions * sample_uvw, 0));

        const float shadow =
            calc_directional_shadow_cheap(world_pos,
                                          eye_depth,
                                          step_distance,
                                          light_data->directional_shadows,
                                          light_data->directional_shadow_splits,
                                          uv);

        color_transmission.a *= (step_distance * 0.001 * shadow);
    }
    else if (k_atmos_scat_sample_mode == 1)
    {
        // @DEBUG: purple color with constant density (controlled for step distance).
        color_transmission = float4(1, 0, 1, step_distance * 0.0001);
    }

    return color_transmission;
}

float lut_sample_depth_to_eye_depth(const float lut_sample_depth, const float cam_z_far)
{
    // @NOTE: inverse of `depth_to_lut_sample_depth()`'s algorithm.
    // @REF: https://www.desmos.com/calculator/g6zvnlwxox
    return (pow(cam_z_far + 1, lut_sample_depth) - 1);
    // return (pow(cam_z_far + 1, lut_sample_depth / cam_z_far) - 1);
}


static const uint k_debug_render = 0;  // @DEBUG


[shader("compute")]
[numthreads(16, 16, 1)]
void compute_main(uniform float4x4 inv_cam_projview,
                  uniform float3 cam_position,
                  uniform float cam_z_far,  // @NOTE: this is how far out the LUT goes
                  uniform Lighting_data* light_data,
                  uint3 thread_idx : SV_DispatchThreadID,
                  uint3 local_thread_idx : SV_GroupThreadID)
{
    uint dest_image_w, dest_image_h, dest_image_d;
    dest_image.GetDimensions(dest_image_w, dest_image_h, dest_image_d);

    if (thread_idx.x < dest_image_w && thread_idx.y < dest_image_h && thread_idx.z < dest_image_d)
    {
        const float2 screen_pos = float2(((float)thread_idx.x / (float)dest_image_w) * 2 - 1,
                                         ((float)thread_idx.y / (float)dest_image_h) * 2 - 1);

        // Calc raymarching start props.
        uint32_t raymarch_num_steps;
        float3 raymarch_start_pos;
        float raymarch_pos_z;
        float3 raymarch_dir;
        float raymarch_step_dist;
        {
            // 1 for reverse depth
            // @NOTE: this is not meant to be linear; it's meant to follow a logarithmic Z slicing
            //        since it gets put thru the inverse camera projview.  -Thea 2026/12/08
            // float start_depth = lerp(1.0, 0.0, (float)thread_idx.z / (float)dest_image_d);
            // float end_depth = lerp(1.0, 0.0, (float)(thread_idx.z + 1) / (float)dest_image_d);

            // const float depth = calc_depth_at_screen_pos(thread_idx);

            // const float3 raymarch_start_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
            //                                                              screen_pos,
            //                                                              start_depth);
            // const float3 raymarch_end_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
            //                                                            screen_pos,
            //                                                            end_depth);
            // const float3 raymarch_depth_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
            //                                                              screen_pos,
            //                                                              depth);

            raymarch_start_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
                                                            screen_pos,
                                                            1.0);  // 1 for reverse depth

            const float depth = calc_depth_at_screen_pos(thread_idx);
            const float3 raymarch_depth_pos = calc_raymarch_pos_at_depth(inv_cam_projview,
                                                                         screen_pos,
                                                                         depth);

            const float full_raymarch_dist = distance(raymarch_start_pos, raymarch_depth_pos);

            // Convert depth slice to eye depth.
            float start_eye_depth =
                lut_sample_depth_to_eye_depth((float)thread_idx.z / (float)dest_image_d, cam_z_far);
            float end_eye_depth =
                lut_sample_depth_to_eye_depth((float)(thread_idx.z + 1) / (float)dest_image_d,
                                              cam_z_far);

            // Make sure eye depth doesn't exceed full raymarch distance.
            start_eye_depth = min(start_eye_depth, full_raymarch_dist);
            end_eye_depth = min(end_eye_depth, full_raymarch_dist);




            // start_depth = max(start_depth, depth);  // get closer-to-camera depth val
            // end_depth = max(end_depth, depth);

            // const float raymarch_start_dist = distance(cam_position, raymarch_start_pos);
            // const float raymarch_end_dist = distance(cam_position, raymarch_end_pos);

            // Prep this raymarch.
            raymarch_num_steps = 0;
            // static const float k_step_distance = 1;  // @TODO: have this increase distance if started raymarch beyond a certain distance
            // raymarch_num_steps =
            //     (uint32_t)ceil((raymarch_end_dist - 1e-3 - raymarch_start_dist) /
            //                        k_step_distance);

            if (start_eye_depth + 1e-3 < end_eye_depth)
            // if (raymarch_num_steps > 0)
            {
                raymarch_num_steps = 1;
                raymarch_pos_z = start_eye_depth;
                raymarch_dir = normalize(raymarch_depth_pos - raymarch_start_pos);
                raymarch_step_dist = (end_eye_depth - start_eye_depth) / raymarch_num_steps;
                // raymarch_pos_z = raymarch_start_dist;
                // raymarch_dir = normalize(raymarch_end_pos - raymarch_start_pos);
                // raymarch_step_dist = (raymarch_end_dist - raymarch_start_dist) / raymarch_num_steps;
            }
        }

        // Do raymarch, collecting color and density.
        const float2 lut_uv = convert_ray_dir_to_lut_uv(raymarch_dir);

        uint lut_image_w, lut_image_h, lut_image_d;
        atmos_scat_lut_image.GetDimensions(lut_image_w, lut_image_h, lut_image_d);

        half4 color_rgb_density_a = half4(0);

        [loop]
        for (uint32_t i = 0; i < raymarch_num_steps; i++)
        {
            color_rgb_density_a +=
                sample_atmos_scat_lut_at_depth(raymarch_start_pos + (raymarch_dir * raymarch_pos_z),
                                               lut_uv,
                                               raymarch_pos_z,
                                               light_data,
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
            // @DEBUG: different color if passed or failed depth check.
            dest_image.Store(thread_idx.xyz, raymarch_num_steps > 0 ? half4(1, 0, 0, 1)
                                                                    : half4(1, 0, 0, 1));
        }
        else if (k_debug_render == 2)
        {
            // Error color.
            dest_image.Store(thread_idx.xyz, half4(1, 0, 1, 1));
        }
    }
}
