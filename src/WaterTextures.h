#pragma once

#include "Device.h"
#include <filesystem>
#include <functional>
#include <string>

namespace graphics::water
{
/// <summary>The water texture files of a pack, in the order the water shader binds them from kFirstSlot.</summary>
constexpr const wchar_t* kFiles[] = {L"normal_detail_a.dds", L"normal_detail_b.dds", L"foam.dds", L"foam_shore.dds",
    L"caustics.dds", L"noise.dds", L"rain_ripples.dds", L"foam_body.dds", L"shore_wave_mask.dds", L"foam_detail.dds",
    L"underwater_rays.dds"};
constexpr UINT kCount = static_cast<UINT>(std::size(kFiles));
/// <summary>First pixel shader resource slot of the pack textures, and the sampler slot that tiles them.</summary>
constexpr UINT kFirstSlot = 12, kSamplerSlot = 15;
/// <summary>The built-in pack's folder, relative to the game folder.</summary>
constexpr const wchar_t* kBaseFolder = L"JC2AssetComposition\\GraphicsOptions\\WaterTextures\\Base";

/// <summary>Loads a 2D DDS texture with a DX10 header in BC1, BC3, BC4, BC5 or R8G8B8A8 into a shader resource view.</summary>
/// <remarks>Returns null and fills error when the file is missing, unreadable or in another format. On success summary,
/// when given, receives the format, size and mip count.</remarks>
ID3D10ShaderResourceView* LoadDds(ID3D10Device* device, const std::filesystem::path& path, std::string& error,
                                  std::string* summary = nullptr);

/// <summary>The pack textures on one device and the wrapping sampler they draw with.</summary>
class TextureSet
{
public:
    /// <summary>Loads each file from resolve's path, or from base when that is empty or fails to load.</summary>
    /// <remarks>Returns false when a file loads from neither. write receives a line per file loaded or failed.</remarks>
    bool Load(ID3D10Device* device, const std::function<std::filesystem::path(const wchar_t*)>& resolve,
              const std::filesystem::path& base, LogLine write);

    /// <summary>Binds the textures and sampler to the pixel shader.</summary>
    void Bind(ID3D10Device* device) const;

    /// <summary>Returns how many of the kCount textures loaded.</summary>
    UINT Count() const;

    ~TextureSet();

private:
    ID3D10ShaderResourceView* views_[kCount]{};
    ID3D10SamplerState* sampler_{};
    void Release();
};

/// <summary>Lists the installed water texture packs under Water Textures and follows the choice.</summary>
/// <remarks>Call once from a startup task. root is the game folder. Returns false without Asset Composition 0.23.0.</remarks>
bool RegisterPacks(const std::filesystem::path& root, LogLine write);

/// <summary>Binds the textures of the pack in use for the enhanced water, loading them on first use and after each
/// pack change.</summary>
/// <remarks>Render thread. Leaves a slot empty when its file fails to load. write receives each file loaded or failed
/// and one line for the first bind.</remarks>
void Bind(ID3D10Device* device, LogLine write);
}
