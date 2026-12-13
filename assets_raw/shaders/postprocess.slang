#language slang 2026

cbuffer Uniforms
{
    Texture2D<half4> color_image;
    Texture2D<float> depth_image;
    Texture2D<half4> clouds_image;
    Texture3D<half4> volum_fog_propagated_image;
    Texture2D<float4> ui_image;
    WTexture2D<float4> dest_image;
}


#define MANUAL_SRGB 1

half3 uncharted_2_tonemap(half3 color)
{
    float A = 0.15;
    float B = 0.50;
    float C = 0.10;
    float D = 0.20;
    float E = 0.02;
    float F = 0.30;
    float W = 11.2;
    return half3(((color * (A * color + C * B) + D * E) / (color * (A * color + B) + D * F))
                 - E / F);
}

half4 tonemap(half4 color, float exposure, float gamma)
{
    half3 outcol = uncharted_2_tonemap(half3(color.rgb * exposure));
    outcol = half3(outcol * (1.0 / uncharted_2_tonemap(half3(11.2))));
    return half4(pow(outcol, half3(1.0f / gamma)), color.a);
}

half4 srgb_to_linear(half4 srgb_in)
{
#ifdef MANUAL_SRGB
  #ifdef SRGB_FAST_APPROXIMATION
    float3 lin_out = pow(srgb_in.xyz, float3(2.2));
  #else // SRGB_FAST_APPROXIMATION
    float3 bLess = step(float3(0.04045), srgb_in.xyz);
    float3 lin_out = lerp(srgb_in.xyz / float3(12.92),
                          pow((srgb_in.xyz + float3(0.055)) / float3(1.055), float3(2.4)),
                          bLess);
  #endif // SRGB_FAST_APPROXIMATION
    return half4(half3(lin_out), srgb_in.w);
#else // MANUAL_SRGB
    return srgb_in;
#endif // MANUAL_SRGB
}

half3 apply_vignette(const half3 in_color, const half2 screen_uv)
{
    static const half vignette_strength = 0.75h;
    half dist_from_center = min(1.0h, length(screen_uv) - 0.5h);
    return lerp(in_color, half3(0), dist_from_center * vignette_strength);
}

float calc_depth_at_screen_pos(uint3 thread_idx)
{
    // Get nearest z value in depth image.
    const int3 sample_pos = int3(thread_idx.x, thread_idx.y, 0);

    float depth = -1;
    depth = max(depth, depth_image.Load(sample_pos, int2(0, 0)));

    return depth;
}

float depth_to_lut_sample_depth(const float depth,
                                const float4x4 inv_cam_proj,
                                const float cam_z_far)
{
    const float4 viewspace_pos = mul(inv_cam_proj, float4(0, 0, depth, 1));
    float eye_depth = (-viewspace_pos.z / viewspace_pos.w);

    const float k_multi = (cam_z_far / log(cam_z_far + 1));
    eye_depth = log(eye_depth + 1) * k_multi;

    return min(1.0 - 1e-6, eye_depth / cam_z_far);
}

// @NOTE: this is slightly different from `sample_3d_texture_trilinear()` in volumetric_fog_per_depth_slice.slang
half4 sample_3d_texture_trilinear(const Texture3D<half4> image,
                                  const float3 sample_uvw,
                                  const uint3 image_dimensions)
{
    // return image.Load(int4(sample_uvw * image_dimensions, 0));

    const float3 sample_uvw_inflated = (sample_uvw * image_dimensions);
    const int3 sample_uvw_inflated_floored = (int3)floor(sample_uvw_inflated);
    const int3 sample_uvw_inflated__ceiled = (int3)ceil(sample_uvw_inflated);

    const float3 interps = (sample_uvw_inflated - sample_uvw_inflated_floored);  // gives just the decimal part

    const int3 sam_uvw_inf_f_mod = clamp(sample_uvw_inflated_floored, int3(0), image_dimensions - int3(1));
    const int3 sam_uvw_inf_c_mod = clamp(sample_uvw_inflated__ceiled, int3(0), image_dimensions - int3(1));
    // const int3 sam_uvw_inf_f_mod = (sample_uvw_inflated_floored % image_dimensions);
    // const int3 sam_uvw_inf_c_mod = (sample_uvw_inflated__ceiled % image_dimensions);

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


[shader("compute")]
[numthreads(16, 16, 1)]
void compute_main(uniform uint32_t do_full_postprocess,
                  uniform float exposure,
                  uniform float gamma,
                  uniform float cam_z_far,  // @NOTE: this is how far out the LUT goes
                  uniform float4x4 inv_cam_proj,
                  uint3 thread_idx : SV_DispatchThreadID,
                  uint3 local_thread_idx : SV_GroupThreadID)
{
    uint color_image_w, color_image_h;
    color_image.GetDimensions(color_image_w, color_image_h);

    if (thread_idx.x < color_image_w && thread_idx.y < color_image_h)
    {
        // Tonemap HDR image.
        half4 raw_color = color_image.Load(thread_idx);
        half3 color = srgb_to_linear(tonemap(raw_color, exposure, gamma)).rgb;
        color = clamp(color, half3(0), half3(1));

        // Vignette.
        if (bool(do_full_postprocess))
        {
            half2 screen_uv = half2(half(thread_idx.x) / half(color_image_w),
                                    half(thread_idx.y) / half(color_image_h));
            screen_uv = screen_uv * 2 - 1;

            color = apply_vignette(color, screen_uv);
        }

        // Incorporate UI.
        half4 clouds_color = half4(0);
        half4 fog_color = half4(0);
        half4 ui_color = half4(0);
        if (bool(do_full_postprocess))
        {
            clouds_color = clouds_image.Load(thread_idx / 2);

            {
                const float2 screen_pos = float2(((float)thread_idx.x / (float)color_image_w) * 2 - 1,
                                                 ((float)thread_idx.y / (float)color_image_h) * 2 - 1);
                const float depth = calc_depth_at_screen_pos(thread_idx);

                uint32_t volum_fog_propagated_image_w,
                         volum_fog_propagated_image_h,
                         volum_fog_propagated_image_d;
                volum_fog_propagated_image.GetDimensions(volum_fog_propagated_image_w,
                                                         volum_fog_propagated_image_h,
                                                         volum_fog_propagated_image_d);

                float3 fog_uvw = float3((float)thread_idx.x / (float)color_image_w,
                                        (float)thread_idx.y / (float)color_image_h,
                                        depth_to_lut_sample_depth(depth, inv_cam_proj, cam_z_far));

                fog_color = sample_3d_texture_trilinear(volum_fog_propagated_image, fog_uvw, uint3(volum_fog_propagated_image_w, volum_fog_propagated_image_h, volum_fog_propagated_image_d));
                // fog_color = volum_fog_propagated_image.Load(
                //     int4(fog_uvw.x * volum_fog_propagated_image_w,
                //          fog_uvw.y * volum_fog_propagated_image_h,
                //          fog_uvw.z * volum_fog_propagated_image_d,
                //          0));
                fog_color.a = (1.0h - fog_color.a);
            }

            ui_color = half4(ui_image.Load(thread_idx));
        }
        color = lerp(color, clouds_color.rgb, clouds_color.a);
        color = lerp(color, fog_color.rgb, fog_color.a);
        color = lerp(color, ui_color.rgb, ui_color.a);

        // Spit it out!
        dest_image.Store(uint2(thread_idx.x, thread_idx.y), float4(color, 1.0));
    }
}
