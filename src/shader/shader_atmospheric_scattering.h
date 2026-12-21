#pragma once

#include <cstddef>
#include <memory>


namespace TXP
{

class Camera_internal;  // Forward decl.

namespace Shader
{

/// Raymarching atmospheric scattering to generate a 3D LUT (amortized).
class Shader_atmospheric_scattering
{
public:
    static constexpr char const* k_name{ "atmospheric_scattering" };

    Shader_atmospheric_scattering(void* graphics);
    ~Shader_atmospheric_scattering();

    void compute(Camera_internal const& camera, void* render_view_param);

private:
    struct Impl;
    std::unique_ptr<Impl> m_pimpl;
};

}  // namespace Shader
}  // namespace TXP
