#pragma once

#include <Windows.h>

namespace graphics
{
namespace wake
{
/// <summary>Trail samples the water shader reads.</summary>
constexpr int kSamples = 16;
/// <summary>Seconds between stored trail samples. The trail spans kSamples times this.</summary>
constexpr double kInterval = 0.25;
/// <summary>Wake sources the water shader draws: Rico or his vehicle, then the nearest other boats.</summary>
constexpr int kSources = 4;
/// <summary>Distance in metres from Rico within which other boats leave wakes.</summary>
constexpr float kBoatRange = 400.0f;

/// <summary>The water shader's wake constants, bound at b5.</summary>
/// <remarks>
/// trail[0] is the newest sample. Each holds the world x and z in metres, the age in seconds and the speed in m/s.
/// terms holds the sample count, the hull half-width in metres, the reach in metres from trail[0] and the wake's lifetime
/// in seconds.
/// </remarks>
struct Constants
{
    float trail[kSamples][4]{};
    float terms[4]{};
};

/// <summary>What leaves the wake.</summary>
enum class Source
{
    None,
    Swimmer,
    Boat,
    Vehicle,
};

/// <summary>The wake source and its position this frame.</summary>
/// <remarks>position is the world position in metres, y up. id tells two vehicles apart.</remarks>
struct Reading
{
    Source source{};
    const void* id{};
    float position[3]{};
};

/// <summary>The water shader's constants for every source, bound at b5.</summary>
/// <remarks>sources[0] is Rico or his vehicle. A source with count 0 draws nothing.</remarks>
struct Set
{
    Constants sources[kSources]{};
};

/// <summary>Reads Rico, or the vehicle he is in, when it sits in the sea. Source None otherwise.</summary>
Reading ReadSource(const BYTE* image) noexcept;

/// <summary>Reads the boats sitting in the sea within range metres of x and z, nearest first.</summary>
/// <returns>How many were written to boats, at most capacity.</returns>
int ReadBoats(const BYTE* image, float x, float z, float range, Reading* boats, int capacity) noexcept;

/// <summary>Returns the hull half-width in metres for a source.</summary>
float HalfWidth(Source source);

/// <summary>A short history of a wake source's positions.</summary>
class Trail
{
public:
    /// <summary>Records the source at time seconds. An inactive source stops new samples and lets the trail age out.</summary>
    void Update(double time, bool active, float x, float z, float halfWidth);

    /// <summary>Fills the shader constants for time seconds. Count 0 means no wake.</summary>
    void Fill(double time, Constants& constants) const;

private:
    struct Sample
    {
        double time;
        float x, z, speed;
    };

    Sample samples[kSamples]{};
    int count{};
    Sample head{};
    bool active{};
    float halfWidth{};
};
}
}
