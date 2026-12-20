#pragma once

// Runtime atmosphere control for JC2 Graphics Options 0.10.0 and later. GraphicsOptionsAtmosphereV2 needs 0.10.3 and
// GraphicsOptionsAtmosphereV3 0.12.0 and GraphicsOptionsAtmosphereV4 0.12.3. Find the export at runtime:
//
//   auto set = reinterpret_cast<GraphicsOptionsSetAtmosphereFn>(
//       GetProcAddress(GetModuleHandleW(L"JC2GraphicsOptions.asi"), GRAPHICS_OPTIONS_SET_ATMOSPHERE));
//
// Values only scale features the player has turned on: Height Fog, Volumetric Clouds, the Enhanced or Physical Sky,
// Enhanced Water and Enhanced Precipitation.

/// <summary>Atmosphere values a weather mod sets. Fill every field.</summary>
/// <remarks>
/// size is sizeof(GraphicsOptionsAtmosphereV1). fogDensity multiplies the Height Fog density, 1 for stock, 0 to 50.
/// fogColor, linear 0 to 1, is the haze colour at fogColorWeight 1: it replaces the sky's horizon colour in the Height
/// Fog and its horizon blend, takes over the enhanced sky dome at the dome's brightness (fully at the horizon, 80%
/// overhead), and tints the volumetric cloud ambient at a quarter of the weight. Weight 0 for stock. cloudCoverage sets the volumetric cloud base coverage from 0 to 1 before the Volumetric Clouds setting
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

/// <summary>Atmosphere values with precipitation and wind. Fill every field.</summary>
/// <remarks>
/// size is sizeof(GraphicsOptionsAtmosphereV3). precipitation, 0 to 1, is how hard it rains, snows or blows sand: it
/// sets the Enhanced Precipitation density and the rain rings and roughness on Enhanced Water. Negative follows the
/// game's own rain and snow. snowShare and dustShare, 0 to 1 and together at most 1, are the parts that fall as snow
/// and blow as sand dust; the rest is rain. windSpeed in m/s, 0 to 40, sets the sea state: about 5 for a calm sea, 10
/// for whitecaps, 15 and above for a storm. Negative follows the game's rain. windDirection is the world x and z the
/// wind blows towards, any length above 0.
/// </remarks>
struct GraphicsOptionsAtmosphereV3
{
    unsigned size;
    float fogDensity;
    float fogColor[3];
    float fogColorWeight;
    float cloudCoverage;
    float haze;
    float fogHeight;
    float precipitation;
    float snowShare;
    float dustShare;
    float windSpeed;
    float windDirection[2];
};

/// <summary>Atmosphere values with transition flags. Fill every field.</summary>
/// <remarks>
/// size is sizeof(GraphicsOptionsAtmosphereV4). flags takes GRAPHICS_OPTIONS_ATMOSPHERE_INSTANT to show the values on
/// the next frame, for a scene load or a jump in time. Without it they ease in as every version's values do.
/// </remarks>
struct GraphicsOptionsAtmosphereV4
{
    unsigned size;
    float fogDensity;
    float fogColor[3];
    float fogColorWeight;
    float cloudCoverage;
    float haze;
    float fogHeight;
    float precipitation;
    float snowShare;
    float dustShare;
    float windSpeed;
    float windDirection[2];
    unsigned flags;
};

/// <summary>GraphicsOptionsAtmosphereV4 flag: show the values on the next frame instead of easing them in.</summary>
#define GRAPHICS_OPTIONS_ATMOSPHERE_INSTANT 1u

/// <summary>Sets the atmosphere, or restores stock values when atmosphere is null. Callable from any thread.</summary>
/// <remarks>
/// Takes a V1 or, cast to V1, a V2, V3 or V4, told apart by size. Returns 0 when size does not match any. Values
/// outside their range are clamped. The drawn atmosphere eases from what it shows to the new values over about 20 s,
/// including switches between a sent value and a negative one that follows the game, and a null restore. A V4 with
/// GRAPHICS_OPTIONS_ATMOSPHERE_INSTANT skips the easing.
/// </remarks>
using GraphicsOptionsSetAtmosphereFn = int(__cdecl*)(const GraphicsOptionsAtmosphereV1* atmosphere);

#define GRAPHICS_OPTIONS_SET_ATMOSPHERE "GraphicsOptionsSetAtmosphere"
