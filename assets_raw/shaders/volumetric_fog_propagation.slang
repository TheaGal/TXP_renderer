#language slang 2026

cbuffer Uniforms
{
    Texture3D<float4> volum_fog_per_depth_slice_image;
    WTexture3D<float4> dest_image;
}


float density_to_transmittance(const float density)
{
    return exp(-density);
}


static const uint k_debug_render = 0;  // @DEBUG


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

            if (k_debug_render == 0)
            {
                // Propagate fog value.
                accum_color_rgb_density_a +=
                    volum_fog_per_depth_slice_image.Load(int4(sample_pos, 0));
            }
            else if (k_debug_render == 1)
            {
                // @DEBUG: just copy each slice.
                accum_color_rgb_density_a =
                    volum_fog_per_depth_slice_image.Load(int4(sample_pos, 0));
            }
            else if (k_debug_render == 2)
            {
                // @DEBUG: insert debug value into each slice.
                static const float3 debug_vals[4] = {
                    float3(1, 0, 0),
                    float3(0, 1, 0),
                    float3(0, 0, 1),
                    float3(1, 0, 1),
                };
                accum_color_rgb_density_a = float4(debug_vals[i % 4], 0.693147);  // exp(-0.693147) == 0.5
            }

            dest_image.Store(sample_pos,
                             float4(accum_color_rgb_density_a.rgb,
                                    density_to_transmittance(accum_color_rgb_density_a.a)));
        }
    }
}
