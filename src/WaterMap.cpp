#include "WaterMap.h"
#include "JC2Loading.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>

namespace graphics::watermap
{
namespace
{
// A terrain patch: 132 x 132 heights at 4 m, a 128-sample tile with 2 samples overlapping each neighbour on every side.
// Its archive entry starts with these two words.
constexpr std::uint32_t kPatchTag[2] = {12, 123};
constexpr int kPatchSide = 132, kTile = 128, kApron = 2, kPatches = 64;
constexpr int kTexelsPerPatch = kSize / kPatches, kSamplesPerTexel = kTile / kTexelsPerPatch;
// Height in metres from a stored sample, fitted to the ground heights the game reports at logged positions.
constexpr float kHeightScale = 0.0337763f, kHeightOffset = -1.40783f;

float Metres(std::uint16_t sample)
{
    return sample * kHeightScale + kHeightOffset;
}

// JC2 lookup3 over the 23-byte lowercase basename, one full block and an 11-byte tail.
std::uint32_t TerrainKey(int x, int z)
{
    char name[24];
    std::snprintf(name, sizeof(name), "terrain_win32_%02d_%02d.dat", x, z);
    std::uint32_t words[6];
    std::memcpy(words, name, sizeof(words));
    constexpr std::uint32_t seed = 0xdeadbeefU + sizeof(name) - 1;
    auto a = seed + words[0], b = seed + words[1], c = seed + words[2];
    a = (a - c) ^ _rotl(c, 4);  c += b;
    b = (b - a) ^ _rotl(a, 6);  a += c;
    c = (c - b) ^ _rotl(b, 8);  b += a;
    a = (a - c) ^ _rotl(c, 16); c += b;
    b = (b - a) ^ _rotl(a, 19); a += c;
    c = (c - b) ^ _rotl(b, 4);  b += a;
    a += words[3];
    b += words[4];
    c += words[5];
    c = (c ^ b) - _rotl(b, 14);
    a = (a ^ c) - _rotl(c, 11);
    b = (b ^ a) - _rotl(a, 25);
    c = (c ^ b) - _rotl(b, 16);
    a = (a ^ c) - _rotl(c, 4);
    b = (b ^ a) - _rotl(a, 14);
    return (c ^ b) - _rotl(b, 24);
}

void WritePatch(const std::uint16_t* heights, int px, int pz, std::vector<float>& bed)
{
    for (int ty = 0; ty < kTexelsPerPatch; ++ty)
        for (int tx = 0; tx < kTexelsPerPatch; ++tx)
        {
            float sum = 0;
            for (int y = 0; y < kSamplesPerTexel; ++y)
                for (int x = 0; x < kSamplesPerTexel; ++x)
                    sum += Metres(heights[(kApron + ty * kSamplesPerTexel + y) * kPatchSide + kApron + tx * kSamplesPerTexel + x]);
            const int x = px * kTexelsPerPatch + tx, z = pz * kTexelsPerPatch + ty;
            bed[z * kSize + x] = sum / (kSamplesPerTexel * kSamplesPerTexel);
        }
}

bool ReadPatches(const std::filesystem::path& game, std::vector<float>& bed, std::string& error)
{
    std::vector<std::filesystem::path> tableFiles;
    std::error_code code;
    for (const auto& entry : std::filesystem::directory_iterator(game / "archives_win32", code))
    {
        const auto name = entry.path().filename().wstring();
        if (name.rfind(L"pc", 0) == 0 && entry.path().extension() == L".tab")
            tableFiles.push_back(entry.path());
    }
    std::sort(tableFiles.begin(), tableFiles.end());
    std::unordered_map<std::uint32_t, int> cells;
    for (int i = 0; i < kPatches * kPatches; ++i)
        cells.emplace(TerrainKey(i % kPatches, i / kPatches), i);

    struct Entry { size_t file; std::uint32_t offset, length; };
    std::vector<Entry> entries(kPatches * kPatches);
    for (size_t i = 0; i < tableFiles.size(); ++i)
    {
        std::ifstream index(tableFiles[i], std::ios::binary);
        std::uint32_t alignment{}, row[3];
        if (!index.read(reinterpret_cast<char*>(&alignment), 4) || alignment != 0x800)
        {
            error = "invalid archive table " + tableFiles[i].string();
            return false;
        }
        while (index.read(reinterpret_cast<char*>(row), sizeof(row)))
        {
            const auto cell = cells.find(row[0]);
            if (cell != cells.end())
                entries[cell->second] = {i, row[1], row[2]};
        }
    }

    std::vector<std::ifstream> archives(tableFiles.size());
    std::vector<std::uint16_t> heights(kPatchSide * kPatchSide);
    for (int i = 0; i < kPatches * kPatches; ++i)
    {
        const auto [file, offset, length] = entries[i];
        const int x = i % kPatches, z = i / kPatches;
        std::uint32_t tag[2];
        if (length >= sizeof(tag) + heights.size() * 2)
        {
            auto& archive = archives[file];
            if (!archive.is_open())
                archive.open(tableFiles[file].replace_extension(L".arc"), std::ios::binary);
            if (archive.seekg(offset).read(reinterpret_cast<char*>(tag), sizeof(tag)) &&
                tag[0] == kPatchTag[0] && tag[1] == kPatchTag[1] &&
                archive.read(reinterpret_cast<char*>(heights.data()), heights.size() * 2))
            {
                WritePatch(heights.data(), x, z, bed);
                continue;
            }
        }
        error = "missing or invalid terrain patch at " + std::to_string(x) + ", " + std::to_string(z);
        return false;
    }
    return true;
}

/// <summary>Distance through water from open water, in metres, and each land texel's nearest water's distance.</summary>
std::vector<float> SeaDistance(const std::vector<float>& bed, const std::vector<float>& shore)
{
    std::vector<float> distance(bed.size(), 1e9f);
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    for (int i = 0; i < kSize * kSize; ++i)
        if (bed[i] < kSeaLevel && shore[i] >= kOpenWater)
            distance[i] = 0, open.push({0.0f, i});
    while (!open.empty())
    {
        const auto [d, i] = open.top();
        open.pop();
        if (d > distance[i] || bed[i] >= kSeaLevel)
            continue;
        const int x = i % kSize, y = i / kSize;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int nx = x + dx, ny = y + dy;
                if ((!dx && !dy) || nx < 0 || ny < 0 || nx >= kSize || ny >= kSize)
                    continue;
                const int n = ny * kSize + nx;
                const float next = d + kTexel * (dx && dy ? 1.41421f : 1.0f);
                if (next < distance[n])
                {
                    distance[n] = next;
                    open.push({next, n});
                }
            }
    }
    return distance;
}

/// <summary>Distance from each texel to the nearest land texel in metres, by a two-pass chamfer transform.</summary>
std::vector<float> ShoreDistance(const std::vector<float>& bed)
{
    std::vector<float> distance(bed.size());
    for (int i = 0; i < kSize * kSize; ++i)
        distance[i] = bed[i] >= kSeaLevel ? 0.0f : 1e9f;
    const float straight = kTexel, diagonal = kTexel * 1.41421f;
    const auto relax = [&](int x, int y, int dx, int dy, float step) {
        const int nx = x + dx, ny = y + dy;
        if (nx >= 0 && ny >= 0 && nx < kSize && ny < kSize)
            distance[y * kSize + x] = std::min(distance[y * kSize + x], distance[ny * kSize + nx] + step);
    };
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x)
        {
            relax(x, y, -1, 0, straight), relax(x, y, 0, -1, straight);
            relax(x, y, -1, -1, diagonal), relax(x, y, 1, -1, diagonal);
        }
    for (int y = kSize - 1; y >= 0; --y)
        for (int x = kSize - 1; x >= 0; --x)
        {
            relax(x, y, 1, 0, straight), relax(x, y, 0, 1, straight);
            relax(x, y, 1, 1, diagonal), relax(x, y, -1, 1, diagonal);
        }
    return distance;
}

std::uint16_t Half(float value)
{
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const std::uint32_t sign = (bits >> 16) & 0x8000;
    const int exponent = static_cast<int>((bits >> 23) & 0xFF) - 127 + 15;
    const std::uint32_t mantissa = bits & 0x7FFFFF;
    if (exponent <= 0)
        return static_cast<std::uint16_t>(sign);
    if (exponent >= 31)
        return static_cast<std::uint16_t>(sign | 0x7BFF);
    return static_cast<std::uint16_t>(sign | (exponent << 10) | ((mantissa + 0x1000) >> 13));
}

std::filesystem::path gamePath;
LogLine logLine{};
std::mutex readyLock;
std::vector<std::uint16_t> halves;
std::atomic<bool> loading{}, baked{}, fresh{};
ID3D10ShaderResourceView* view{};
ID3D10Device* viewDevice{};

/// <summary>Bakes the map and hands it to the render thread.</summary>
void Load()
{
    jc2::SetLoadingProgress(-1, "Baking Water Map");
    Map map;
    std::string error;
    if (!Bake(gamePath, map, error))
    {
        if (logLine)
            logLine(("Could not bake the water map: " + error + ".").c_str());
        loading = false;
        return;
    }
    char line[320];
    std::snprintf(line, sizeof(line), "Baked the water map from the game's terrain in %.1f s: %dx%d at %.0f m, %d of %d "
        "terrain patches.", map.seconds, kSize, kSize, kTexel, map.patches, kPatches * kPatches);
    size_t water = 0, open = 0;
    for (int i = 0; i < kSize * kSize; ++i)
        water += map.texels[i * 4] < kSeaLevel, open += map.texels[i * 4] < kSeaLevel && map.texels[i * 4 + 2] <= 0.0f;
    if (logLine)
    {
        logLine(line);
        char coverage[160];
        std::snprintf(coverage, sizeof(coverage), "The water map has %.1f%% sea-level water, %.1f%% open sea.",
            100.0 * water / (kSize * kSize), 100.0 * open / (kSize * kSize));
        logLine(coverage);
    }
    Publish(map);
    loading = false;
}
}

bool Bake(const std::filesystem::path& game, Map& map, std::string& error)
{
    const auto started = std::chrono::steady_clock::now();
    std::vector<float> bed(static_cast<size_t>(kSize) * kSize);
    if (!ReadPatches(game, bed, error))
        return false;
    map.patches = kPatches * kPatches;
    Derive(bed, map);
    map.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return true;
}

void Derive(const std::vector<float>& bed, Map& map)
{
    const auto shore = ShoreDistance(bed);
    const auto sea = SeaDistance(bed, shore);
    map.texels.resize(static_cast<size_t>(kSize) * kSize * 4);
    for (int i = 0; i < kSize * kSize; ++i)
    {
        map.texels[i * 4] = bed[i];
        map.texels[i * 4 + 1] = shore[i];
        map.texels[i * 4 + 2] = std::min(sea[i], 60000.0f);
        // Estimate the signed distance to the sea-level contour inside the coastal texels.
        // A distance of zero across all land would make the swash stop at a square grid edge.
        float coast = shore[i] - kTexel * 0.5f;
        if (shore[i] < 3 * kTexel)
        {
            const auto x = i % kSize;
            const float dx = bed[x ? i - 1 : i] - bed[x + 1 < kSize ? i + 1 : i];
            const float dz = bed[i >= kSize ? i - kSize : i] - bed[i + kSize < kSize * kSize ? i + kSize : i];
            const float slope = std::max(0.025f, std::sqrt(dx * dx + dz * dz) / (2 * kTexel));
            const float contour = std::clamp((kSeaLevel - bed[i]) / slope, coast - kTexel, coast + kTexel);
            coast += (contour - coast) * std::clamp(2.0f - shore[i] / kTexel, 0.0f, 1.0f);
        }
        map.texels[i * 4 + 3] = std::clamp(coast, -60000.0f, 60000.0f);
    }
}

void Publish(const Map& map)
{
    std::vector<std::uint16_t> converted(map.texels.size());
    for (size_t i = 0; i < converted.size(); ++i)
        converted[i] = Half(map.texels[i]);
    std::lock_guard<std::mutex> lock(readyLock);
    halves = std::move(converted);
    baked = true;
    fresh = true;
}

void Start(const std::filesystem::path& game, LogLine write)
{
    gamePath = game;
    logLine = write;
    loading = true;
    if (jc2::QueueLoadingJob(jc2::LoadingPhase::Startup, "GraphicsOptions::BakeWaterMap", [] {
            Load();
            return baked.load();
        }))
        return;
    if (logLine)
        logLine("Could not queue the water map bake. Baking it on a thread.");
    std::thread(Load).detach();
}

void Bind(ID3D10Device* device)
{
    if ((viewDevice != device || fresh) && baked)
    {
        std::lock_guard<std::mutex> lock(readyLock);
        if (halves.empty())
        {
            // A new device after the map's texels were released: bake them again.
            if (!loading.exchange(true))
            {
                baked = false;
                std::thread(Load).detach();
            }
        }
        else
        {
            D3D10_TEXTURE2D_DESC desc{kSize, kSize, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D10_USAGE_IMMUTABLE,
                D3D10_BIND_SHADER_RESOURCE, 0, 0};
            const D3D10_SUBRESOURCE_DATA data{halves.data(), kSize * 8, 0};
            ID3D10Texture2D* texture{};
            if (view)
                view->Release();
            view = nullptr;
            viewDevice = device;
            fresh = false;
            if (SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)))
                device->CreateShaderResourceView(texture, nullptr, &view);
            if (texture)
                texture->Release();
            if (logLine)
                logLine(view ? "Bound the water map to the water draw." : "Could not create the water map texture.");
            halves = {};
        }
    }
    ID3D10ShaderResourceView* bound = viewDevice == device ? view : nullptr;
    device->VSSetShaderResources(kSlot, 1, &bound);
    device->PSSetShaderResources(kSlot, 1, &bound);
}
}
