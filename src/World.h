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
/// the sun light colour, 0 to 1. depth holds the linear view depth in metres, owned by the game.
/// precipitation is the weather's rain or snow intensity and precipitationMix the snow share, 0 for rain. fieldOfView is
/// the vertical field of view in radians.
/// </remarks>
struct View
{
    float right[3]{}, up[3]{}, back[3]{}, origin[3]{};
    float projection[16]{};
    float sun[3]{};
    float sunColor[3]{};
    float precipitation{}, precipitationMix{};
    float fieldOfView{};
    float jitter[2]{}; // The NDC offset of the game's projection this frame, from TAA.
    ID3D10ShaderResourceView* depth{};
    ID3D10ShaderResourceView* submergedDepth{};
    bool hasSun{};
    bool depthCurrent{true}; // False when the game skipped its depth pass this frame and depth holds an older frame.
};

/// <summary>Why a view read stopped, or Ready.</summary>
enum class ViewStatus
{
    Ready,
    NoCameraManager,
    NoCamera,
    BadTransform,
    BadFieldOfView,
    Fault,
};

/// <summary>Reads the current camera and sun from the supported JC2 executable. Leaves depth null.</summary>
/// <remarks>
/// aspect is the render width over height. The projection is built from the camera's vertical field of view and the
/// scene's 0.5 m to 50 km depth range. A missing environment leaves hasSun false.
/// </remarks>
ViewStatus ReadView(const BYTE* image, float aspect, View& view) noexcept;

/// <summary>Reads the weather's precipitation intensity and its snow share, 0 to 1. Returns false while no environment is loaded.</summary>
bool ReadPrecipitation(const BYTE* image, float& intensity, float& snowShare) noexcept;

/// <summary>Reads the unit direction from the camera towards the sun. Returns false while no environment is loaded.</summary>
bool ReadSun(const BYTE* image, float (&sun)[3]) noexcept;
}
