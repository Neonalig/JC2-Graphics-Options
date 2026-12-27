#include "Lights.h"
#include "GeneratedCache.h"
#include "JC2Loading.h"

#include "../third_party/zlib/zlib.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace graphics::lights
{
namespace
{
// Property keys: JC2's lookup3 hashes of the property names.
constexpr std::uint32_t kClassKey = 0x1473B179, kTransformKey = 0x6CA6D4B9, kEnabledKey = 0x6872E596,
    kRadiusKey = 0xC8EB1006, kDiffuseKey = 0xF460ED4F, kMultiplierKey = 0x51E2E0DE;
constexpr std::string_view kLightClass = "CDynamicLightObject";
// A bundle's first compressed bytes read to find its member list, and the largest bundle read whole.
constexpr std::size_t kHeadBytes = 64 * 1024, kLargestBundle = 64 * 1024 * 1024;

using Bytes = std::vector<std::uint8_t>;

std::uint32_t U32(const Bytes& data, std::size_t at)
{
    if (at + 4 > data.size())
        throw std::runtime_error("past the end");
    std::uint32_t value;
    std::memcpy(&value, data.data() + at, 4);
    return value;
}

/// <summary>Inflates a zlib stream on demand.</summary>
class Inflater
{
public:
    Inflater(const Bytes& packed)
    {
        stream.next_in = const_cast<Bytef*>(packed.data());
        stream.avail_in = static_cast<uInt>(packed.size());
        stream.zalloc = [](voidpf, uInt items, uInt size) -> voidpf { return std::calloc(items, size); };
        stream.zfree = [](voidpf, voidpf address) { std::free(address); };
        open = inflateInit(&stream) == Z_OK;
    }
    ~Inflater()
    {
        if (open)
            inflateEnd(&stream);
    }
    Inflater(const Inflater&) = delete;
    Inflater& operator=(const Inflater&) = delete;

    /// <summary>Inflates until output holds want bytes or the input runs out. Returns whether it holds them.</summary>
    bool Fill(std::size_t want)
    {
        while (open && !ended && output.size() < want)
        {
            const std::size_t used = output.size();
            output.resize(std::max(want, used + 64 * 1024));
            stream.next_out = output.data() + used;
            stream.avail_out = static_cast<uInt>(output.size() - used);
            const int status = inflate(&stream, Z_NO_FLUSH);
            output.resize(output.size() - stream.avail_out);
            if (status == Z_STREAM_END)
                ended = true;
            else if (status != Z_OK || output.size() == used)
                break;
        }
        return output.size() >= want;
    }

    Bytes output;

private:
    z_stream stream{};
    bool open{}, ended{};
};

/// <summary>A member of a SARC bundle.</summary>
struct Member
{
    std::string name;
    std::uint32_t offset, size;
};

/// <summary>Reads a bundle's member list from its inflated head. Returns false when the head is not a whole SARC
/// directory.</summary>
bool ReadDirectory(const Bytes& head, std::vector<Member>& members)
{
    if (head.size() < 16 || U32(head, 0) != 4 || U32(head, 4) != 0x43524153)
        return false;
    const std::size_t end = 16 + static_cast<std::size_t>(U32(head, 12));
    if (end > head.size())
        return false;
    for (std::size_t at = 16; at + 4 <= end;)
    {
        const std::uint32_t length = U32(head, at);
        if (!length || at + 12 + length > end)
            break;
        Member member;
        member.name.assign(reinterpret_cast<const char*>(head.data() + at + 4), length);
        std::transform(member.name.begin(), member.name.end(), member.name.begin(),
            [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); });
        member.offset = U32(head, at + 4 + length);
        member.size = U32(head, at + 8 + length);
        members.push_back(std::move(member));
        at += 12 + length;
    }
    return true;
}

bool Digit(char c)
{
    return c >= '0' && c <= '9';
}

/// <summary>Whether a location file holds lights that are always in the world: world cells, towns, bridges, roads and
/// bases. Mission locations, interiors and demo variants appear only in part of the game.</summary>
bool Permanent(std::string_view name)
{
    constexpr std::string_view kSuffix = ".nl.blo";
    if (name.size() <= kSuffix.size() || name.substr(name.size() - kSuffix.size()) != kSuffix)
        return false;
    if (name.size() == 12 && Digit(name[0]) && Digit(name[1]) && name[2] == 'x' && Digit(name[3]) && Digit(name[4]))
        return true;
    for (const std::string_view prefix : {"city.", "bridge.", "dcs.", "dfd"})
        if (name.substr(0, prefix.size()) == prefix)
            return true;
    // Faction strongholds: f<digit>s<digits>.base.nl.blo.
    return name.size() > 10 && name[0] == 'f' && Digit(name[1]) && name[2] == 's' && Digit(name[3]) && Digit(name[4]) &&
        name.substr(5, 6) == ".base.";
}

/// <summary>A rotation in rows and a translation, in JC2's row-vector layout.</summary>
struct Affine
{
    float r[9]{1, 0, 0, 0, 1, 0, 0, 0, 1};
    float t[3]{};
};

/// <summary>The child placed in its parent's space, in world space.</summary>
Affine Compose(const Affine& local, const Affine& parent)
{
    Affine world;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            world.r[i * 3 + j] = local.r[i * 3] * parent.r[j] + local.r[i * 3 + 1] * parent.r[3 + j] +
                local.r[i * 3 + 2] * parent.r[6 + j];
    for (int j = 0; j < 3; ++j)
        world.t[j] = local.t[0] * parent.r[j] + local.t[1] * parent.r[3 + j] + local.t[2] * parent.r[6 + j] + parent.t[j];
    return world;
}

/// <summary>Walks the property nodes of a .blo file and collects its lights in world space.</summary>
class Walker
{
public:
    Walker(const std::uint8_t* data, std::size_t size, std::vector<Light>& lights) : data(data), size(size), lights(lights)
    {
    }

    void Run()
    {
        std::size_t at = 0;
        while (at < size)
            at = Visit(at, Affine{}, 0);
    }

private:
    const std::uint8_t* data;
    std::size_t size;
    std::vector<Light>& lights;

    std::uint8_t Byte(std::size_t at) const
    {
        if (at >= size)
            throw std::runtime_error("past the end");
        return data[at];
    }
    std::uint16_t Word(std::size_t at) const
    {
        return static_cast<std::uint16_t>(Byte(at) | Byte(at + 1) << 8);
    }
    std::uint32_t Long(std::size_t at) const
    {
        return Word(at) | static_cast<std::uint32_t>(Word(at + 2)) << 16;
    }
    float Float(std::size_t at) const
    {
        const std::uint32_t bits = Long(at);
        float value;
        std::memcpy(&value, &bits, 4);
        return value;
    }

    std::size_t ValueSize(std::uint8_t type, std::size_t at) const
    {
        switch (type)
        {
        case 1: case 2: return 4;
        case 3: return 2 + Word(at);
        case 4: return 8;
        case 5: return 12;
        case 6: return 16;
        case 7: return 36;
        case 8: return 48;
        case 9: case 10: return 4 + static_cast<std::size_t>(Long(at)) * 4;
        default: throw std::runtime_error("unknown property type");
        }
    }

    /// <summary>Visits the node at offset at under a parent placed at parent and returns the offset past it.</summary>
    std::size_t Visit(std::size_t at, const Affine& parent, int depth)
    {
        if (depth > 64)
            throw std::runtime_error("too deep");
        const std::uint8_t sections = Byte(at++);
        std::vector<std::size_t> children;
        bool light = false, placed = false, enabled = true;
        Affine local;
        float radius = 5.0f, multiplier = 1.0f, diffuse[4]{1, 1, 1, 1};
        for (std::uint8_t s = 0; s < sections; ++s)
        {
            const std::uint16_t kind = Word(at), count = Word(at + 2);
            at += 4;
            if (kind == 3)
            {
                at += count;
                continue;
            }
            if (kind < 1 || kind > 5)
                throw std::runtime_error("unknown section");
            for (std::uint16_t e = 0; e < count; ++e)
            {
                std::uint32_t key = 0;
                if (kind <= 2)
                    at += 4 + static_cast<std::size_t>(Long(at));
                else
                {
                    key = Long(at);
                    at += 4;
                }
                if (kind == 1 || kind == 4)
                {
                    children.push_back(at);
                    at = Skip(at, depth + 1);
                    continue;
                }
                const std::uint8_t type = Byte(at++);
                const std::size_t length = ValueSize(type, at);
                if (at + length > size)
                    throw std::runtime_error("past the end");
                if (kind == 5)
                {
                    if (key == kClassKey && type == 3)
                        light = std::string_view(reinterpret_cast<const char*>(data + at + 2), length - 2) == kLightClass;
                    else if (key == kTransformKey && type == 8)
                    {
                        for (int i = 0; i < 9; ++i)
                            local.r[i] = Float(at + i * 4);
                        for (int i = 0; i < 3; ++i)
                            local.t[i] = Float(at + 36 + i * 4);
                        placed = true;
                    }
                    else if (key == kEnabledKey && type == 1)
                        enabled = Long(at) != 0;
                    else if (key == kRadiusKey && type == 2)
                        radius = Float(at);
                    else if (key == kMultiplierKey && type == 2)
                        multiplier = Float(at);
                    else if (key == kDiffuseKey && type == 6)
                        for (int i = 0; i < 4; ++i)
                            diffuse[i] = Float(at + i * 4);
                }
                at += length;
            }
        }
        const Affine world = placed ? Compose(local, parent) : parent;
        if (light && placed && enabled)
        {
            Light out{};
            for (int i = 0; i < 3; ++i)
            {
                out.position[i] = world.t[i];
                out.color[i] = std::max(diffuse[i], 0.0f) * std::max(multiplier, 0.0f);
            }
            out.radius = radius;
            if (std::max({out.color[0], out.color[1], out.color[2]}) > 0.01f && std::isfinite(out.position[0]) &&
                std::fabs(out.position[0]) < 20000.0f && std::fabs(out.position[2]) < 20000.0f)
                lights.push_back(out);
        }
        for (const std::size_t child : children)
            Visit(child, world, depth + 1);
        return at;
    }

    /// <summary>Returns the offset past the node at offset at.</summary>
    std::size_t Skip(std::size_t at, int depth) const
    {
        if (depth > 64)
            throw std::runtime_error("too deep");
        const std::uint8_t sections = Byte(at++);
        for (std::uint8_t s = 0; s < sections; ++s)
        {
            const std::uint16_t kind = Word(at), count = Word(at + 2);
            at += 4;
            if (kind == 3)
            {
                at += count;
                continue;
            }
            if (kind < 1 || kind > 5)
                throw std::runtime_error("unknown section");
            for (std::uint16_t e = 0; e < count; ++e)
            {
                at += kind <= 2 ? 4 + static_cast<std::size_t>(Long(at)) : 4;
                if (kind == 1 || kind == 4)
                    at = Skip(at, depth + 1);
                else
                {
                    const std::uint8_t type = Byte(at++);
                    at += ValueSize(type, at);
                }
            }
        }
        return at;
    }
};

/// <summary>Reads count bytes at offset from an archive.</summary>
bool ReadAt(std::ifstream& archive, std::uint32_t offset, std::size_t count, Bytes& bytes)
{
    bytes.resize(count);
    archive.clear();
    archive.seekg(offset);
    archive.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(count));
    return static_cast<bool>(archive);
}

/// <summary>Collects the lights of every permanent location file in a compressed bundle.</summary>
/// <remarks>Returns the number of location files read.</remarks>
int ReadBundle(std::ifstream& archive, std::uint32_t offset, std::uint32_t size, std::vector<Light>& lights, bool& complete)
{
    Bytes packed;
    if (!ReadAt(archive, offset, std::min<std::size_t>(size, kHeadBytes), packed))
    {
        complete = false;
        return 0;
    }
    if (packed.size() < 2 || packed[0] != 0x78 || (packed[0] * 256 + packed[1]) % 31)
        return 0;
    std::vector<Member> members;
    {
        Inflater head(packed);
        if (!head.Fill(16) || U32(head.output, 4) != 0x43524153)
            return 0;
        head.Fill(16 + static_cast<std::size_t>(U32(head.output, 12)));
        if (!ReadDirectory(head.output, members))
            return 0;
    }
    std::size_t end = 0;
    for (const auto& member : members)
        if (Permanent(member.name))
            end = std::max<std::size_t>(end, static_cast<std::size_t>(member.offset) + member.size);
    if (!end || size > kLargestBundle)
        return 0;
    if (packed.size() < size && !ReadAt(archive, offset, size, packed))
    {
        complete = false;
        return 0;
    }
    Inflater whole(packed);
    whole.Fill(end);
    int files = 0;
    for (const auto& member : members)
    {
        if (!Permanent(member.name) || static_cast<std::size_t>(member.offset) + member.size > whole.output.size())
            continue;
        std::vector<Light> found;
        try
        {
            Walker(whole.output.data() + member.offset, member.size, found).Run();
        }
        catch (const std::exception&)
        {
            continue;
        }
        lights.insert(lights.end(), found.begin(), found.end());
        ++files;
    }
    return files;
}

std::filesystem::path gamePath;
LogLine logLine{};
std::mutex readyLock;
std::unique_ptr<Set> ready;
std::atomic<const Set*> published{};

using Tables = std::vector<std::filesystem::path>;

Tables TablesIn(const std::filesystem::path& game, std::error_code& code)
{
    Tables archiveTables;
    for (std::filesystem::directory_iterator it(game / "archives_win32", code), end; !code && it != end; it.increment(code))
    {
        const auto& path = it->path();
        if (path.filename().wstring().rfind(L"pc", 0) == 0 && path.extension() == L".tab")
            archiveTables.push_back(path);
    }
    // Asset Composition's order: the highest numbered table wins a key.
    std::sort(archiveTables.rbegin(), archiveTables.rend());
    return archiveTables;
}

// A new high-priority table can replace any bundle. Include every pair in lookup order.
Bytes LightKey(const Tables& archiveTables)
{
    Bytes key{1}; // Bump when the light selection or vertex layout changes.
    const auto append = [&](const auto& value) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
        key.insert(key.end(), bytes, bytes + sizeof(value));
    };
    for (const auto& table : archiveTables)
    {
        const auto name = table.filename().wstring();
        for (wchar_t c : name)
            append(c);
        append(L'\0');
        for (const auto& path : {table, std::filesystem::path(table).replace_extension(L".arc")})
        {
            HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
                FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return {};
            BY_HANDLE_FILE_INFORMATION info{};
            FILE_BASIC_INFO basic{};
            const bool ok = GetFileInformationByHandle(file, &info) &&
                GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic));
            CloseHandle(file);
            if (!ok || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                return {};
            append(info.dwVolumeSerialNumber);
            append(info.nFileIndexHigh);
            append(info.nFileIndexLow);
            append(info.nFileSizeHigh);
            append(info.nFileSizeLow);
            append(info.ftLastWriteTime);
            append(basic.ChangeTime);
        }
    }
    return archiveTables.empty() ? Bytes{} : key;
}

bool ReadLights(const std::filesystem::path& file, const Bytes& key, Set& set)
{
    Bytes bytes;
    if (!cache::Load(file, key, bytes) || bytes.size() <= sizeof(int) || (bytes.size() - sizeof(int)) % sizeof(Light))
        return false;
    std::memcpy(&set.files, bytes.data(), sizeof(int));
    if (set.files <= 0)
        return false;
    set.lights.resize((bytes.size() - sizeof(int)) / sizeof(Light));
    std::memcpy(set.lights.data(), bytes.data() + sizeof(int), bytes.size() - sizeof(int));
    return true;
}

bool WriteLights(const std::filesystem::path& file, const Bytes& key, const Set& set)
{
    Bytes bytes(sizeof(int) + sizeof(Light) * set.lights.size());
    std::memcpy(bytes.data(), &set.files, sizeof(int));
    std::memcpy(bytes.data() + sizeof(int), set.lights.data(), bytes.size() - sizeof(int));
    return cache::Store(file, key, bytes);
}

bool BakeTables(const Tables& archiveTables, Set& set);

bool LoadLights(const std::filesystem::path& game, const std::filesystem::path& file, Set& set)
{
    std::error_code code;
    const auto archiveTables = TablesIn(game, code);
    const auto key = code ? Bytes{} : LightKey(archiveTables);
    if (!key.empty() && ReadLights(file, key, set))
        return true;
    jc2::SetLoadingProgress(-1, "Baking Distant Lights");
    if (!BakeTables(archiveTables, set) || set.lights.empty() || key.empty())
        return false;
    // Don't persist an incomplete set if the archive list changed during the bake.
    const auto current = TablesIn(game, code);
    if (!code && key == LightKey(current) && !WriteLights(file, key, set) && logLine)
        logLine("Could not save the distant lights cache.");
    return false;
}

void Load()
{
    jc2::SetLoadingProgress(-1, "Loading Distant Lights");
    const auto start = std::chrono::steady_clock::now();
    Set set;
    const bool hit = LoadLights(gamePath, cache::Folder(gamePath) / L"DistantLights.bin", set);
    set.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (set.lights.empty())
    {
        if (logLine)
            logLine("Could not find distant lights in archives_win32.");
        return;
    }
    if (logLine)
    {
        char line[200];
        std::snprintf(line, sizeof(line), "%s %zu distant lights from %d location files in %.3f s.",
            hit ? "Loaded from cache:" : "Baked", set.lights.size(), set.files, set.seconds);
        logLine(line);
    }
    Publish(std::move(set));
}

bool BakeTables(const Tables& tableFiles, Set& set)
{
    bool complete = true;
    set.files = 0;
    std::unordered_set<std::uint32_t> seen;
    std::vector<Light> lights;
    for (const auto& table : tableFiles)
    {
        std::ifstream index(table, std::ios::binary);
        std::ifstream archive(std::filesystem::path(table).replace_extension(L".arc"), std::ios::binary);
        if (!index || !archive)
        {
            complete = false;
            continue;
        }
        std::uint32_t alignment{};
        if (!index.read(reinterpret_cast<char*>(&alignment), 4))
            complete = false;
        std::uint32_t row[3];
        while (index.read(reinterpret_cast<char*>(row), sizeof(row)))
            if (seen.insert(row[0]).second && row[2] >= 16)
                set.files += ReadBundle(archive, row[1], row[2], lights, complete);
        if (!index.eof() || index.gcount() != 0)
            complete = false;
    }
    // A light placed twice, in a world cell and a town file, draws once.
    std::unordered_set<std::uint64_t> places;
    set.lights.clear();
    for (auto& light : lights)
    {
        const auto cell = [](float v) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(std::floor(v * 4.0f)) & 0x1FFFFF); };
        const std::uint64_t key = cell(light.position[0]) | cell(light.position[1]) << 21 | cell(light.position[2]) << 42;
        if (!places.insert(key).second)
            continue;
        light.seed = static_cast<float>((key * 0x9E3779B97F4A7C15ull) >> 40) / 16777216.0f;
        set.lights.push_back(light);
    }
    return complete;
}
}

bool Bake(const std::filesystem::path& game, Set& set, std::string& error)
{
    const auto started = std::chrono::steady_clock::now();
    std::error_code code;
    BakeTables(TablesIn(game, code), set);
    set.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (set.lights.empty())
        error = "found no lights in " + (game / "archives_win32").string();
    return !set.lights.empty();
}

void Start(const std::filesystem::path& game, LogLine write)
{
    gamePath = game;
    logLine = write;
    if (jc2::QueueLoadingJob(jc2::LoadingPhase::Startup, "GraphicsOptions::BakeDistantLights", [] {
            Load();
            return true;
        }))
        return;
    if (logLine)
        logLine("Could not queue the distant light bake. Baking it on a thread.");
    std::thread(Load).detach();
}

void Publish(Set set)
{
    std::lock_guard<std::mutex> lock(readyLock);
    // Earlier sets stay alive: the render thread may still hold one.
    static std::vector<std::unique_ptr<Set>> kept;
    if (ready)
        kept.push_back(std::move(ready));
    ready = std::make_unique<Set>(std::move(set));
    published = ready.get();
}

const Set* Ready()
{
    return published.load();
}
}
