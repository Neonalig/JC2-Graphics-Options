#pragma once

#include <Windows.h>
#include <d3d10_1.h>

namespace graphics
{
using ShaderLog = void (*)(const char* message);

/// <summary>Which stock shaders to replace.</summary>
/// <remarks>
/// glowEdge is the depth fade width of light glow sprites as a fraction of each sprite's radius, 0 for stock. water and
/// sky are the Water and Sky setting levels, 0 for stock; any Sky level also draws the stars as points. hideClouds discards the flat cloud layers. sceneDepth keeps
/// the game's linear depth for SceneDepth.
/// </remarks>
struct ShaderOptions
{
    float glowEdge{};
    int water{};
    int sky{};
    bool hideClouds{};
    bool sceneDepth{};
    bool fadeOcclusion{};
    int precipitation{};
    int terrain{}; // Road detail: 0 stock, 1 warped surface and hashed cracks.
    bool diagnostics{};
    bool live{};

    bool Any() const { return live || glowEdge > 0.0f || water > 0 || sky > 0 || hideClouds || sceneDepth || fadeOcclusion || precipitation > 0 || terrain > 0; }
};

/// <summary>Replaces stock shaders with extended versions as the game creates them.</summary>
/// <remarks>
/// Call once per device, before the game creates its shaders. Hooks ID3D10Device::CreateVertexShader and
/// CreatePixelShader in the device's own vtable and gives the device a private vtable that forwards every call except
/// VSSetShader, PSSetShader, OMSetRenderTargets, Draw and DrawIndexed. image is the game executable, read for the sun
/// direction and the weather. Returns
/// false when a shader does not compile or the hooks could not be placed.
/// </remarks>
bool InstallShaderSwaps(ID3D10Device* device, const ShaderOptions& options, const BYTE* image, ShaderLog logger);

/// <summary>Selects cloud layers, precipitation, road detail and glow for subsequent shader binds.</summary>
/// <remarks>Call between frames on the render thread after installing with live enabled. Glow widths are 0, 0.5 and 1.</remarks>
void SetLiveShaderOptions(const ShaderOptions& options);

/// <summary>Compiles the shader swaps for options in an Asset Composition startup loading job.</summary>
/// <remarks>InstallShaderSwaps waits for the job and uses its shaders when given the same options. Returns false when the
/// job could not be queued; InstallShaderSwaps then compiles them itself.</remarks>
bool QueueShaderCompile(const ShaderOptions& options, ShaderLog logger);

/// <summary>Returns the game's linear depth target, or null before the game first draws it.</summary>
/// <remarks>
/// Render thread only. R32_FLOAT distances along the camera axis in metres at the render size, filled during each 3D
/// frame. The view is owned by the shader swaps and stays valid until the game replaces the target.
/// </remarks>
ID3D10ShaderResourceView* SceneDepth();

/// <summary>Returns how many times the game has drawn its linear depth pass.</summary>
/// <remarks>Render thread only. A count that did not move since the last 3D frame means SceneDepth still holds an older
/// frame.</remarks>
unsigned SceneDepthDraws();

/// <summary>Tracks full-resolution geometry depth for submerged cameras while JC2 skips linear depth.</summary>
void BeginSubmergedDepth(bool capture);

/// <summary>Ends capture and returns this frame's reversed hardware depth snapshot, or null without a matching geometry pass.</summary>
ID3D10ShaderResourceView* SubmergedDepth();

/// <summary>Starts a scene with no object motion. TAA requests the next resolved velocity buffer.</summary>
void BeginMotionFrame(bool capture);

/// <summary>Returns this scene's stock motion in matching render pixels, or null for camera reprojection.</summary>
ID3D10ShaderResourceView* SceneMotion(UINT width, UINT height);

/// <summary>Width of one sun shadow cascade, or zero until its atlas is seen.</summary>
unsigned ShadowMapResolution();

/// <summary>Starts recording shadow draws for the next scene, discarding any unfinished frame.</summary>
void BeginShadowCasterFrame();

/// <summary>Closes the shadow caster count for a 3D frame and logs the per-cascade totals every minute.</summary>
/// <remarks>Render thread only, once per 3D frame after the shadow passes. Compares each cascade's caster draws with
/// that cascade's last drawn frame. cameraStill marks frames where the camera held its position and direction, so a
/// changed caster there is a toggle rather than the view moving.</remarks>
void CountShadowCasterFrame(bool cameraStill);
}
