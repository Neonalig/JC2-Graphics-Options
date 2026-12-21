#pragma once

#include <d3d10.h>

namespace graphics::gpu
{
/// <summary>Parts of a frame timed on the GPU.</summary>
enum Section : int
{
    kScene,
    kWater,
    kGrass,
    kLights,
    kTraffic,
    kTerrain,
    kRoads,
    kSmoothing,
    kBounce,
    kSky,
    kShade,
    kClouds,
    kFog,
    kShafts,
    kGrade,
    kPrecipitation,
    kUnderwater,
    kLevels,
    kAntiAliasing,
    kSharpen,
    kSectionCount
};

using LogLine = void (*)(const char* message);

/// <summary>Marks the start of a frame on the device: collects the timings of frames the GPU has finished and logs
/// their averages every 30 s.</summary>
/// <remarks>Call once per 3D frame on the render thread, after its last section. Frames time from one mark to the
/// next.</remarks>
void Frame(ID3D10Device* device, LogLine write);

/// <summary>Starts timing a section in the current frame. A section already started this frame keeps its start.</summary>
void Begin(ID3D10Device* device, Section section);

/// <summary>Ends timing a section. Ending it again later in the frame moves its end.</summary>
void End(ID3D10Device* device, Section section);
} // namespace graphics::gpu
