#include "Wake.h"
#include "World.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace graphics
{
namespace wake
{
namespace
{
// RVA of the player manager. The local player is at +0x3570 and its character at +0x48.
constexpr DWORD kPlayerManager = 0xD8FB24;
constexpr DWORD kLocalPlayer = 0x3570;
constexpr DWORD kPlayerCharacter = 0x48;
constexpr DWORD kCharacterTable = 0xAB881C;
constexpr DWORD kCharacterFeet = 0x18C;
// Returns the vehicle a character sits in, or null. Called on the character.
constexpr DWORD kCharacterVehicle = 0x2962E0;
// Vehicle world matrix translation; vehicle class tables of the two boat kinds.
constexpr DWORD kVehiclePosition = 0x318;
constexpr DWORD kBoatTable = 0xAC00DC, kSeaTable = 0xABFC7C;
// Heights in metres around the sea level that count as in the water. A boat's origin sits near its waterline and a
// swimmer's or hoverboard rider's feet at or below the surface.
constexpr float kBoatBelow = 3.0f, kBoatAbove = 1.5f;
constexpr float kVehicleBelow = 3.0f, kVehicleAbove = 0.2f;
constexpr float kSwimmerBelow = 1.8f, kSwimmerAbove = 0.6f;
// The spawn manager owns the list of live vehicles, a vector of pointers at +0x274.
constexpr DWORD kSpawnManager = 0xD91918;
constexpr DWORD kVehicleList = 0x274;
// A jump further than this, plus the distance a fast boat covers, is a teleport and restarts the trail.
constexpr float kTeleport = 60.0f;
// Kelvin wake arms spread at about 19.5 degrees.
constexpr float kSpread = 0.35f;

template<class T>
T At(const BYTE* base, DWORD offset)
{
    T value;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

bool Within(float height, float below, float above)
{
    return height > kSeaLevel - below && height < kSeaLevel + above;
}

Reading ReadGuarded(const BYTE* image)
{
    Reading reading;
    __try
    {
        const auto* manager = At<const BYTE*>(image, kPlayerManager);
        const auto* player = manager ? At<const BYTE*>(manager, kLocalPlayer) : nullptr;
        const auto* character = player ? At<const BYTE*>(player, kPlayerCharacter) : nullptr;
        if (!character || At<const BYTE*>(character, 0) != image + kCharacterTable)
            return reading;
        const auto* vehicle =
            reinterpret_cast<const BYTE*(__thiscall*)(const BYTE*)>(const_cast<BYTE*>(image) + kCharacterVehicle)(character);
        if (vehicle)
        {
            const auto* table = At<const BYTE*>(vehicle, 0);
            const bool boat = table == image + kBoatTable || table == image + kSeaTable;
            std::memcpy(reading.position, vehicle + kVehiclePosition, sizeof(reading.position));
            const bool wet = boat ? Within(reading.position[1], kBoatBelow, kBoatAbove) :
                Within(reading.position[1], kVehicleBelow, kVehicleAbove);
            if (wet)
            {
                reading.source = boat ? Source::Boat : Source::Vehicle;
                reading.id = vehicle;
            }
        }
        else
        {
            std::memcpy(reading.position, character + kCharacterFeet, sizeof(reading.position));
            if (Within(reading.position[1], kSwimmerBelow, kSwimmerAbove))
            {
                reading.source = Source::Swimmer;
                reading.id = character;
            }
        }
        if (!std::isfinite(reading.position[0]) || !std::isfinite(reading.position[1]) || !std::isfinite(reading.position[2]))
            reading = {};
        return reading;
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return {};
    }
}

float Distance(float x0, float z0, float x1, float z1)
{
    return std::hypot(x1 - x0, z1 - z0);
}

int ReadBoatsGuarded(const BYTE* image, float x, float z, float range, Reading* boats, int capacity)
{
    int found = 0;
    __try
    {
        const auto* manager = At<const BYTE*>(image, kSpawnManager);
        if (!manager)
            return 0;
        const auto* begin = At<const BYTE* const*>(manager, kVehicleList);
        const auto* end = At<const BYTE* const*>(manager, kVehicleList + 4);
        if (!begin || end < begin || end - begin > 4096)
            return 0;
        for (auto* slot = begin; slot < end; ++slot)
        {
            const BYTE* vehicle = *slot;
            if (!vehicle)
                continue;
            const auto* table = At<const BYTE*>(vehicle, 0);
            if (table != image + kBoatTable && table != image + kSeaTable)
                continue;
            Reading boat{Source::Boat, vehicle, {}};
            std::memcpy(boat.position, vehicle + kVehiclePosition, sizeof(boat.position));
            if (!std::isfinite(boat.position[0]) || !std::isfinite(boat.position[2]) ||
                !Within(boat.position[1], kBoatBelow, kBoatAbove))
                continue;
            const float d = Distance(x, z, boat.position[0], boat.position[2]);
            if (d > range)
                continue;
            // Insertion keeps the nearest capacity boats in order.
            int at = found < capacity ? found++ : capacity;
            while (at > 0 && Distance(x, z, boats[at - 1].position[0], boats[at - 1].position[2]) > d)
            {
                if (at < capacity)
                    boats[at] = boats[at - 1];
                --at;
            }
            if (at < capacity)
                boats[at] = boat;
        }
        return found;
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return 0;
    }
}
}

int ReadBoats(const BYTE* image, float x, float z, float range, Reading* boats, int capacity) noexcept
{
    return image && capacity > 0 ? ReadBoatsGuarded(image, x, z, range, boats, capacity) : 0;
}

Reading ReadSource(const BYTE* image) noexcept
{
    return image ? ReadGuarded(image) : Reading{};
}

float HalfWidth(Source source)
{
    switch (source)
    {
    case Source::Boat:
        return 1.6f;
    case Source::Vehicle:
        return 1.0f;
    case Source::Swimmer:
        return 0.45f;
    default:
        return 0.0f;
    }
}

void Trail::Update(double time, bool isActive, float x, float z, float width)
{
    active = isActive;
    if (!active)
        return;
    halfWidth = width;
    if (count > 0)
    {
        const double elapsed = time - samples[0].time;
        const float moved = Distance(samples[0].x, samples[0].z, x, z);
        if (elapsed < 0.0 || moved > kTeleport + 40.0f * static_cast<float>(elapsed))
            count = 0;
    }
    head = {time, x, z, 0.0f};
    if (count > 0)
    {
        const double elapsed = time - samples[0].time;
        // Right after a stored sample the step is too short to time, so the head keeps that sample's speed.
        head.speed = elapsed < 0.05 ? samples[0].speed :
            Distance(samples[0].x, samples[0].z, x, z) / static_cast<float>(elapsed);
    }
    if (count == 0 || time - samples[0].time >= kInterval)
    {
        std::memmove(samples + 1, samples, sizeof(Sample) * (kSamples - 1));
        samples[0] = head;
        count = std::min(count + 1, kSamples);
    }
}

void Trail::Fill(double time, Constants& constants) const
{
    constants = {};
    const float lifetime = static_cast<float>(kSamples * kInterval);
    int n = 0;
    float fastest = 0.0f;
    const auto add = [&](const Sample& sample) {
        auto* row = constants.trail[n++];
        row[0] = sample.x;
        row[1] = sample.z;
        row[2] = static_cast<float>(time - sample.time);
        row[3] = sample.speed;
        fastest = std::max(fastest, sample.speed);
    };
    // While active the head is the source's current position and samples[0] may share its time.
    if (active && count > 0)
        add(head);
    for (int i = active && count > 0 && samples[0].time == head.time ? 1 : 0; i < count && n < kSamples; ++i)
        if (time - samples[i].time <= lifetime)
            add(samples[i]);
    if (n < 2)
        return;
    float reach = 0.0f;
    for (int i = 1; i < n; ++i)
        reach = std::max(reach, Distance(constants.trail[0][0], constants.trail[0][1], constants.trail[i][0],
            constants.trail[i][1]));
    constants.terms[0] = static_cast<float>(n);
    constants.terms[1] = halfWidth;
    constants.terms[2] = reach + halfWidth * 4.0f + kSpread * fastest * lifetime + 4.0f;
    constants.terms[3] = lifetime;
}
}
}
