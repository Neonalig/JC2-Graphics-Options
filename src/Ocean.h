#pragma once

// Waves per wave set. The water shaders compile with the same count.
#define GRAPHICS_OCEAN_WAVES 16
// Seconds after which the shader clock wraps. The water shaders compile with the same period.
#define GRAPHICS_CLOCK_PERIOD 256

namespace graphics
{
namespace ocean
{
constexpr int kWaves = GRAPHICS_OCEAN_WAVES;
/// <summary>Wave sets. Each carries half the sea at wavelengths between the other's, and turns with the wind on its own.</summary>
constexpr int kSets = 2;

/// <summary>The weather the sea follows.</summary>
/// <remarks>
/// windSpeed is in m/s. windDirection is the world x and z the wind blows towards and need not be unit length.
/// rain and snow are precipitation intensities, 0 to 1.
/// </remarks>
struct Weather
{
    float windSpeed{5.0f};
    float windDirection[2]{0.8f, 0.6f};
    float rain{};
    float snow{};
};

/// <summary>The water shaders' sea constants, bound at b6 for the vertex and pixel shaders.</summary>
/// <remarks>
/// wind holds the unit wind direction in world x and z, the wind speed in m/s and the storm strength, 0 to 1.
/// weather holds the rain and snow intensities, a clock in seconds that wraps every kClockPeriod and the wave
/// choppiness. Each wave holds its unit direction in world x and z, its wavenumber in radians per metre and its
/// amplitude in metres; phases holds the phase of each wave in radians, four to a row. Waves kWaves * s to
/// kWaves * (s + 1) - 1 form set s.
/// </remarks>
struct Constants
{
    float wind[4]{};
    float weather[4]{};
    float waves[kWaves * kSets][4]{};
    float phases[kWaves * kSets / 4][4]{};
};

/// <summary>Seconds after which the shader clock wraps. Every clock rate in the shaders turns a whole number of times.</summary>
constexpr double kClockPeriod = GRAPHICS_CLOCK_PERIOD;

/// <summary>Returns the significant wave height in metres the sea builds to at a wind speed.</summary>
float SignificantHeight(float windSpeed);

/// <summary>A sea that follows the weather.</summary>
/// <remarks>
/// Wave heights ease towards the wind over about 20 s. Wave directions stay fixed in the world, so the surface never
/// slides. When the wind turns more than 40 degrees from a set, that set fades out over 20 s, turns to the new wind and
/// fades back in; one set turns at a time, so the sea never goes flat.
/// </remarks>
class Sea
{
public:
    /// <summary>Moves the sea to time seconds under the weather.</summary>
    void Update(double time, const Weather& weather);

    /// <summary>Fills the shader constants for the last update.</summary>
    void Fill(Constants& constants) const;

private:
    struct Set
    {
        float direction[2]{1.0f, 0.0f};
        float weight{};
    };

    Set sets[kSets]{};
    bool started{};
    double time{};
    double last{-1.0};
    float windSpeed{};
    float rain{}, snow{};
    float wind[2]{1.0f, 0.0f};
};
}
}
