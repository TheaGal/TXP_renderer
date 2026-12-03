#language slang 2026

cbuffer Uniforms
{
    WTexture3D<float4> dest_image;
}


static const float3 SUN_BASE_COLOR = float3(1.0, 0.79, 0.43);
#define PI 3.1415926535897932384626433832795
#define iSteps 16
#define jSteps 8


float2 rsi(float3 r0, float3 rd, float sr)
{
    // RSI from https://gamedev.stackexchange.com/questions/96459/fast-ray-sphere-collision-code
    float b = dot(r0, rd);
    float c = dot(r0, r0) - sr * sr;

    // Exit if r's origin outside s (c > 0) and r pointing away from s (b > 0)
    if (c > 0.0 && b > 0)
        return float2(1e5, -1e5);

    float discr = b * b - c;

    // Neg discriminant corresponds to ray missing sphere
    if (discr < 0.0)
        return float2(1e5, -1e5);

    // Ray now found to intersect sphere, compute smallest t value of intersection
    float discrRoot = sqrt(discr);
    return float2(max(0.0, -b - discrRoot), -b + discrRoot);
}


float4 atmosphere_define_depth(float3 r, float3 r0, float iStepSize, float3 pSun, float iSun, float rPlanet, float rAtmos, float3 kRlh, float kMie, float shRlh, float shMie, float g)
{
    // Initialize the primary ray time.
    float iTime = 0.0;

    // Initialize accumulators for Rayleigh and Mie scattering.
    float3 totalRlh = float3(0,0,0);
    float3 totalMie = float3(0,0,0);

    // Initialize optical depth accumulators for the primary ray.
    float iOdRlh = 0.0;
    float iOdMie = 0.0;

    // Initialize transmittance
    float3 transmittance = float3(1.0);
    const float scaledIStepSize = iStepSize / (rAtmos - rPlanet);

    // Calculate the Rayleigh and Mie phases.
    float mu = dot(r, pSun);
    float mumu = mu * mu;
    float gg = g * g;
    float pRlh = 3.0 / (16.0 * PI) * (1.0 + mumu);
    float pMie = 3.0 / (8.0 * PI) * ((1.0 - gg) * (mumu + 1.0)) / (pow(1.0 + gg - 2.0 * mu * g, 1.5) * (2.0 + gg));

    // Sample the primary ray.
    for (int i = 0; i < iSteps; i++)
    {
        // Calculate the primary ray sample position.
        float3 iPos = r0 + r * (iTime + iStepSize * 0.5);

        // Calculate the height of the sample.
        float iPosLength = length(iPos);
        if (iPosLength > rAtmos)
            continue;       // @NOTE: when outside the atmosphere's sphere, this number gets bonkers. Best just to cancel any calculations if this'll happen here.

        float iHeight = iPosLength - rPlanet;

        // Calculate the optical depth of the Rayleigh and Mie scattering for this step.
        float odStepRlh = exp(-iHeight / shRlh) * iStepSize;
        float odStepMie = exp(-iHeight / shMie) * iStepSize;

        // Accumulate optical depth.
        iOdRlh += odStepRlh;
        iOdMie += odStepMie;

        // Calculate the step size of the secondary ray.
        float jStepSize = rsi(iPos, pSun, rAtmos).y / float(jSteps);

        // Initialize the secondary ray time.
        float jTime = 0.0;

        // Initialize optical depth accumulators for the secondary ray.
        float jOdRlh = 0.0;
        float jOdMie = 0.0;

        // Sample the secondary ray.
        for (int j = 0; j < jSteps; j++)
        {
            // Calculate the secondary ray sample position.
            float3 jPos = iPos + pSun * (jTime + jStepSize * 0.5);

            // Calculate the height of the sample.
            float jHeight = length(jPos) - rPlanet;

            // Accumulate the optical depth.
            jOdRlh += exp(-jHeight / shRlh) * jStepSize;
            jOdMie += exp(-jHeight / shMie) * jStepSize;

            // Increment the secondary ray time.
            jTime += jStepSize;
        }

        // Calculate attenuation.
        const float3 extinction = -(kMie * (iOdMie + jOdMie) + kRlh * (iOdRlh + jOdRlh));
        const float3 attn = exp(extinction);
        transmittance *= exp(extinction * scaledIStepSize);

        // Accumulate scattering.
        totalRlh += odStepRlh * attn;
        totalMie += odStepMie * attn;

        // Increment the primary ray time.
        iTime += iStepSize;
    }

    // Calculate and return the final color.
    const float3 finalColor = iSun * (pRlh * kRlh * totalRlh + pMie * kMie * totalMie);
    const float3 luma = float3(0.299, 0.587, 0.114);

    // Calculate and return the transmittance.
    //
    // @NOTE: this probably isn't mathematically/physically correct, however due
    // to all sources of local lights (point lights etc.) getting cut out bc of
    // this transmittance equation going to 0 when it's nighttime (makes sense
    // bc transmittance should be how much light from the 'sun' (atmosphere) is
    // getting to the view pixel), I decided that if the luma of the sky pixel is
    // gonna be 0, then the transmittance (this time meaning from your eye to the
    // point where the pixel is on the screen) algorithm should change to reflect
    // the light that *can possibly transmit from the pixel on screen into your eye*
    // ... Which I know is technically incorrect, however hey, it fixed the problem
    // so what I can I say. If you wanna argue with me, email me dawg.  -Thea 2023/11/24
    float transmittanceLuma = dot(transmittance, luma);  // @NOTE: takes the average of the transmittance (has some tradeoffs according to https://sebh.github.io/publications/egsr2020.pdf)
    float finalColorLuma = dot(finalColor, luma);
    return float4(finalColor, max(1.0 - 3.0 * finalColorLuma, transmittanceLuma));
}


float3 atmosphere(float3 r, float3 r0, float2 isectPlanet, float3 pSun, float iSun, float rPlanet, float rAtmos, float3 kRlh, float kMie, float shRlh, float shMie, float g)
{
    // Normalize the sun and view directions.
    r = normalize(r);
    pSun = normalize(pSun);

    // Calculate the step size of the primary ray.
    float2 p = rsi(r0, r, rAtmos);
    p.y = min(p.y, isectPlanet.x);

    // Get r0 to match up with the atmosphere's edge
    r0 = r0 + r * p.x;
    p.y -= p.x;
    p.x = 0.0;

    float iStepSize = (p.y - p.x) / float(iSteps);
    return atmosphere_define_depth(r, r0, iStepSize, pSun, iSun, rPlanet, rAtmos, kRlh, kMie, shRlh, shMie, g).rgb;
}


#if 0
void main()  // fragment
{
    // @TODO: make these uniforms
    float3 mainCameraPosition = float3(0.0, 0.0, 0.0);
    mat3 nightSkyTransform = mat3(1.0);

    // START
    float3 ray_world = normalize(inUVW);

    const float3 r0 = mainCameraPosition + float3(0, 6376e2, 0);
    const float rPlanet = 6361e2;  // 6365e2;
    const float rAtmos  = 6465e2;

    //
    // Render the night sky
    //
    float2 isectPlanet = rsi(r0, ray_world, rPlanet);

        float3 color = atmosphere(
            ray_world,                        // normalized ray direction
            r0,                                // ray origin
            isectPlanet,                    // Intersection with the planet
            consts.lightDir.xyz,                      // position of the sun
            22.0,                           // intensity of the sun
            rPlanet,                        // radius of the planet in meters
            rAtmos,                         // radius of the atmosphere in meters
            float3(5.5e-6, 13.0e-6, 22.4e-6), // Rayleigh scattering coefficient
            21e-6,                          // Mie scattering coefficient
            8e3,                            // Rayleigh scale height
            1.2e3,                          // Mie scale height
            0.758                           // Mie preferred scattering direction
        );

    // Apply exposure
    color = 1.0 - exp(-color);

    // Render sun (use sun_alpha to change if sun appears or not)
    float _sunRadius = length(normalize(ray_world) - normalize(consts.lightDir.xyz));
    if(_sunRadius < consts.sunRadius)
    {
        _sunRadius /= consts.sunRadius;
        float smoothRadius = smoothstep(0, 1, 0.1 / _sunRadius - 0.1);
        color = mix(color, SUN_BASE_COLOR * 4.0, smoothRadius * consts.sun_alpha);
    }

    outColor = float4(color, 1);
}
#endif // 0









#if 0

#version 450

layout (location = 0) in float3 inPos;

layout(push_constant) uniform PushConsts {
    layout (offset = 0) mat4 mvp;
} pushConsts;

layout (location = 0) out float3 outUVW;

out gl_PerVertex {
    float4 gl_Position;
};

void main()  // vertex
{
    outUVW = inPos;
    gl_Position = pushConsts.mvp * float4(inPos.xyz, 1.0);
}

#endif // 0



















[shader("compute")]
[numthreads(32, 32, 1)]
void compute_main(uniform float3 cam_position,
                  uniform float atmosphere_height,
                  uniform uint32_t lut_depth_slice_idx,
                  uniform float3 sun_direction,
                  uniform float sun_radius,
                  uint3 thread_idx : SV_DispatchThreadID,
                  uint3 local_thread_idx : SV_GroupThreadID)
{
    static const float r_planet = 6361e2;  // @HARDCODE
    static const float r_atmos  = (r_planet + atmosphere_height);

    static const float3 r0 = cam_position + float3(0, r_planet, 0);  // float3(0, 6376e2, 0);

    uint dest_image_w, dest_image_h, dest_image_d;
    dest_image.GetDimensions(dest_image_w, dest_image_h, dest_image_d);

    if (thread_idx.x < dest_image_w &&
        thread_idx.y < dest_image_h &&
        lut_depth_slice_idx < dest_image_d)
    {
        const float3 ray_world = normalize(inUVW);
        const float2 intersect_planet = rsi(r0, ray_world, r_planet);

        float3 color = atmosphere(
            ray_world,                         // normalized ray direction
            r0,                                // ray origin
            intersect_planet,                  // intersection with the planet
            sun_direction,                     // direction of the sun
            22.0,                              // intensity of the sun
            r_planet,                          // radius of the planet in meters
            r_atmos,                           // radius of the atmosphere in meters
            float3(5.5e-6, 13.0e-6, 22.4e-6),  // Rayleigh scattering coefficient
            21e-6,                             // Mie scattering coefficient
            8e3,                               // Rayleigh scale height
            1.2e3,                             // Mie scale height
            0.758                              // Mie preferred scattering direction
        );

        color = (1.0 - exp(-color));  // apply exposure

        // Render sun (use sun_alpha to change if sun appears or not)
        float sun_radius = length(normalize(ray_world) - normalize(sun_direction));
        if(sun_radius < consts.sun_radius)
        {
            sun_radius /= consts.sun_radius;
            const float smoothRadius = smoothstep(0, 1, 0.1 / sun_radius - 0.1);
            color = mix(color, SUN_BASE_COLOR * 4.0, smoothRadius * consts.sun_alpha);
        }

        dest_image.Store(uint3(thread_idx.xy, lut_depth_slice_idx), float4(color, 1));
    }
}
