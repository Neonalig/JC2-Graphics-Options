#pragma once

#include <Windows.h>
#include <d3d10.h>

namespace graphics
{
/// <summary>JC2's sea level in world units.</summary>
constexpr float kSeaLevel = 200.0f;

/// <summary>The camera, sun and depth the game used for the current 3D frame.</summary>
/// <remarks>
/// Camera rows follow JC2's row-vector layout: right, up and back are unit axes, origin is the world position.
/// projection is the camera projection in the same layout. sun points from the camera towards the sun and sunColor is
/// the sun light colour, 0 to 1. depth is the game's single-sample copy of the hardware depth buffer, owned by the game.
/// precipitation is the weather's rain or snow intensity and precipitationMix the snow share, 0 for rain.
/// </remarks>
struct View
{
    float right[3]{}, up[3]{}, back[3]{}, origin[3]{};
    float projection[16]{};
    float sun[3]{};
    float sunColor[3]{};
    float precipitation{}, precipitationMix{};
    ID3D10ShaderResourceView* depth{};
    bool hasSun{};
};

/// <summary>Reads the active camera, sun and depth copy from the supported JC2 executable.</summary>
/// <remarks>
/// engine is the CRenderEngine passed to its scene pass slot. Returns false while the camera or depth copy is missing,
/// for example during loading. A missing environment leaves hasSun false.
/// </remarks>
bool ReadView(const BYTE* image, const void* engine, View& view) noexcept;

/// <summary>Reads the unit direction from the camera towards the sun. Returns false while no environment is loaded.</summary>
bool ReadSun(const BYTE* image, float (&sun)[3]) noexcept;
}
