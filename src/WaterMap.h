#pragma once

#include "Device.h"
#include <filesystem>
#include <string>
#include <vector>

#define GRAPHICS_WATER_MAP_SIZE 2048
#define GRAPHICS_WATER_MAP_TEXEL 16
#define GRAPHICS_WATER_MAP_SLOT 24

namespace graphics::watermap
{
/// <summary>Texels along each side of the map, which covers the whole world.</summary>
constexpr int kSize = GRAPHICS_WATER_MAP_SIZE;
/// <summary>Metres per texel, and the world coordinate of the map's first edge in x and z.</summary>
constexpr float kTexel = GRAPHICS_WATER_MAP_TEXEL, kOrigin = -kSize * kTexel / 2;
/// <summary>World height of the sea surface in metres.</summary>
constexpr float kSeaLevel = 200.0f;
/// <summary>Water at least this far from land counts as open sea, in metres.</summary>
constexpr float kOpenWater = 400.0f;
/// <summary>Shader resource slot of the map, in both the water vertex and pixel shaders.</summary>
constexpr unsigned kSlot = GRAPHICS_WATER_MAP_SLOT;

/// <summary>The world's water, baked from the game's terrain.</summary>
/// <remarks>texels holds kSize x kSize RGBA rows from the -x, -z corner, x along a row: terrain height in metres, then for
/// sea-level water the distance to land, distance through water to open sea and signed coast distance in metres. Land holds
/// 0 for the distance to land and its nearest water's distance to open sea.</remarks>
struct Map
{
    std::vector<float> texels;
    int patches{};
    double seconds{};
};

/// <summary>Bakes the map from the terrain patches in the archives_win32 tables of the game in folder game.</summary>
/// <remarks>Returns false and fills error when the tables hold no terrain. Reads about 120 MB.</remarks>
bool Bake(const std::filesystem::path& game, Map& map, std::string& error);

/// <summary>Fills the map's texels from terrain heights in metres, kSize x kSize from the -x, -z corner.</summary>
void Derive(const std::vector<float>& bed, Map& map);

/// <summary>Hands a map to <see cref="Bind"/>, which replaces the bound map with it on its next call.</summary>
void Publish(const Map& map);

/// <summary>Bakes the map from the game in folder game on a worker thread.</summary>
/// <remarks>Call once. write receives the outcome, the bake time and the map's coverage.</remarks>
void Start(const std::filesystem::path& game, LogLine write);

/// <summary>Binds the map to the water shaders, or nothing until it is ready.</summary>
/// <remarks>Render thread. Creates the texture on the first call after the bake finishes.</remarks>
void Bind(ID3D10Device* device);
}
