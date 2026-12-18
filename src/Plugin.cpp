#include <Windows.h>
#include "JC2Logging.h"
#include "JC2Settings.h"
#include "Options.h"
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

void Log(const char* message)
{
    jc2::logging::Write(logPath, message);
}

bool Supported(const IMAGE_NT_HEADERS32& nt)
{
    return nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386 &&
        nt.FileHeader.TimeDateStamp == 0x4C1B5791 && nt.OptionalHeader.SizeOfImage == 0x10D2000;
}

bool Enabled(const wchar_t* ini)
{
    return GetPrivateProfileIntW(L"General", L"Enabled", 1, ini) != 0;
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
    const bool enabled = Enabled(ini.c_str());
    if (jc2::logging::Enabled(ini.c_str(), L"General"))
    {
        const auto log = root / L"JC2GraphicsOptions.log";
        wcscpy_s(logPath, log.c_str());
        DeleteFileW(log.c_str());
        Log(!supported ? "Graphics Options " MOD_VERSION " unsupported executable." :
            enabled ? "Graphics Options " MOD_VERSION " enabled." : "Graphics Options " MOD_VERSION " disabled.");
    }
    if (!supported || !enabled)
        return;

    const auto options = ReadOptions(ini.c_str());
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
