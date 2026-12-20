#pragma once

#include <Windows.h>
#include <d3d10_1.h>

namespace graphics
{
using ShaderLog = void (*)(const char* message);

/// <summary>Which stock shaders to replace.</summary>
/// <remarks>
/// glowEdge is the depth fade width of light glow sprites as a fraction of each sprite's radius, 0 for stock. water and
/// sky are the Water and Sky setting levels, 0 for stock. hideClouds discards the flat cloud layers.
/// </remarks>
struct ShaderOptions
{
    float glowEdge{};
    int water{};
    int sky{};
    bool hideClouds{};

    bool Any() const { return glowEdge > 0.0f || water > 0 || sky > 0 || hideClouds; }
};

/// <summary>Replaces stock shaders with extended versions as the game creates them.</summary>
/// <remarks>
/// Call once per device, before the game creates its shaders. Hooks ID3D10Device::CreateVertexShader and
/// CreatePixelShader in the device's own vtable and gives the device a private vtable that forwards every call except
/// PSSetShader and OMSetRenderTargets. image is the game executable, read for the sun direction. Returns false when a
/// shader does not compile or the hooks could not be placed.
/// </remarks>
bool InstallShaderSwaps(ID3D10Device* device, const ShaderOptions& options, const BYTE* image, ShaderLog logger);
}
