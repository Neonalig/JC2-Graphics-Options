#include "Device.h"
#include "JC2Imports.h"
#include <atomic>
#include <cstdio>
#include <cstring>

namespace graphics
{
namespace
{
constexpr DWORD kGameDevice = 0xFD9C74;     // JustCause2.exe RVA of the global ID3D10Device pointer.
// On NVIDIA drivers JC2 creates its device through NvAPI instead of D3DX10CreateDevice. The call writes the device to
// kNvDevice; the game moves it to kGameDevice afterwards.
constexpr DWORD kNvCreateDeviceCall = 0x538608, kNvDevice = 0xFD9C78;
constexpr unsigned kCreateSamplerState = 86; // ID3D10Device vtable index. The game calls [vtable+0x158].
constexpr unsigned kLoggedSamplers = 24;

using CreateDeviceFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D10_DRIVER_TYPE, HMODULE, UINT, ID3D10Device**);
using CreateSamplerFn = HRESULT(STDMETHODCALLTYPE*)(ID3D10Device*, const D3D10_SAMPLER_DESC*, ID3D10SamplerState**);

struct HookedTable
{
    void** table;
    CreateSamplerFn original;
};

HookedTable tables[4]{};
std::atomic<unsigned> tableCount{};
SRWLOCK tableLock = SRWLOCK_INIT;
float mipBias{};
DeviceCreated created{};
LogLine log{};
CreateDeviceFn createDevice{};
using NvCreateDeviceFn = int(__cdecl*)(void*, void*, void*, void*, void*, void*, void*, void*);
NvCreateDeviceFn nvCreateDevice{};
BYTE* gameImage{};
std::atomic<unsigned> samplers{}, biased{};

void Write(const char* message)
{
    if (log)
        log(message);
}

bool Patch(void** slot, void* expected, void* replacement)
{
    DWORD previous{};
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_EXECUTE_READWRITE, &previous))
        return false;
    const auto before = InterlockedCompareExchangePointer(slot, replacement, expected);
    DWORD unused{};
    VirtualProtect(slot, sizeof(*slot), previous, &unused);
    return before == expected;
}

CreateSamplerFn Original(ID3D10Device* device)
{
    const auto table = *reinterpret_cast<void***>(device);
    const unsigned count = tableCount.load(std::memory_order_acquire);
    for (unsigned i = 0; i < count; ++i)
        if (tables[i].table == table)
            return tables[i].original;
    return count ? tables[0].original : nullptr;
}

HRESULT STDMETHODCALLTYPE CreateSampler(ID3D10Device* device, const D3D10_SAMPLER_DESC* desc, ID3D10SamplerState** state)
{
    const auto original = Original(device);
    if (!original)
        return E_FAIL;
    if (!desc)
        return original(device, desc, state);
    const auto changed = Biased(*desc, mipBias);
    const bool apply = changed.MipLODBias != desc->MipLODBias;
    auto result = original(device, apply ? &changed : desc, state);
    const bool fallback = apply && FAILED(result);
    if (fallback)
        result = original(device, desc, state);
    const unsigned index = samplers.fetch_add(1);
    if (apply && !fallback)
        biased.fetch_add(1);
    if (index < kLoggedSamplers || fallback)
    {
        char line[200];
        std::snprintf(line, sizeof(line),
            "Sampler %u: filter 0x%X, max anisotropy %u, LOD %.2f to %.2f, bias %.2f to %.2f, result 0x%08lX%s.", index,
            static_cast<unsigned>(desc->Filter), desc->MaxAnisotropy, desc->MinLOD, desc->MaxLOD, desc->MipLODBias,
            apply && !fallback ? changed.MipLODBias : desc->MipLODBias, static_cast<unsigned long>(result),
            fallback ? ", rejected with the bias and created without it" : "");
        Write(line);
        if (index + 1 == kLoggedSamplers)
            Write("Further samplers are not logged.");
    }
    return result;
}

bool HookDevice(ID3D10Device* device)
{
    AcquireSRWLockExclusive(&tableLock);
    auto** table = *reinterpret_cast<void***>(device);
    const unsigned count = tableCount.load();
    bool hooked = false;
    for (unsigned i = 0; i < count && !hooked; ++i)
        hooked = tables[i].table == table;
    if (!hooked && count < std::size(tables))
    {
        void** slot = table + kCreateSamplerState;
        auto* current = *slot;
        if (current == reinterpret_cast<void*>(&CreateSampler))
            hooked = true;
        else if (current)
        {
            // Publish the original before the slot points at the hook.
            tables[count] = {table, reinterpret_cast<CreateSamplerFn>(current)};
            tableCount.store(count + 1, std::memory_order_release);
            hooked = Patch(slot, current, reinterpret_cast<void*>(&CreateSampler));
        }
    }
    ReleaseSRWLockExclusive(&tableLock);
    return hooked;
}

void Prepare(ID3D10Device* device, const char* when)
{
    char line[160];
    std::snprintf(line, sizeof(line), "%s device 0x%p.", when, static_cast<void*>(device));
    Write(line);
    if (created)
        created(device);
    if (mipBias == 0.0f)
        return;
    bool hooked = HookDevice(device);
    ID3D10Device1* device1{};
    if (SUCCEEDED(device->QueryInterface(__uuidof(ID3D10Device1), reinterpret_cast<void**>(&device1))) && device1)
    {
        hooked = HookDevice(device1) && hooked;
        device1->Release();
    }
    Write(hooked ? "Hooked sampler creation." : "Could not hook sampler creation.");
}

HRESULT WINAPI CreateDevice(IDXGIAdapter* adapter, D3D10_DRIVER_TYPE type, HMODULE software, UINT flags, ID3D10Device** device)
{
    const auto result = createDevice(adapter, type, software, flags, device);
    if (SUCCEEDED(result) && device && *device)
        Prepare(*device, "Created");
    else
    {
        char line[96];
        std::snprintf(line, sizeof(line), "D3DX10CreateDevice returned 0x%08lX.", static_cast<unsigned long>(result));
        Write(line);
    }
    return result;
}

int __cdecl NvCreateDevice(void* a, void* b, void* c, void* d, void* e, void* f, void* g, void* h)
{
    const auto result = nvCreateDevice(a, b, c, d, e, f, g, h);
    auto* device = *reinterpret_cast<ID3D10Device**>(gameImage + kNvDevice);
    if (result == 0 && device)
        Prepare(device, "Created NvAPI");
    return result;
}

/// Chains the game's NvAPI device creation call to NvCreateDevice.
bool HookNvDevice(BYTE* image)
{
    auto* call = image + kNvCreateDeviceCall;
    if (*call != 0xE8)
        return false;
    gameImage = image;
    LONG relative{};
    std::memcpy(&relative, call + 1, sizeof(relative));
    nvCreateDevice = reinterpret_cast<NvCreateDeviceFn>(call + 5 + relative);
    const LONG next = static_cast<LONG>(reinterpret_cast<DWORD>(&NvCreateDevice) - reinterpret_cast<DWORD>(call + 5));
    DWORD previous{};
    if (!VirtualProtect(call + 1, sizeof(next), PAGE_EXECUTE_READWRITE, &previous))
        return false;
    std::memcpy(call + 1, &next, sizeof(next));
    DWORD unused{};
    VirtualProtect(call + 1, sizeof(next), previous, &unused);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    return true;
}
}

bool WatchDevice(BYTE* image, float bias, DeviceCreated onCreated, LogLine logLine)
{
    mipBias = bias;
    created = onCreated;
    log = logLine;
    // A device made before this plugin loaded keeps the samplers it already has.
    if (auto* device = *reinterpret_cast<ID3D10Device**>(image + kGameDevice))
    {
        Prepare(device, "Existing");
        Write("Samplers created before the plugin loaded keep the stock bias.");
        return true;
    }
    Write(HookNvDevice(image) ? "Hooked NvAPI device creation." : "Could not hook NvAPI device creation.");
    // The slot holds the delay-load stub until the first call, or another plugin's hook. Either is safe to chain to.
    if (!jc2::HookImport(nullptr, "d3dx10_42.dll", "D3DX10CreateDevice", reinterpret_cast<void*>(&CreateDevice),
            reinterpret_cast<void**>(&createDevice)))
    {
        Write("Could not hook D3DX10CreateDevice.");
        return false;
    }
    char line[128];
    std::snprintf(line, sizeof(line), "Hooked D3DX10CreateDevice, previously 0x%p.",
        reinterpret_cast<void*>(createDevice));
    Write(line);
    return true;
}
}
