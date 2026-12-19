#pragma once

#include <Windows.h>
#include <d3d10_1.h>
#include <algorithm>

namespace graphics
{
/// <summary>Returns the sampler description with the bias added to its mip level of detail.</summary>
/// <remarks>
/// Only samplers that minify a mipmapped texture with a linear or anisotropic filter change.
/// Comparison (shadow map) samplers, point minification and samplers limited to one mip level are returned unchanged.
/// The result stays within the D3D10 range of -16 to 15.99.
/// </remarks>
inline D3D10_SAMPLER_DESC Biased(D3D10_SAMPLER_DESC desc, float bias)
{
    const auto filter = static_cast<unsigned>(desc.Filter);
    const bool comparison = (filter & 0x80u) != 0;
    const bool linearMinify = (filter & 0x10u) != 0;
    if (bias == 0.0f || comparison || !linearMinify || !(desc.MaxLOD > desc.MinLOD))
        return desc;
    desc.MipLODBias = std::clamp(desc.MipLODBias + bias, -16.0f, 15.99f);
    return desc;
}

using LogLine = void (*)(const char* message);
using DeviceCreated = void (*)(ID3D10Device* device);

/// <summary>Watches the game's D3D10 device creation.</summary>
/// <remarks>
/// Call once at startup, before the game creates its device. Hooks the executable's delay-load slot for
/// d3dx10_42!D3DX10CreateDevice. A nonzero mip bias also hooks ID3D10Device::CreateSamplerState in the device's vtable
/// and adds the bias to every sampler <see cref="Biased"/> changes. <paramref name="created"/> runs for each new device.
/// Returns false when the hook could not be placed.
/// </remarks>
bool WatchDevice(BYTE* image, float mipBias, DeviceCreated created, LogLine log);
}
