#include "Ocean.h"
#include <algorithm>
#include <cmath>

namespace graphics
{
namespace ocean
{
namespace
{
constexpr double kTwoPi = 6.283185307179586;
constexpr float kGravity = 9.81f;
// Longest and shortest wavelengths in metres. The vertex grid carries these; the normal textures add finer detail.
constexpr float kLongest = 240.0f, kShortest = 1.8f;
// Pierson-Moskowitz heights read too large against the game's boats and shores, so they are scaled down.
constexpr float kHeightScale = 0.6f;
// Calm seas still roll with a little swell, as from a distant storm.
constexpr float kCalmWind = 3.5f;
// Seas between islands are fetch limited: the dominant waves stop lengthening above this wind, and grow steeper.
constexpr float kFetchWind = 9.0f;
constexpr float kEaseSeconds = 20.0f;
constexpr float kTurnDegrees = 40.0f;

// Wavelength of band position i, from 0 for the longest to kWaves - 1 for the shortest. Fractions fall between bands.
float Wavelength(float i)
{
    return kLongest * std::pow(kShortest / kLongest, i / (kWaves - 1));
}

// Fixed offset of wave i from its set's direction, from -1 to 1, spread evenly by the golden ratio.
float Spread(int i)
{
    const double golden = 0.6180339887498949 * (i + 1);
    return static_cast<float>(golden - std::floor(golden)) * 2.0f - 1.0f;
}

float Smooth(float low, float high, float x)
{
    const float t = std::clamp((x - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
}

float SignificantHeight(float windSpeed)
{
    const float wind = std::max(windSpeed, kCalmWind);
    return 0.21f * wind * wind / kGravity * kHeightScale;
}

void Sea::Update(double now, const Weather& weather)
{
    const float speed = std::isfinite(weather.windSpeed) ? std::clamp(weather.windSpeed, 0.0f, 40.0f) : 5.0f;
    float x = weather.windDirection[0], z = weather.windDirection[1];
    const float length = std::sqrt(x * x + z * z);
    if (!std::isfinite(length) || length < 1e-4f)
        x = wind[0], z = wind[1];
    else
        x /= length, z /= length;
    const bool first = last < 0.0;
    const float dt = first ? 0.0f : static_cast<float>(std::clamp(now - last, 0.0, 1.0));
    const float ease = first ? 1.0f : 1.0f - std::exp(-dt / kEaseSeconds);
    last = now;
    time = now;
    windSpeed += (speed - windSpeed) * ease;
    rain += (std::clamp(weather.rain, 0.0f, 1.0f) - rain) * (first ? 1.0f : std::min(dt * 0.5f, 1.0f));
    snow = std::clamp(weather.snow, 0.0f, 1.0f);
    wind[0] = x, wind[1] = z;
    if (!started)
    {
        started = true;
        for (auto& set : sets)
            set = {{x, z}, 1.0f};
        return;
    }
    const float step = dt / kEaseSeconds;
    for (int s = 0; s < kSets; ++s)
    {
        auto& set = sets[s];
        const auto& other = sets[1 - s];
        const float turn = std::acos(std::clamp(set.direction[0] * x + set.direction[1] * z, -1.0f, 1.0f));
        const bool off = turn > kTurnDegrees * 0.01745329f;
        if (off && set.weight <= 0.0f)
            set.direction[0] = x, set.direction[1] = z;
        // A set fades out to turn only while the other stands at full height.
        else if (off && other.weight >= 1.0f)
            set.weight = std::max(set.weight - step, 0.0f);
        else if (!off)
            set.weight = std::min(set.weight + step, 1.0f);
    }
}

void Sea::Fill(Constants& constants) const
{
    constants = {};
    const float speed = std::max(windSpeed, kCalmWind);
    const float storm = Smooth(6.0f, 16.0f, windSpeed);
    constants.wind[0] = wind[0];
    constants.wind[1] = wind[1];
    constants.wind[2] = windSpeed;
    constants.wind[3] = storm;
    constants.weather[0] = rain;
    constants.weather[1] = snow;
    constants.weather[2] = static_cast<float>(std::fmod(time, kClockPeriod));
    constants.weather[3] = 0.5f + 0.4f * storm;
    // Pierson-Moskowitz spectrum: energy per band, then scaled to the significant height.
    const float peak = 0.877f * kGravity / std::min(speed, kFetchWind);
    float amplitude[kWaves]{}, energy = 0.0f;
    for (int i = 0; i < kWaves; ++i)
    {
        const float k = static_cast<float>(kTwoPi) / Wavelength(static_cast<float>(i));
        const float omega = std::sqrt(kGravity * k);
        const float below = std::sqrt(kGravity * static_cast<float>(kTwoPi) / Wavelength(static_cast<float>(std::min(i + 1, kWaves - 1))));
        const float above = std::sqrt(kGravity * static_cast<float>(kTwoPi) / Wavelength(static_cast<float>(std::max(i - 1, 0))));
        const float band = std::max(below - above, 1e-3f) * 0.5f;
        const float ratio = peak / omega;
        const float density = 0.0081f * kGravity * kGravity / std::pow(omega, 5.0f) * std::exp(-0.74f * std::pow(ratio * 1.14f, 4.0f));
        amplitude[i] = std::sqrt(2.0f * density * band);
        energy += amplitude[i] * amplitude[i] * 0.5f;
    }
    // Each set carries half the energy.
    const float scale = energy > 0.0f ? SignificantHeight(windSpeed) / (4.0f * std::sqrt(energy * kSets)) : 0.0f;
    for (int s = 0; s < kSets; ++s)
    {
        const auto& set = sets[s];
        const float angle = std::atan2(set.direction[1], set.direction[0]);
        for (int i = 0; i < kWaves; ++i)
        {
            const int index = s * kWaves + i;
            // Long swell runs close to the wind; short waves spread wider, up to about 70 degrees either side.
            const float reach = 0.4f + 0.8f * static_cast<float>(i) / (kWaves - 1);
            const float direction = angle + reach * Spread(i + s * 7);
            // The second set sits between the first's bands, each wave a little off its band, so no two waves share a
            // wavelength ratio and the surface never repeats.
            const float band = static_cast<float>(i) + 0.5f * s + 0.2f * Spread(index + 11);
            const float k = static_cast<float>(kTwoPi) / Wavelength(band);
            auto& wave = constants.waves[index];
            wave[0] = std::cos(direction);
            wave[1] = std::sin(direction);
            wave[2] = k;
            wave[3] = amplitude[i] * scale * set.weight;
            const double omega = std::sqrt(static_cast<double>(kGravity) * k);
            const double seed = kTwoPi * Spread(index + 3);
            constants.phases[index / 4][index % 4] = static_cast<float>(std::fmod(omega * time + seed, kTwoPi));
        }
    }
}
}
}
