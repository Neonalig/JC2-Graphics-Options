#pragma once

#include "Device.h"

namespace graphics
{
/// <summary>Sharpens each game frame with contrast-adaptive sharpening just before Present.</summary>
/// <remarks>
/// Strength runs from 0 to 1. Draws through Asset Composition's frame overlay, so the pass covers the HUD and any
/// overlay registered earlier. Call on or after device creation, once JC2AssetComposition.asi has loaded.
/// </remarks>
bool InstallSharpening(float strength, LogLine log);
}
