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
