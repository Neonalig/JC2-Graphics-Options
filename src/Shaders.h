#pragma once

#include <Windows.h>
#include <d3d10_1.h>

namespace graphics
{
using ShaderLog = void (*)(const char* message);

/// <summary>Replaces stock pixel shaders with extended versions as the game creates them.</summary>
/// <remarks>
/// fade is the depth fade distance in metres for additive light glow sprites, or 0 to keep them stock.
/// Call once per device, before the game creates its shaders. Hooks ID3D10Device::CreatePixelShader in the device's
/// own vtable and gives the device a private vtable that forwards every call except PSSetShader and
/// OMSetRenderTargets. Returns false when the hooks could not be placed.
/// </remarks>
bool InstallShaderSwaps(ID3D10Device* device, float fade, ShaderLog logger);
}
