#include "GpuTimer.h"
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <vector>
#include <windows.h>

namespace graphics::gpu
{
namespace
{
using Microsoft::WRL::ComPtr;

constexpr const char* kNames[kSectionCount] = {"game scene", "shadows", "water", "distant grass", "distant lights", "far traffic", "roads", "bounce", "sky", "shade", "clouds",
    "fog", "shafts", "grade", "precipitation", "underwater", "levels", "anti-aliasing", "sharpen"};
constexpr ULONGLONG kLogInterval = 30000;
constexpr ULONGLONG kFirstSample = 5000;
// Frames longer than this are menus, loads or pauses and stay out of the figures.
constexpr double kLongestFrame = 250.0;
// A frame longer than this counts as a hitch.
constexpr double kHitch = 50.0;
// Frames in flight before their queries are read.
constexpr int kSlots = 4;

struct Slot
{
    ComPtr<ID3D10Query> disjoint, start, end, begins[kSectionCount], ends[kSectionCount];
    bool used[kSectionCount]{};
    bool pending{};
};

struct Timer
{
    ID3D10Device* device{};
    Slot slots[kSlots];
    int current{-1};
    double sums[kSectionCount]{}, frameSum{};
    unsigned counts[kSectionCount]{}, frames{}, skipped{}, hitches{};
    std::vector<double> gpuFrames, cpuFrames;
    double cpuSum{};
    LARGE_INTEGER lastMark{}, frequency{};
    ULONGLONG nextLog{};
    bool failed{};
};
Timer timer;

bool Create(ID3D10Device* device)
{
    const D3D10_QUERY_DESC disjoint{D3D10_QUERY_TIMESTAMP_DISJOINT, 0}, stamp{D3D10_QUERY_TIMESTAMP, 0};
    for (auto& slot : timer.slots)
    {
        slot = {};
        if (FAILED(device->CreateQuery(&disjoint, &slot.disjoint)) || FAILED(device->CreateQuery(&stamp, &slot.start)) ||
            FAILED(device->CreateQuery(&stamp, &slot.end)))
            return false;
        for (int i = 0; i < kSectionCount; ++i)
            if (FAILED(device->CreateQuery(&stamp, &slot.begins[i])) || FAILED(device->CreateQuery(&stamp, &slot.ends[i])))
                return false;
    }
    return true;
}

double Milliseconds(UINT64 start, UINT64 end, UINT64 frequency)
{
    return end > start ? static_cast<double>(end - start) * 1000.0 / static_cast<double>(frequency) : 0.0;
}

// Adds a finished frame to the sums. False while the GPU is still on it.
bool Collect(Slot& slot)
{
    const UINT flags = D3D10_ASYNC_GETDATA_DONOTFLUSH;
    D3D10_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
    UINT64 start{}, end{};
    if (slot.disjoint->GetData(&disjoint, sizeof(disjoint), flags) != S_OK ||
        slot.start->GetData(&start, sizeof(start), flags) != S_OK || slot.end->GetData(&end, sizeof(end), flags) != S_OK)
        return false;
    UINT64 begins[kSectionCount]{}, ends[kSectionCount]{};
    for (int i = 0; i < kSectionCount; ++i)
        if (slot.used[i] && (slot.begins[i]->GetData(&begins[i], sizeof(UINT64), flags) != S_OK ||
            slot.ends[i]->GetData(&ends[i], sizeof(UINT64), flags) != S_OK))
            return false;
    slot.pending = false;
    if (disjoint.Disjoint || !disjoint.Frequency)
        return true;
    const double frame = Milliseconds(start, end, disjoint.Frequency);
    if (frame > kLongestFrame)
        return true;
    timer.frameSum += frame;
    timer.gpuFrames.push_back(frame);
    ++timer.frames;
    for (int i = 0; i < kSectionCount; ++i)
        if (slot.used[i])
        {
            timer.sums[i] += Milliseconds(begins[i], ends[i], disjoint.Frequency);
            ++timer.counts[i];
        }
    return true;
}

double Percentile99(std::vector<double>& values)
{
    if (values.empty())
        return 0.0;
    const auto at = values.begin() + static_cast<std::ptrdiff_t>((values.size() - 1) * 99 / 100);
    std::nth_element(values.begin(), at, values.end());
    return *at;
}

void Report(LogLine write)
{
    char line[1024];
    const double cpu = timer.cpuFrames.empty() ? 0.0 : timer.cpuSum / timer.cpuFrames.size();
    int length = std::snprintf(line, sizeof(line), "GPU ms over %u frames (%u over 250 ms left out): frame %.2f, "
        "99th percentile %.2f, CPU frame %.2f, CPU 99th percentile %.2f, CPU hitches over 50 ms %u", timer.frames,
        timer.skipped, timer.frameSum / timer.frames, Percentile99(timer.gpuFrames), cpu, Percentile99(timer.cpuFrames),
        timer.hitches);
    for (int i = 0; i < kSectionCount && length > 0 && length < static_cast<int>(sizeof(line)); ++i)
        if (timer.counts[i])
            length += std::snprintf(line + length, sizeof(line) - length, ", %s %.2f", kNames[i],
                timer.sums[i] / timer.frames);
    if (length > 0 && length < static_cast<int>(sizeof(line)) - 2)
        std::snprintf(line + length, sizeof(line) - length, ".");
    write(line);
}

void FinishInterval(ULONGLONG now, LogLine write)
{
    if (now < timer.nextLog)
        return;
    // CPU samples keep arriving even when all GPU queries time out.
    if (write && timer.cpuSum > 0.0)
    {
        char line[128];
        std::snprintf(line, sizeof(line), "Scene rate %.1f FPS over %zu intervals, excluding %u pauses over 250 ms.",
            1000.0 * timer.cpuFrames.size() / timer.cpuSum, timer.cpuFrames.size(), timer.skipped);
        write(line);
    }
    if (write && timer.frames)
        Report(write);
    for (auto& sum : timer.sums)
        sum = 0.0;
    for (auto& count : timer.counts)
        count = 0;
    timer.frameSum = timer.cpuSum = 0.0;
    timer.frames = timer.skipped = timer.hitches = 0;
    timer.gpuFrames.clear();
    timer.cpuFrames.clear();
    timer.nextLog = now + kLogInterval;
}
} // namespace

void Frame(ID3D10Device* device, LogLine write)
{
    if (timer.failed)
        return;
    if (device != timer.device)
    {
        timer = {};
        timer.device = device;
        if (!Create(device))
        {
            timer.failed = true;
            write("Could not create the GPU timer queries. GPU times are not logged.");
            return;
        }
        timer.nextLog = GetTickCount64() + kFirstSample;
        QueryPerformanceFrequency(&timer.frequency);
    }
    LARGE_INTEGER mark{};
    QueryPerformanceCounter(&mark);
    if (timer.lastMark.QuadPart && timer.frequency.QuadPart)
    {
        const double cpu = static_cast<double>(mark.QuadPart - timer.lastMark.QuadPart) * 1000.0 /
            static_cast<double>(timer.frequency.QuadPart);
        if (cpu > kLongestFrame)
            ++timer.skipped;
        else
        {
            timer.cpuSum += cpu;
            timer.cpuFrames.push_back(cpu);
            if (cpu > kHitch)
                ++timer.hitches;
        }
    }
    timer.lastMark = mark;
    if (timer.current >= 0)
    {
        auto& open = timer.slots[timer.current];
        open.end->End();
        open.disjoint->End();
        open.pending = true;
    }
    for (auto& slot : timer.slots)
        if (slot.pending)
            Collect(slot);
    FinishInterval(GetTickCount64(), write);
    const int next = (timer.current + 1) % kSlots;
    auto& slot = timer.slots[next];
    // A frame still on the GPU after a full ring is dropped from the averages.
    slot.pending = false;
    for (auto& used : slot.used)
        used = false;
    timer.current = next;
    slot.disjoint->Begin();
    slot.start->End();
}

void Begin(ID3D10Device* device, Section section)
{
    if (timer.failed || timer.current < 0 || device != timer.device)
        return;
    auto& slot = timer.slots[timer.current];
    if (slot.used[section])
        return;
    slot.used[section] = true;
    slot.begins[section]->End();
}

void End(ID3D10Device* device, Section section)
{
    if (timer.failed || timer.current < 0 || device != timer.device || !timer.slots[timer.current].used[section])
        return;
    timer.slots[timer.current].ends[section]->End();
}
} // namespace graphics::gpu
