#include "WaterMap.h"
#include "JC2Loading.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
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

std::uint64_t Hash(const std::uint16_t* first, int count, int stride)
{
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (int i = 0; i < count; ++i)
        hash = (hash ^ first[i * stride]) * 0x100000001B3ull;
    return hash;
}

/// <summary>What the bake keeps of a patch: hashes of its four overlapping edges and its heights averaged per texel.</summary>
struct Patch
{
    std::uint64_t west{}, east{}, north{}, south{};
    bool flat{};
    std::uint16_t edge[4]{};
    float texels[kTexelsPerPatch * kTexelsPerPatch]{};
};

// Hash of the 4 overlapping columns or rows starting at first.
std::uint64_t Edge(const std::uint16_t* heights, bool columns, int first)
{
    std::uint64_t hash = 0;
    for (int k = 0; k < 4; ++k)
        hash = hash * 31 + (columns ? Hash(heights + first + k, kPatchSide, kPatchSide) :
            Hash(heights + (first + k) * kPatchSide, kPatchSide, 1));
    return hash;
}

Patch Read(const std::uint16_t* heights)
{
    Patch patch;
    patch.west = Edge(heights, true, 0);
    patch.east = Edge(heights, true, kTile);
    patch.north = Edge(heights, false, 0);
    patch.south = Edge(heights, false, kTile);
    patch.flat = std::all_of(heights, heights + kPatchSide * kPatchSide, [&](std::uint16_t h) { return h == heights[0]; });
    patch.edge[0] = heights[kApron * kPatchSide + kApron];
    for (int ty = 0; ty < kTexelsPerPatch; ++ty)
        for (int tx = 0; tx < kTexelsPerPatch; ++tx)
        {
            float sum = 0;
            for (int y = 0; y < kSamplesPerTexel; ++y)
                for (int x = 0; x < kSamplesPerTexel; ++x)
                    sum += Metres(heights[(kApron + ty * kSamplesPerTexel + y) * kPatchSide + kApron + tx * kSamplesPerTexel + x]);
            patch.texels[ty * kTexelsPerPatch + tx] = sum / (kSamplesPerTexel * kSamplesPerTexel);
        }
    return patch;
}

/// <summary>Reads every terrain patch from the tableFiles, in the order Asset Composition resolves archive keys.</summary>
bool ReadPatches(const std::filesystem::path& game, std::vector<Patch>& patches, std::string& error)
{
    std::vector<std::filesystem::path> tableFiles;
    std::error_code code;
    for (const auto& entry : std::filesystem::directory_iterator(game / "archives_win32", code))
    {
        const auto name = entry.path().filename().wstring();
        if (name.rfind(L"pc", 0) == 0 && entry.path().extension() == L".tab")
            tableFiles.push_back(entry.path());
    }
    std::sort(tableFiles.rbegin(), tableFiles.rend());
    std::unordered_map<std::uint32_t, bool> seen;
    std::vector<std::uint16_t> heights(kPatchSide * kPatchSide);
    for (const auto& table : tableFiles)
    {
        std::ifstream index(table, std::ios::binary);
        std::ifstream archive(std::filesystem::path(table).replace_extension(L".arc"), std::ios::binary);
        if (!index || !archive)
            continue;
        std::uint32_t alignment{};
        index.read(reinterpret_cast<char*>(&alignment), 4);
        std::uint32_t row[3];
        while (index.read(reinterpret_cast<char*>(row), sizeof(row)))
        {
            if (!seen.emplace(row[0], true).second || row[2] < 8 + heights.size() * 2)
                continue;
            std::uint32_t tag[2]{};
            archive.seekg(row[1]);
            archive.read(reinterpret_cast<char*>(tag), sizeof(tag));
            if (!archive || tag[0] != kPatchTag[0] || tag[1] != kPatchTag[1])
            {
                archive.clear();
                continue;
            }
            archive.read(reinterpret_cast<char*>(heights.data()), heights.size() * 2);
            if (archive)
                patches.push_back(Read(heights.data()));
            archive.clear();
        }
    }
    if (patches.empty())
        error = "found no terrain in " + (game / "archives_win32").string();
    return !patches.empty();
}

/// <summary>Places patches on the 64 x 64 grid by their shared edges. Returns the patch index per cell, or -1.</summary>
std::vector<int> Place(const std::vector<Patch>& patches)
{
    std::unordered_multimap<std::uint64_t, int> byWest, byNorth;
    for (int i = 0; i < static_cast<int>(patches.size()); ++i)
        if (!patches[i].flat)
            byWest.emplace(patches[i].west, i), byNorth.emplace(patches[i].north, i);
    // The neighbour across an edge, when exactly one patch shares it.
    const auto only = [](const std::unordered_multimap<std::uint64_t, int>& map, std::uint64_t key, int self) {
        const auto range = map.equal_range(key);
        int found = -1, count = 0;
        for (auto it = range.first; it != range.second; ++it)
            if (it->second != self)
                found = it->second, ++count;
        return count == 1 ? found : -1;
    };
    std::vector<int> east(patches.size(), -1), south(patches.size(), -1), west(patches.size(), -1), north(patches.size(), -1);
    for (int i = 0; i < static_cast<int>(patches.size()); ++i)
    {
        if (patches[i].flat)
            continue;
        if ((east[i] = only(byWest, patches[i].east, i)) >= 0)
            west[east[i]] = i;
        if ((south[i] = only(byNorth, patches[i].south, i)) >= 0)
            north[south[i]] = i;
    }
    std::map<int, std::pair<int, int>> position;
    for (int start = 0; start < static_cast<int>(patches.size()) && position.empty(); ++start)
    {
        if (patches[start].flat)
            continue;
        std::queue<std::pair<int, std::pair<int, int>>> open;
        open.push({start, {0, 0}});
        while (!open.empty())
        {
            const auto [i, at] = open.front();
            open.pop();
            if (!position.emplace(i, at).second)
                continue;
            const int links[4] = {east[i], south[i], west[i], north[i]};
            const int dx[4] = {1, 0, -1, 0}, dy[4] = {0, 1, 0, -1};
            for (int k = 0; k < 4; ++k)
                if (links[k] >= 0 && !position.count(links[k]))
                    open.push({links[k], {at.first + dx[k], at.second + dy[k]}});
        }
    }
    int minX = 0, minY = 0;
    for (const auto& [i, at] : position)
        minX = std::min(minX, at.first), minY = std::min(minY, at.second);
    std::vector<int> cells(kPatches * kPatches, -1);
    for (const auto& [i, at] : position)
    {
        const int x = at.first - minX, y = at.second - minY;
        if (x < kPatches && y < kPatches)
            cells[y * kPatches + x] = i;
    }
    return cells;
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

/// <summary>Fills the heights not known with a smooth surface that meets the known heights around them.</summary>
void Smooth(std::vector<float>& bed, const std::vector<bool>& known)
{
    std::vector<int> holes;
    for (int i = 0; i < kSize * kSize; ++i)
        if (!known[i])
            holes.push_back(i);
    // Over-relaxed Gauss-Seidel on the Laplace equation: a hole several patches across settles within a few hundred
    // sweeps.
    for (int sweep = 0; sweep < 600; ++sweep)
        for (const int i : holes)
        {
            const int x = i % kSize, y = i / kSize;
            float sum = 0;
            int count = 0;
            if (x > 0)
                sum += bed[i - 1], ++count;
            if (x + 1 < kSize)
                sum += bed[i + 1], ++count;
            if (y > 0)
                sum += bed[i - kSize], ++count;
            if (y + 1 < kSize)
                sum += bed[i + kSize], ++count;
            bed[i] += 1.9f * (sum / count - bed[i]);
        }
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
    std::vector<Patch> patches;
    if (!ReadPatches(game, patches, error))
        return false;
    const auto cells = Place(patches);
    std::vector<float> bed(static_cast<size_t>(kSize) * kSize);
    // A cell no edge placed holds a flat patch, whose edges match nothing: its heights are filled in smoothly from the
    // texels around it.
    map.patches = 0;
    std::vector<bool> known(bed.size());
    for (int c = 0; c < kPatches * kPatches; ++c)
    {
        const int px = c % kPatches, py = c / kPatches;
        map.patches += cells[c] >= 0;
        for (int ty = 0; ty < kTexelsPerPatch; ++ty)
            for (int tx = 0; tx < kTexelsPerPatch; ++tx)
            {
                const size_t i = static_cast<size_t>(py * kTexelsPerPatch + ty) * kSize + px * kTexelsPerPatch + tx;
                known[i] = cells[c] >= 0;
                bed[i] = known[i] ? patches[cells[c]].texels[ty * kTexelsPerPatch + tx] : kSeaLevel;
            }
    }
    Smooth(bed, known);
    patches.clear();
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
