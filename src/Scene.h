#pragma once

#include "Device.h"
#include <dxgi.h>

namespace graphics
{
/// <summary>Post filters drawn over the finished 3D scene.</summary>
/// <remarks>
/// Anti-aliasing is 0 for off, 1 for FXAA Low and 2 for FXAA High. Sharpening strength runs from 0 to 1.
/// </remarks>
struct SceneFilters
{
    int antiAliasing{};
    float sharpening{};
};

/// <summary>Draws the filters over each 3D frame just before JC2 draws the HUD.</summary>
/// <remarks>
/// Hooks the Render slot of the game's CGuiPass vtable and the scene pass slot of CRenderEngine's vtable, so frames
/// without a 3D scene, such as the main menu, stay untouched. Call once at startup. Returns false when a vtable slot
/// could not be written.
/// </remarks>
bool InstallSceneFilters(BYTE* image, const SceneFilters& filters, LogLine log);

namespace scene
{
/// <summary>Draws the configured filters over the swap chain's back buffer.</summary>
/// <remarks>Restores the device state it changes. Returns false after a failure, which turns the filters off.</remarks>
bool Draw(ID3D10Device* device, IDXGISwapChain* chain);
}
}
