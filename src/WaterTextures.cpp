#include "WaterTextures.h"

#include "JC2Packs.h"
#include <atomic>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace graphics::water
{
namespace
{
constexpr DWORD kDdsMagic = 0x20534444, kDx10 = 0x30315844;

/// <summary>Bytes per 4x4 block for block-compressed formats, or 0, and bytes per pixel otherwise.</summary>
bool FormatSize(DXGI_FORMAT format, UINT& blockBytes, UINT& pixelBytes)
{
    blockBytes = pixelBytes = 0;
    switch (format)
    {
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC4_UNORM:
        blockBytes = 8;
        return true;
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC5_UNORM:
        blockBytes = 16;
        return true;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        pixelBytes = 4;
        return true;
    default:
        return false;
    }
}

std::string Narrow(const std::filesystem::path& path)
{
    return path.filename().string();
}

const char* FormatName(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_BC1_UNORM:
        return "BC1";
    case DXGI_FORMAT_BC3_UNORM:
        return "BC3";
    case DXGI_FORMAT_BC4_UNORM:
        return "BC4";
    case DXGI_FORMAT_BC5_UNORM:
        return "BC5";
    default:
        return "RGBA8";
    }
}
}

ID3D10ShaderResourceView* LoadDds(ID3D10Device* device, const std::filesystem::path& path, std::string& error,
                                   std::string* summary)
{
    std::ifstream file(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto word = [&](size_t offset) {
        DWORD value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    };
    if (bytes.size() < 148 || word(0) != kDdsMagic || word(84) != kDx10)
    {
        error = Narrow(path) + (bytes.empty() ? " is missing or empty" : " is not a DDS file with a DX10 header");
        return nullptr;
    }
    const UINT height = word(12), width = word(16), mips = std::max<UINT>(word(28), 1);
    const auto format = static_cast<DXGI_FORMAT>(word(128));
    UINT blockBytes, pixelBytes;
    if (!FormatSize(format, blockBytes, pixelBytes) || word(132) != D3D10_RESOURCE_DIMENSION_TEXTURE2D || !width ||
        !height)
    {
        error = Narrow(path) + " is not a 2D BC1, BC3, BC4, BC5 or R8G8B8A8 texture";
        return nullptr;
    }
    std::vector<D3D10_SUBRESOURCE_DATA> levels(mips);
    size_t offset = 148;
    for (UINT level = 0; level < mips; ++level)
    {
        const UINT w = std::max(width >> level, 1u), h = std::max(height >> level, 1u);
        const UINT pitch = blockBytes ? ((w + 3) / 4) * blockBytes : w * pixelBytes;
        const UINT rows = blockBytes ? (h + 3) / 4 : h;
        if (offset + static_cast<size_t>(pitch) * rows > bytes.size())
        {
            error = Narrow(path) + " is shorter than its mip chain";
            return nullptr;
        }
        levels[level] = {bytes.data() + offset, pitch, 0};
        offset += static_cast<size_t>(pitch) * rows;
    }
    D3D10_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = mips;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D10_USAGE_IMMUTABLE;
    desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    ID3D10Texture2D* texture{};
    ID3D10ShaderResourceView* view{};
    if (FAILED(device->CreateTexture2D(&desc, levels.data(), &texture)) ||
        FAILED(device->CreateShaderResourceView(texture, nullptr, &view)))
        error = "Could not create the texture for " + Narrow(path);
    if (texture)
        texture->Release();
    if (view && summary)
        *summary = std::string(FormatName(format)) + " " + std::to_string(width) + "x" + std::to_string(height) + ", " +
            std::to_string(mips) + (mips == 1 ? " mip" : " mips");
    return view;
}

bool TextureSet::Load(ID3D10Device* device, const std::function<std::filesystem::path(const wchar_t*)>& resolve,
                      const std::filesystem::path& base, LogLine write)
{
    Release();
    D3D10_SAMPLER_DESC sampler{};
    sampler.Filter = D3D10_FILTER_ANISOTROPIC;
    sampler.MaxAnisotropy = 8;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D10_TEXTURE_ADDRESS_WRAP;
    sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
    sampler.MaxLOD = D3D10_FLOAT32_MAX;
    bool complete = SUCCEEDED(device->CreateSamplerState(&sampler, &sampler_));
    if (!complete && write)
        write("Could not create the water texture sampler.");
    for (UINT i = 0; i < kCount; ++i)
    {
        const auto chosen = resolve(kFiles[i]);
        std::string error, summary;
        if (!chosen.empty())
            views_[i] = LoadDds(device, chosen, error, &summary);
        if (!views_[i])
        {
            if (write && !chosen.empty())
                write(("Could not load the water texture: " + error + ". Using the Base pack's.").c_str());
            std::string baseError;
            views_[i] = LoadDds(device, base / kFiles[i], baseError, &summary);
            if (!views_[i])
            {
                complete = false;
                if (write)
                    write(("Could not load the Base water texture: " + baseError + ".").c_str());
                continue;
            }
        }
        if (write)
            write(("Loaded the water texture " + (chosen.empty() || error.size() ? base / kFiles[i] : chosen).string() +
                ": " + summary + ".").c_str());
    }
    return complete;
}

UINT TextureSet::Count() const
{
    UINT count = 0;
    for (const auto* view : views_)
        count += view ? 1 : 0;
    return count;
}

void TextureSet::Bind(ID3D10Device* device) const
{
    device->PSSetShaderResources(kFirstSlot, kCount, views_);
    device->PSSetSamplers(kSamplerSlot, 1, &sampler_);
}

void TextureSet::Release()
{
    for (auto*& view : views_)
    {
        if (view)
            view->Release();
        view = nullptr;
    }
    if (sampler_)
        sampler_->Release();
    sampler_ = nullptr;
}

TextureSet::~TextureSet()
{
    Release();
}

namespace
{
jc2::PackKind packs;
std::filesystem::path gameRoot;
LogLine packLog{};
std::atomic<unsigned> generation{1};
std::mutex activeLock;
std::string activeName = "Base";
std::unique_ptr<TextureSet> textures;
ID3D10Device* texturesDevice{};
unsigned loadedGeneration{};
bool loggedBind{};
// The Base pack's folder. Empty until the first load, which takes it from the game folder.
std::filesystem::path baseFolder;
}

bool RegisterPacks(const std::filesystem::path& root, LogLine write)
{
    gameRoot = root;
    packLog = write;
    const bool registered = packs.Register({"jc2.graphics-options", "WaterTextures",
        L"JC2AssetComposition\\GraphicsOptions\\WaterTextures", jc2::PackSelect::Single, "Base", true, nullptr,
        [](const jc2::PackSet& set) {
            const auto* pack = set.Active();
            const std::string name = pack ? pack->name : "Base";
            {
                std::lock_guard<std::mutex> lock(activeLock);
                activeName = name;
            }
            generation.fetch_add(1);
            if (packLog)
                packLog(("Water textures: " + name + (set.choice == "Newest" ? " (Newest Pack)." : ".")).c_str());
        }});
    if (!registered && write)
        write("Could not register the water texture packs. Install Asset Composition 0.23.0 or later.");
    return registered;
}

void Bind(ID3D10Device* device, LogLine write)
{
    const unsigned wanted = generation.load();
    if (!textures || texturesDevice != device || loadedGeneration != wanted)
    {
        loadedGeneration = wanted;
        texturesDevice = device;
        if (baseFolder.empty())
        {
            if (gameRoot.empty())
            {
                wchar_t exe[MAX_PATH]{};
                if (GetModuleFileNameW(nullptr, exe, MAX_PATH))
                    gameRoot = std::filesystem::path(exe).parent_path();
            }
            baseFolder = gameRoot / kBaseFolder;
        }
        std::string name;
        {
            std::lock_guard<std::mutex> lock(activeLock);
            name = activeName;
        }
        auto next = std::make_unique<TextureSet>();
        const bool loaded = next->Load(device, [](const wchar_t* file) { return packs.Resolve(file); }, baseFolder,
            write);
        textures = std::move(next);
        if (write)
            write(loaded ? ("Loaded the " + name + " water textures.").c_str() :
                "Some water textures are missing. Reinstall Graphics Options.");
    }
    textures->Bind(device);
    if (!loggedBind && write)
    {
        loggedBind = true;
        write(("Bound " + std::to_string(textures->Count()) + " of " + std::to_string(kCount) +
            " water textures to the first water draw.").c_str());
    }
}
}
