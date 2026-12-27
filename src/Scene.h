#pragma once

#include "Device.h"
#include "World.h"
#include "../include/LivingPanauFarTraffic.h"
#include <dxgi.h>

namespace graphics
{
/// <summary>Post filters drawn over the finished 3D scene.</summary>
/// <remarks>
/// Anti-aliasing is 0 for off, 1 for FXAA Low, 2 for FXAA High, 3 for SMAA and 4 for TAA. Sharpening strength runs from 0 to 1.
/// Fog is 0 for off, then Light, Medium and Heavy. Sun shafts are 0 for off, then Low, Medium and High. Clouds are 0
/// for off, then Scattered, Broken and Overcast.
/// </remarks>
struct SceneFilters
{
    int antiAliasing{};
    float sharpening{};
    int fog{};
    int sunShafts{};
    int clouds{};
    int bounce{}; // Bounce light: 0 off, 1 Low, 2 High.
    int precipitation{}; // 0 leaves the game's rain and snow, 1 draws the enhanced rain, snow and dust.
    bool cloudShadows{}; // Shadows of the volumetric clouds on the ground and the sea. Needs clouds.
    bool skyAmbient{};   // Shaded areas take the colour of the sky.
    bool weatherGrade{}; // A colour grade that follows the weather and the ground in view.
    bool underwater{};   // The enhanced underwater view. Comes with the enhanced water.
    int distantGrass{};  // 0 off, then grass tufts to 200, 400 and 800 m.
    bool levels{};       // Brightness and gamma, set at any time with SetLevels.
    int cloudQuality{2}; // Volumetric cloud detail: 1 Low, 2 Medium, 3 High.
    int distantLights{}; // 0 off, 1 Dim, 2 Bright: the world's lights as glowing points at night.
    bool farTraffic{};   // Living Panau's far traffic as paint cards by day and lights at night.
    int bokeh{};         // Depth of field: 0 off, 1 subtle, 2 cinematic.

    bool Atmosphere() const
    {
        return fog > 0 || sunShafts > 0 || clouds > 0 || bounce > 0 || precipitation > 0 || cloudShadows || skyAmbient ||
            weatherGrade || underwater || distantGrass > 0 || distantLights > 0 || farTraffic;
    }
};

/// <summary>Atmosphere values another mod sets at runtime, such as a weather mod.</summary>
/// <remarks>
/// fogDensity multiplies the Height Fog density and fogHeight its scale height. fogColor tints the fog and the volumetric cloud ambient by
/// fogColorWeight, 0 to 1. cloudCoverage replaces the weather's base coverage of the volumetric clouds, 0 to 1, or
/// follows the weather when negative. haze multiplies the haze of the enhanced sky. precipitation, 0 to 1, with its
/// snowShare and dustShare, sets the enhanced precipitation and the sea's rain, or follows the game's weather when
/// negative. windSpeed in m/s sets the sea state, or follows the game's rain when negative. windDirection is the world x
/// and z the wind blows towards. The defaults change nothing.
/// </remarks>
struct AtmosphereOverride
{
    float fogDensity = 1.0f;
    float fogHeight = 1.0f;
    float fogColor[3]{};
    float fogColorWeight{};
    float cloudCoverage = -1.0f;
    float haze = 1.0f;
    float precipitation = -1.0f;
    float snowShare{};
    float dustShare{};
    float windSpeed = -1.0f;
    float windDirection[2]{0.8f, 0.6f};
};

/// <summary>Precipitation and wind for the water and the enhanced precipitation.</summary>
/// <remarks>
/// precipitation is 0 to 1; snowShare and dustShare split it into snow and sand dust, the rest is rain. windSpeed is in
/// m/s and windDirection the unit world x and z the wind blows towards.
/// </remarks>
struct Weather
{
    float precipitation{};
    float snowShare{};
    float dustShare{};
    float windSpeed{};
    float windDirection[2]{0.8f, 0.6f};
};

/// <summary>Returns the weather another mod set, with the game's own precipitation and wind for values it left unset.</summary>
/// <remarks>image is the game executable. Wind follows the game's rain: 4.5 m/s when dry, 14.5 m/s in the heaviest rain.</remarks>
Weather CurrentWeather(const BYTE* image);

/// <summary>Returns true once per instant weather change, independently of the sky and rain passes.</summary>
bool ConsumeSeaReset();

/// <summary>Sets the atmosphere override, or restores the defaults when null. Thread safe.</summary>
/// <remarks>
/// Values are clamped to fogDensity 0 to 50, fogHeight 0.05 to 10, weights 0 to 1, coverage up to 1, haze 0 to 10,
/// precipitation and its shares up to 1 and wind speed up to 40 m/s. The drawn atmosphere eases to the new values over
/// about 20 s, or takes them on the next frame when instant is true.
/// </remarks>
void SetAtmosphereOverride(const AtmosphereOverride* value, bool instant = false);

/// <summary>Returns a copy of the current atmosphere override, as set. Thread safe.</summary>
AtmosphereOverride CurrentAtmosphereOverride();

/// <summary>Returns the atmosphere to draw the frame with: the override eased over about 20 s, with no negative values.</summary>
/// <remarks>
/// Values the override leaves to the game take the game's own: cloud coverage and wind from its rain, precipitation and
/// snow share from its weather. image is the game executable, or null for no game weather. Thread safe.
/// </remarks>
AtmosphereOverride BlendedAtmosphere(const BYTE* image);

/// <summary>Returns the Height Fog density per metre at the camera's height in the last drawn frame, or 0.</summary>
/// <remarks>Thread safe.</remarks>
float FogAtCamera();

/// <summary>Shader constants for the atmosphere passes, laid out as the Atmosphere constant buffer.</summary>
/// <remarks>
/// origin.w is the scene depth in metres from which a pixel counts as sky. projection holds P[0], P[5], P[8] and P[9]
/// of the camera projection, depth holds P[10], P[11], P[14] and P[15].
/// sun.w is the sun's visibility above the horizon and sunColor.w the shaft strength. sunScreen holds the sun's
/// texture coordinates, its on-screen weight and the back buffer aspect ratio. fog holds the density at sea level per
/// metre, the inverse scale height, sea level and the sun glow strength. Rain thickens the fog. clouds holds the cloud
/// layer's base and top heights, its coverage from 0 to 1 and the wind drift in metres. size holds the back buffer and
/// scene depth sizes in pixels. pass holds per-pass values: blur span, decay and the target size. tint holds the override
/// fog colour and its weight. weather holds the rain, snow and dust from 0 to 1 and the weather's cloud coverage. look
/// holds 1 or 0 for cloud shadows, sky ambient and the weather grade.
/// </remarks>
struct alignas(16) AtmosphereConstants
{
    float right[4], up[4], back[4], origin[4];
    float projection[4];
    float depth[4];
    float sun[4];
    float sunColor[4];
    float sunScreen[4];
    float fog[4];
    float clouds[4];
    float size[4];
    float pass[4];
    float tint[4];
    float weather[4];
    float look[4];
};

/// <summary>Builds the atmosphere constants for a view, filter choice and target sizes.</summary>
/// <remarks>seconds drives the cloud drift. weather is the runtime override.</remarks>
AtmosphereConstants MakeAtmosphere(const View& view, const SceneFilters& filters, float width, float height,
                                   float depthWidth, float depthHeight, float seconds = 0.0f,
                                   const AtmosphereOverride& weather = {});

/// <summary>Fixes the cloud drift and precipitation clock at a time in seconds, or restores the real clock when
/// negative.</summary>
void SetCloudClock(float seconds);

/// <summary>Returns the view-space distance along the camera axis for a hardware depth value.</summary>
float ViewDepth(const float (&projection)[16], float depth);

/// <summary>Draws the filters over each 3D frame just before JC2 draws the HUD.</summary>
/// <remarks>
/// Runs from Asset Composition's before-HUD callback and hooks the scene pass slot of CRenderEngine's vtable, so frames
/// without a 3D scene, such as the main menu, stay untouched. Call once at startup. Returns false when the callback or
/// the vtable slot could not be installed.
/// </remarks>
bool InstallSceneFilters(BYTE* image, const SceneFilters& filters, LogLine log);

/// <summary>Sets the brightness and gamma of the 3D scene.</summary>
/// <remarks>brightness multiplies linear light; gamma above 1 lifts mid tones. Both at 1 change nothing. Applies from
/// the next frame when SceneFilters::levels is set.</remarks>
void SetLevels(float brightness, float gamma);

/// <summary>Sets a function the scene filters call once per 3D frame on the render thread, before drawing.</summary>
void SetFrameCallback(void (*callback)(ID3D10Device*));

/// <summary>Applies a selection on the render thread. Retry on later frames while compilation is pending.</summary>
enum class FilterUpdate { Pending, Applied, Failed };
FilterUpdate UpdateSceneFilters(ID3D10Device* device, const SceneFilters& selection);

/// <summary>Sets the function the far traffic reads its list from, in place of Living Panau's export.</summary>
void SetFarTrafficSource(LivingPanauFarTrafficV1Function source);

namespace scene
{
/// <summary>Draws the configured filters over the finished 3D image.</summary>
/// <remarks>
/// view supplies the camera, sun and linear scene depth for the atmosphere. Without a view only anti-aliasing and sharpening
/// draw. Restores the device state it changes. Returns false after a failure, which turns the filters off.
/// </remarks>
bool Draw(ID3D10Device* device, ID3D10Texture2D* back, const View* view);
}
}
