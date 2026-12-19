#include <Windows.h>
#include "JC2Logging.h"
#include "JC2Settings.h"
#include "Device.h"
#include "Options.h"
#include "Sharpen.h"
#include <atomic>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>

namespace
{
constexpr DWORD kGetCommandLineA = 0x9930AC; // JustCause2.exe import slot, read by WinMain's option parser.

using CommandLineFn = LPSTR(WINAPI*)();
CommandLineFn originalCommandLine;
std::string suffix;
std::string combined;
std::string lastSource;
std::atomic<unsigned> calls{};
wchar_t logPath[MAX_PATH]{};
float sharpening{};

void Log(const char* message)
{
    jc2::logging::Write(logPath, message);
}

void DeviceCreated(ID3D10Device*)
{
    static bool installed{};
    if (sharpening > 0.0f && !installed)
        installed = graphics::InstallSharpening(sharpening, &Log);
}

bool Supported(const IMAGE_NT_HEADERS32& nt)
{
    return nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
        nt.FileHeader.TimeDateStamp == 0x4C1B5791 && nt.OptionalHeader.SizeOfImage == 0x10D2000;
}

int Setting(const wchar_t* ini, const wchar_t* key, int fallback)
{
    wchar_t text[32]{};
    GetPrivateProfileStringW(L"General", key, L"", text, static_cast<DWORD>(std::size(text)), ini);
    wchar_t* end{};
    const long value = std::wcstol(text, &end, 10);
    return end != text && *end == L'\0' ? static_cast<int>(value) : fallback;
}

graphics::Options ReadOptions(const wchar_t* ini)
{
    graphics::Options options;
    options.window = static_cast<graphics::WindowMode>(Setting(ini, L"WindowMode", 0));
    options.frameLimit = Setting(ini, L"FrameLimit", options.frameLimit);
    options.vsync = Setting(ini, L"VSync", options.vsync);
    options.refreshRate = Setting(ini, L"RefreshRate", options.refreshRate);
    options.fieldOfView = Setting(ini, L"FieldOfView", options.fieldOfView);
    options.frameLatency = Setting(ini, L"FrameLatency", options.frameLatency);
    options.filmGrain = Setting(ini, L"FilmGrain", options.filmGrain);
    options.edgeFade = Setting(ini, L"EdgeFade", options.edgeFade);
    options.shadowDistance = Setting(ini, L"ShadowDistance", options.shadowDistance);
    options.hbao = Setting(ini, L"HBAO", options.hbao);
    options.adapter = Setting(ini, L"Adapter", options.adapter);
    options.anisotropy = Setting(ini, L"Anisotropy", options.anisotropy);
    options.ambientOcclusion = Setting(ini, L"AmbientOcclusion", options.ambientOcclusion);
    options.shadowResolution = Setting(ini, L"ShadowResolution", options.shadowResolution);
    options.pointLightSpecular = Setting(ini, L"PointLightSpecular", options.pointLightSpecular);
    options.postEffects = Setting(ini, L"PostEffects", options.postEffects);
    options.swapChainBuffers = Setting(ini, L"SwapChainBuffers", options.swapChainBuffers);
    options.mipBias = Setting(ini, L"MipBias", options.mipBias);
    options.sharpening = Setting(ini, L"Sharpening", options.sharpening);
    return graphics::Sanitized(options);
}

// The game copies the returned string immediately, so one rebuilt buffer serves every call.
LPSTR WINAPI CommandLine()
{
    const LPSTR source = originalCommandLine();
    if (!source || suffix.empty())
        return source;
    if (lastSource != source || combined.empty())
    {
        lastSource = source;
        combined = source;
        while (!combined.empty() && (combined.back() == ' ' || combined.back() == '\t'))
            combined.pop_back();
        combined += suffix;
    }
    if (calls.fetch_add(1) == 0 && *logPath)
    {
        const std::string line = "The game read its command line: " + combined;
        Log(line.c_str());
    }
    return combined.data();
}

bool InstallHook(BYTE* image)
{
    auto* slot = reinterpret_cast<CommandLineFn*>(image + kGetCommandLineA);
    const auto kernel = GetModuleHandleW(L"kernel32.dll");
    const auto stock = kernel ? reinterpret_cast<CommandLineFn>(GetProcAddress(kernel, "GetCommandLineA")) : nullptr;
    MEMORY_BASIC_INFORMATION region{};
    if (!stock || !VirtualQuery(slot, &region, sizeof(region)) || region.State != MEM_COMMIT)
        return false;
    // Another plugin may already wrap the import. Chain to whatever the slot holds.
    originalCommandLine = *slot;
    if (!originalCommandLine)
        return false;
    DWORD previous{};
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous))
        return false;
    const auto before = InterlockedCompareExchangePointer(reinterpret_cast<void**>(slot),
        reinterpret_cast<void*>(&CommandLine), reinterpret_cast<void*>(originalCommandLine));
    DWORD ignored{};
    VirtualProtect(slot, sizeof(*slot), previous, &ignored);
    return before == reinterpret_cast<void*>(originalCommandLine);
}

void DesktopSize(int& width, int& height)
{
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    width = height = 0;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode))
    {
        width = static_cast<int>(mode.dmPelsWidth);
        height = static_cast<int>(mode.dmPelsHeight);
    }
}
}

extern "C" __declspec(dllexport) void __cdecl InitializeASI()
{
    static LONG initialized{};
    if (InterlockedExchange(&initialized, 1))
        return;
    wchar_t exe[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return;
    const auto root = std::filesystem::path(exe).parent_path();
    const auto ini = jc2::SettingsFile(root, "jc2.graphics-options");
    auto* image = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const bool supported = dos && dos->e_magic == IMAGE_DOS_SIGNATURE &&
        Supported(*reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + dos->e_lfanew));
    if (jc2::logging::Enabled(ini.c_str(), L"General"))
    {
        const auto log = root / L"JC2GraphicsOptions.log";
        wcscpy_s(logPath, log.c_str());
        DeleteFileW(log.c_str());
        Log(supported ? "Graphics Options " MOD_VERSION " loaded." : "Graphics Options " MOD_VERSION " unsupported executable.");
    }
    if (!supported)
        return;

    const auto options = ReadOptions(ini.c_str());
    if (options.mipBias > 0 || options.sharpening > 0)
    {
        char line[96];
        sprintf_s(line, "Texture mip bias +%.2f, sharpening %d%%.", options.mipBias / 100.0, options.sharpening);
        Log(line);
        sharpening = options.sharpening / 100.0f;
        if (!graphics::WatchDevice(image, options.mipBias / 100.0f, &DeviceCreated, &Log))
            Log("Could not watch device creation. Mip bias and sharpening are off.");
    }
    int width{}, height{};
    DesktopSize(width, height);
    const LPSTR current = GetCommandLineA();
    std::string skipped;
    suffix = graphics::LaunchOptions(options, current ? current : "", width, height, &skipped);
    if (*logPath)
    {
        char line[160];
        sprintf_s(line, "Primary display %dx%d.", width, height);
        Log(line);
        if (!skipped.empty())
            Log(("Kept the game's existing launch options: " + skipped).c_str());
        Log(suffix.empty() ? "Every option uses the game setting." : ("Adding launch options: " + suffix).c_str());
    }
    if (suffix.empty())
        return;
    if (!InstallHook(image))
    {
        suffix.clear();
        Log("Could not hook the command line. The game keeps its own settings.");
        return;
    }
    Log("Hooked the command line. Waiting for the game to read it.");
}
