#pragma once

#include "Device.h"
#include <filesystem>
#include <string>
#include <vector>

namespace graphics::lights
{
/// <summary>A placed light of the game's world.</summary>
/// <remarks>position is the world position in metres, radius the light's reach in metres, color its diffuse colour
/// times its multiplier and seed a random number from 0 to 1. Laid out as the distant light vertex.</remarks>
struct Light
{
    float position[3];
    float radius;
    float color[3];
    float seed;
};

/// <summary>The world's lights, baked from the game's location files.</summary>
struct Set
{
    std::vector<Light> lights;
    int files{};
    double seconds{};
};

/// <summary>Bakes the enabled CDynamicLightObject lights of the world cells, towns, bridges and bases in the
/// archives_win32 tables of the game in folder game.</summary>
/// <remarks>Returns false and fills error when the tables hold no lights. Mission locations and interiors are left out.
/// Reads about 180 MB.</remarks>
bool Bake(const std::filesystem::path& game, Set& set, std::string& error);

/// <summary>Bakes the lights from the game in folder game on a worker thread.</summary>
/// <remarks>Call once. write receives the outcome and the bake time.</remarks>
void Start(const std::filesystem::path& game, LogLine write);

/// <summary>Hands a set to <see cref="Ready"/>.</summary>
void Publish(Set set);

/// <summary>Returns the baked lights once the bake has finished, or null.</summary>
/// <remarks>The set stays valid for the life of the process. Thread safe.</remarks>
const Set* Ready();
}
