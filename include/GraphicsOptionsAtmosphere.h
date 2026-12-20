#pragma once

// Runtime atmosphere control for JC2 Graphics Options 0.10.0 and later. GraphicsOptionsAtmosphereV2 needs 0.10.3. Find the export at runtime:
//
//   auto set = reinterpret_cast<GraphicsOptionsSetAtmosphereFn>(
//       GetProcAddress(GetModuleHandleW(L"JC2GraphicsOptions.asi"), GRAPHICS_OPTIONS_SET_ATMOSPHERE));
//
// Values only scale features the player has turned on: Height Fog, Volumetric Clouds and the Enhanced or Physical Sky.

/// <summary>Atmosphere values a weather mod sets. Fill every field.</summary>
/// <remarks>
/// size is sizeof(GraphicsOptionsAtmosphereV1). fogDensity multiplies the Height Fog density, 1 for stock, 0 to 50.
/// fogColor tints the height fog and the volumetric cloud ambient by fogColorWeight, linear 0 to 1, weight 0 for
/// stock. cloudCoverage sets the volumetric cloud base coverage from 0 to 1 before the Volumetric Clouds setting
/// scales it, or follows the game's rain when negative. haze multiplies the enhanced sky's haze, 1 for stock, 0 to 10.
/// </remarks>
struct GraphicsOptionsAtmosphereV1
{
    unsigned size;
    float fogDensity;
    float fogColor[3];
    float fogColorWeight;
    float cloudCoverage;
    float haze;
};

/// <summary>Atmosphere values with the fog height. Fill every field.</summary>
/// <remarks>
/// size is sizeof(GraphicsOptionsAtmosphereV2). fogHeight multiplies the Height Fog scale height, 1 for stock, 0.05 to
/// 10. Below 1 the fog sinks towards the sea and valleys and thickens there for the same density.
/// </remarks>
struct GraphicsOptionsAtmosphereV2
{
    unsigned size;
    float fogDensity;
    float fogColor[3];
    float fogColorWeight;
    float cloudCoverage;
    float haze;
    float fogHeight;
};

/// <summary>Sets the atmosphere, or restores stock values when atmosphere is null. Callable from any thread.</summary>
/// <remarks>
/// Takes a V1 or, cast to V1, a V2, told apart by size. Returns 0 when size does not match either. Values outside their
/// range are clamped.
/// </remarks>
using GraphicsOptionsSetAtmosphereFn = int(__cdecl*)(const GraphicsOptionsAtmosphereV1* atmosphere);

#define GRAPHICS_OPTIONS_SET_ATMOSPHERE "GraphicsOptionsSetAtmosphere"
