#include <Windows.h>
#include "GameSites.h"
#include "JC2Display.h"
#include "JC2Imports.h"
#include "JC2Logging.h"
#include "JC2Pages.h"
#include "Device.h"
#include "Options.h"
#include "Scene.h"
#include "Shaders.h"
#include "ShaderCache.h"
#include "WaterMap.h"
#include "Lights.h"
#include "WaterTextures.h"
#include "JC2Window.h"
#include "../include/GraphicsOptionsAtmosphere.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace
{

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

// Fade width as a fraction of each glow's radius.
constexpr float kSoftGlowEdge[]{0.0f, 0.5f, 1.0f};
graphics::ShaderOptions shaderOptions{};
const BYTE* gameImage{};

void DeviceCreated(ID3D10Device* device)
{
    graphics::InstallShaderSwaps(device, shaderOptions, gameImage, &Log);
}

int Setting(const wchar_t* ini, const wchar_t* key, int fallback)
{
    wchar_t text[32]{};
    GetPrivateProfileStringW(L"General", key, L"", text, static_cast<DWORD>(std::size(text)), ini);
    wchar_t* end{};
    const long value = std::wcstol(text, &end, 10);
    return end != text && *end == L'\0' ? static_cast<int>(value) : fallback;
}

int FrameLimit(const std::filesystem::path& path)
{
    std::ifstream cap(path);
    int fps{};
    return cap >> fps && fps > 0 && fps <= 1000 ? fps : 0;
}

graphics::Options ReadOptions(const wchar_t* ini);

/// <summary>Replaces the older Post Anti-Aliasing and MSAA keys with the Anti-Aliasing choice they map to.</summary>
void MigrateAntiAliasing(const wchar_t* ini)
{
    if (Setting(ini, L"AntiAliasingMode", -1) != -1)
        return;
    const int post = Setting(ini, L"AntiAliasing", 0), msaa = Setting(ini, L"Msaa", graphics::kGameSetting);
    const int choice = graphics::AntiAliasingFromLegacy(post, msaa);
    WritePrivateProfileStringW(L"General", L"AntiAliasingMode", std::to_wstring(choice).c_str(), ini);
    WritePrivateProfileStringW(L"General", L"AntiAliasing", nullptr, ini);
    WritePrivateProfileStringW(L"General", L"Msaa", nullptr, ini);
    char line[128];
    sprintf_s(line, "Anti-Aliasing set to %d from Post Anti-Aliasing %d and MSAA %d.", choice, post, msaa);
    Log(line);
}

jc2::LiveSettings liveSettings{"jc2.graphics-options"};
wchar_t settingsPath[MAX_PATH]{};

std::filesystem::path gameRoot;
graphics::SceneFilters launchFilters;

void StartBakes(bool terrain, bool lights)
{
    static bool terrainStarted{}, lightsStarted{};
    if (terrain && !terrainStarted)
    {
        terrainStarted = true;
        graphics::watermap::Start(gameRoot, &Log);
    }
    if (lights && !lightsStarted)
    {
        lightsStarted = true;
        graphics::lights::Start(gameRoot, &Log);
    }
}

void SetCalibration(jc2::DisplayOptionsV1& display, const graphics::Options& options)
{
    display.paperWhite = static_cast<float>(options.hdrPaperWhite);
    display.peakBrightness = static_cast<float>(options.hdrPeak);
    display.contrast = static_cast<float>(options.hdrContrast) / 100.0f;
    display.saturation = static_cast<float>(options.hdrSaturation) / 100.0f;
    display.highlights = static_cast<float>(options.hdrHighlights) / 100.0f;
    display.log = &Log;
}

graphics::SceneFilters Filters(const graphics::Options& options)
{
    return {options.antiAliasing, options.sharpening / 100.0f, options.fog, options.sunShafts,
        options.clouds, options.bounce, options.precipitation, options.cloudShadows > 0 && options.clouds > 0,
        options.skyAmbient > 0, options.weatherGrade > 0, options.water > 0, options.distantGrass, true, options.cloudQuality,
        options.distantLights, options.farTraffic > 0, options.bokeh};
}

void ReadLive(ID3D10Device* device)
{
    static bool pending{};
    static graphics::SceneFilters next;
    static graphics::ShaderOptions shaders;
    if (liveSettings.Changed())
    {
        const auto options = ReadOptions(settingsPath);
        graphics::SetLevels(options.brightness / 100.0f, options.gamma / 100.0f);
        if (jc2::DisplayHdr() != jc2::HdrMode::Off)
        {
            jc2::DisplayOptionsV1 calibration{};
            SetCalibration(calibration, options);
            if (!jc2::UpdateHdrCalibration(calibration))
                Log("Could not update HDR calibration. Install Asset Composition 1.32.5 or later.");
        }
        StartBakes(options.distantGrass > 0, options.distantLights > 0);
        next = Filters(options);
        // These depend on the startup MSAA mode, projection hooks and water shaders.
        next.antiAliasing = launchFilters.antiAliasing;
        next.underwater = launchFilters.underwater;
        shaders = shaderOptions;
        shaders.glowEdge = kSoftGlowEdge[options.softGlow];
        shaders.hideClouds = next.clouds > 0;
        shaders.precipitation = next.precipitation;
        shaders.terrain = options.terrainDetail;
        pending = true;
        char line[96];
        sprintf_s(line, "Brightness %d%%, gamma %.2f.", options.brightness, options.gamma / 100.0f);
        Log(line);
    }
    if (!pending)
        return;
    const auto result = graphics::UpdateSceneFilters(device, next);
    pending = result == graphics::FilterUpdate::Pending;
    if (result == graphics::FilterUpdate::Applied)
    {
        graphics::SetLiveShaderOptions(shaders);
        char line[128];
        sprintf_s(line, "Applied live graphics settings: Bokeh %d, sharpening %.0f%%, clouds %d, fog %d.",
            next.bokeh, next.sharpening * 100.0f, next.clouds, next.fog);
        Log(line);
    }
}

graphics::Options ReadOptions(const wchar_t* ini)
{
    graphics::Options options;
    options.window = static_cast<graphics::WindowMode>(Setting(ini, L"WindowMode", 0));
    options.vsync = Setting(ini, L"VSync", options.vsync);
    options.refreshRate = Setting(ini, L"RefreshRate", options.refreshRate);
    options.fieldOfView = Setting(ini, L"FieldOfView", options.fieldOfView);
    options.inputSmoothing = Setting(ini, L"InputSmoothing", options.inputSmoothing);
    options.frameLatency = Setting(ini, L"FrameLatency", options.frameLatency);
    options.filmGrain = Setting(ini, L"FilmGrain", options.filmGrain);
    options.edgeFade = Setting(ini, L"EdgeFade", options.edgeFade);
    options.shadowDistance = Setting(ini, L"ShadowDistance", options.shadowDistance);
    options.hbao = Setting(ini, L"HBAO", options.hbao);
    options.geometricDetail = Setting(ini, L"GeometricDetail", options.geometricDetail);
    options.lodDistance = Setting(ini, L"LodDistance", options.lodDistance);
    options.adapter = Setting(ini, L"Adapter", options.adapter);
    options.anisotropy = Setting(ini, L"Anisotropy", options.anisotropy);
    options.ambientOcclusion = Setting(ini, L"AmbientOcclusion", options.ambientOcclusion);
    options.shadowResolution = Setting(ini, L"ShadowResolution", options.shadowResolution);
    options.pointLightSpecular = Setting(ini, L"PointLightSpecular", options.pointLightSpecular);
    options.postEffects = Setting(ini, L"PostEffects", options.postEffects);
    options.swapChainBuffers = Setting(ini, L"SwapChainBuffers", options.swapChainBuffers);
    options.mipBias = Setting(ini, L"MipBias", options.mipBias);
    options.sharpening = Setting(ini, L"Sharpening", options.sharpening);
    options.bokeh = Setting(ini, L"Bokeh", options.bokeh);
    const int antiAliasing = Setting(ini, L"AntiAliasingMode", 0);
    options.antiAliasing = antiAliasing / 100;
    options.msaa = antiAliasing % 100 == 0 ? graphics::kGameSetting : antiAliasing % 100;
    options.brightness = Setting(ini, L"Brightness", options.brightness);
    options.cloudQuality = Setting(ini, L"CloudQuality", options.cloudQuality);
    options.gamma = Setting(ini, L"Gamma", options.gamma);
    options.fog = Setting(ini, L"HeightFog", options.fog);
    options.sunShafts = Setting(ini, L"SunShafts", options.sunShafts);
    options.clouds = Setting(ini, L"VolumetricClouds", options.clouds);
    options.bounce = Setting(ini, L"BounceLight", options.bounce);
    options.cloudShadows = Setting(ini, L"CloudShadows", options.cloudShadows);
    options.skyAmbient = Setting(ini, L"SkyAmbient", options.skyAmbient);
    options.weatherGrade = Setting(ini, L"WeatherGrade", options.weatherGrade);
    options.softGlow = Setting(ini, L"SoftLightGlow", options.softGlow);
    options.water = Setting(ini, L"Water", options.water);
    options.sky = Setting(ini, L"Sky", options.sky);
    options.precipitation = Setting(ini, L"Precipitation", options.precipitation);
    options.distantGrass = Setting(ini, L"DistantGrass", options.distantGrass);
    options.distantLights = Setting(ini, L"DistantLights", options.distantLights);
    options.farTraffic = Setting(ini, L"FarTraffic", options.farTraffic);
    options.terrainDetail = Setting(ini, L"TerrainDetail", options.terrainDetail);
    options.terrainDistance = Setting(ini, L"TerrainDistance", options.terrainDistance);
    options.renderScale = Setting(ini, L"RenderScale", options.renderScale);
    options.nativeHud = Setting(ini, L"HudResolution", 0) == 0;
    options.hdr = Setting(ini, L"Hdr", 0);
    options.hdrPaperWhite = Setting(ini, L"HdrPaperWhite", options.hdrPaperWhite);
    options.hdrContrast = Setting(ini, L"HdrContrast", options.hdrContrast);
    options.hdrSaturation = Setting(ini, L"HdrSaturation", options.hdrSaturation);
    options.hdrHighlights = Setting(ini, L"HdrHighlights", options.hdrHighlights);
    options.hdrPeak = Setting(ini, L"HdrPeak", options.hdrPeak);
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

bool InstallHook()
{
    // Another plugin may already wrap the import. Chain to whatever the slot holds.
    return jc2::HookImport(nullptr, "kernel32.dll", "GetCommandLineA", reinterpret_cast<void*>(&CommandLine),
        reinterpret_cast<void**>(&originalCommandLine));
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

extern "C" __declspec(dllexport) int __cdecl GraphicsOptionsSetAtmosphere(const GraphicsOptionsAtmosphereV1* atmosphere)
{
    if (!atmosphere)
    {
        graphics::SetAtmosphereOverride(nullptr);
        Log("Another mod restored the stock atmosphere.");
        return 1;
    }
    if (atmosphere->size != sizeof(GraphicsOptionsAtmosphereV1) && atmosphere->size != sizeof(GraphicsOptionsAtmosphereV2) &&
        atmosphere->size != sizeof(GraphicsOptionsAtmosphereV3) && atmosphere->size != sizeof(GraphicsOptionsAtmosphereV4))
        return 0;
    graphics::AtmosphereOverride value;
    value.fogDensity = atmosphere->fogDensity;
    for (int i = 0; i < 3; ++i)
        value.fogColor[i] = atmosphere->fogColor[i];
    value.fogColorWeight = atmosphere->fogColorWeight;
    value.cloudCoverage = atmosphere->cloudCoverage;
    value.haze = atmosphere->haze;
    if (atmosphere->size >= sizeof(GraphicsOptionsAtmosphereV2))
        value.fogHeight = reinterpret_cast<const GraphicsOptionsAtmosphereV2*>(atmosphere)->fogHeight;
    if (atmosphere->size >= sizeof(GraphicsOptionsAtmosphereV3))
    {
        const auto* v3 = reinterpret_cast<const GraphicsOptionsAtmosphereV3*>(atmosphere);
        value.precipitation = v3->precipitation;
        value.snowShare = v3->snowShare;
        value.dustShare = v3->dustShare;
        value.windSpeed = v3->windSpeed;
        value.windDirection[0] = v3->windDirection[0];
        value.windDirection[1] = v3->windDirection[1];
    }
    const bool instant = atmosphere->size == sizeof(GraphicsOptionsAtmosphereV4) &&
        (reinterpret_cast<const GraphicsOptionsAtmosphereV4*>(atmosphere)->flags & GRAPHICS_OPTIONS_ATMOSPHERE_INSTANT);
    graphics::SetAtmosphereOverride(&value, instant);
    if (instant)
        Log("Another mod set the atmosphere to show at once.");
    static std::atomic<bool> logged{};
    if (!logged.exchange(true))
    {
        char line[384];
        sprintf_s(line, "Another mod set the atmosphere: fog density x%.2f, fog height x%.2f, fog colour %.2f %.2f %.2f "
            "at %.0f%%, cloud coverage %.2f, haze x%.2f, precipitation %.2f with %.0f%% snow and %.0f%% dust, wind %.1f m/s "
            "towards %.2f %.2f. Later calls are not logged.", value.fogDensity, value.fogHeight, value.fogColor[0],
            value.fogColor[1], value.fogColor[2], value.fogColorWeight * 100.0f, value.cloudCoverage, value.haze,
            value.precipitation, value.snowShare * 100.0f, value.dustShare * 100.0f, value.windSpeed,
            value.windDirection[0], value.windDirection[1]);
        Log(line);
    }
    return 1;
}

// LOD Distance points the Ultra scale loads (GameSites.h) at its own values.
constexpr float kUltraScale = 3.0f;
float lodScale = kUltraScale, lodInverse = 1.0f / kUltraScale;

/// <summary>Logs the address space the game uses every minute.</summary>
void WatchMemory()
{
    for (;;)
    {
        MEMORYSTATUSEX status{sizeof(status)};
        if (GlobalMemoryStatusEx(&status))
        {
            char line[128];
            sprintf_s(line, "Address space in use: %llu of %llu MB.",
                (status.ullTotalVirtual - status.ullAvailVirtual) >> 20, status.ullTotalVirtual >> 20);
            Log(line);
        }
        Sleep(60000);
    }
}

/// <summary>Overwrites game code at an image offset.</summary>
bool WriteCode(BYTE* image, DWORD rva, const void* bytes, size_t size)
{
    DWORD previous{}, unused{};
    if (!VirtualProtect(image + rva, size, PAGE_EXECUTE_READWRITE, &previous))
        return false;
    std::memcpy(image + rva, bytes, size);
    VirtualProtect(image + rva, size, previous, &unused);
    FlushInstructionCache(GetCurrentProcess(), image + rva, size);
    return true;
}

/// <summary>Writes a float's address into an instruction's memory operand.</summary>
bool PointAt(BYTE* image, DWORD rva, const float* value)
{
    const auto address = static_cast<DWORD>(reinterpret_cast<UINT_PTR>(value));
    return WriteCode(image, rva, &address, sizeof(address));
}

void StartMemoryWatch()
{
    static std::atomic<bool> started{};
    if (*logPath && !started.exchange(true))
        std::thread(WatchMemory).detach();
}

// Model bounding radii, in metres, between which the LOD scale ramps from Ultra to LOD Distance's. Half the scene's
// colour draws in the run 6 captures came from models under 1-1.5 m, and a tenth from models over 13 m.
constexpr float kSmallRadius = 1.5f, kLargeRadius = 8.0f;
using LodSelectFn = bool(__thiscall*)(void* list, BYTE* state, DWORD a, DWORD b, DWORD meshes, const float* camera,
    float distanceSquared, DWORD flag);
LodSelectFn lodSelect{};
// Per-minute counts of model LOD selections, and of those that ran at a shorter range than the LOD scale.
std::atomic<unsigned> lodSelections{}, lodShortened{};
std::atomic<unsigned> lodCullEligible{}, lodCullCrossed{}, lodCullAlreadyOutside{};

enum class LodCullState { Ineligible, Within, Crossed, AlreadyOutside };

LodCullState ClassifyLodCull(DWORD flags, float inverseSquaredScale, float initialDistanceSquared, float adjustedDistanceSquared,
    const float* limits)
{
    const DWORD levels = (flags >> 26) & 7;
    if (!(flags & 2) || levels < 1 || levels > 5)
        return LodCullState::Ineligible;
    const float limit = limits[levels];
    if (initialDistanceSquared * inverseSquaredScale > limit)
        return LodCullState::AlreadyOutside;
    return adjustedDistanceSquared * inverseSquaredScale > limit ? LodCullState::Crossed : LodCullState::Within;
}

/// <summary>Returns the share of LOD Distance's extra range a model of this bounding radius gets: 0 for small props,
/// 1 for buildings and other large models, smooth in between.</summary>
float LodWeight(float radius)
{
    const float t = std::clamp((radius - kSmallRadius) / (kLargeRadius - kSmallRadius), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/// <summary>Runs the game's model LOD select as if the global LOD scale were the model's size-weighted scale.</summary>
/// <remarks>The game compares the squared distance over the squared scale, so dividing the distance by a smaller scale
/// ratio is the same as selecting with that scale. A model whose box is not loaded yet counts as large.</remarks>
bool __fastcall SizedLodSelect(void* list, void*, BYTE* state, DWORD a, DWORD b, DWORD meshes, const float* camera,
    float distanceSquared, DWORD flag)
{
    const bool diagnostics = *logPath != L'\0';
    if (diagnostics)
        ++lodSelections;
    const float initialDistanceSquared = distanceSquared;
    bool shortened = false;
    if (const auto* model = *reinterpret_cast<const float* const*>(state + 0xC4))
    {
        const float dx = model[4] - model[1], dy = model[5] - model[2], dz = model[6] - model[3];
        if (dx >= 0.0f && dy >= 0.0f && dz >= 0.0f && dx + dy + dz < 1e6f)
        {
            const float weight = LodWeight(0.5f * std::sqrt(dx * dx + dy * dy + dz * dz));
            if (weight < 1.0f)
            {
                const float ratio = lodScale / (kUltraScale + (lodScale - kUltraScale) * weight);
                distanceSquared *= ratio * ratio;
                shortened = true;
            }
        }
    }
    const bool selected = lodSelect(list, state, a, b, meshes, camera, distanceSquared, flag);
    if (diagnostics && shortened)
    {
        ++lodShortened;
        const auto cull = ClassifyLodCull(*reinterpret_cast<const DWORD*>(state + 0xC),
            *reinterpret_cast<const float*>(state + 8), initialDistanceSquared, distanceSquared,
            reinterpret_cast<const float*>(gameImage + kLodCullDistances));
        if (cull != LodCullState::Ineligible)
            ++lodCullEligible;
        if (cull == LodCullState::Crossed && !selected)
            ++lodCullCrossed;
        if (cull == LodCullState::AlreadyOutside)
            ++lodCullAlreadyOutside;
    }
    return selected;
}

/// <summary>Points a call instruction at a new target.</summary>
bool RedirectCall(BYTE* image, DWORD rva, const void* target)
{
    const auto relative = static_cast<LONG>(reinterpret_cast<const BYTE*>(target) - (image + rva + 5));
    return image[rva] == 0xE8 && WriteCode(image, rva + 1, &relative, sizeof(relative));
}

/// <summary>Logs the model LOD selections of the last minute once a minute.</summary>
void WatchLodSelections()
{
    for (;;)
    {
        Sleep(60000);
        const unsigned total = lodSelections.exchange(0), shortened = lodShortened.exchange(0);
        char line[192];
        sprintf_s(line, "Model LOD selections in the last minute: %u, %u of them (%.0f%%) at a shorter range for models "
            "under %.1f m radius.", total, shortened, total ? 100.0 * shortened / total : 0.0, kLargeRadius);
        Log(line);
        const unsigned eligible = lodCullEligible.exchange(0), crossed = lodCullCrossed.exchange(0),
            outside = lodCullAlreadyOutside.exchange(0);
        sprintf_s(line, "LOD distance culling: %u shortened selections eligible for the cutoff, %u newly culled, "
            "%u already outside at the full LOD range.", eligible, crossed, outside);
        Log(line);
    }
}

/// <summary>Scales the Ultra LOD distances to percent of the game's, for large models in full and small props not at
/// all.</summary>
bool ExtendLodDistance(BYTE* image, int percent)
{
    lodScale = kUltraScale * static_cast<float>(percent) / 100.0f;
    lodInverse = 1.0f / lodScale;
    if (!PointAt(image, kUltraScaleLoad, &lodScale) || !PointAt(image, kUltraInverseLoad, &lodInverse))
        return false;
    lodSelect = reinterpret_cast<LodSelectFn>(image + kLodSelect);
    if (!RedirectCall(image, kLodSelectCall, &SizedLodSelect) || !RedirectCall(image, kLodSelectOtherCall, &SizedLodSelect))
        return false;
    char line[224];
    sprintf_s(line, "LOD distance %d%% of Ultra: LOD scale %.2f, inverse %.3f (Ultra 3.00, 0.333). Models keep Ultra "
        "range under %.1f m radius and get the full scale from %.1f m.", percent, lodScale, lodInverse, kSmallRadius,
        kLargeRadius);
    Log(line);
    StartMemoryWatch();
    if (*logPath)
        std::thread(WatchLodSelections).detach();
    return true;
}

// Drawing the whole terrain node ring (GameSites.h) moves the window's nearest edge from 3 to 3.5 node sizes.
constexpr float kStockMorphStart = 2.25f, kExtendedMorphStart = 2.75f;
// Each level reaches the coarser surface before its ring's nearest edge, and the coarser level starts morphing past the
// finer ring's far corner at 4.5 finer node sizes.
static_assert(kExtendedMorphStart + 0.5f < 3.5f && 2.0f * kExtendedMorphStart >= 4.5f,
    "The terrain morph must end inside the ring.");

/// <summary>Draws every resident terrain mesh node and moves the level morph out to match.</summary>
bool ExtendTerrainDistance(BYTE* image)
{
    const BYTE inside = 1;
    if (!WriteCode(image, kOutsideWindowFlag, &inside, 1) || !PointAt(image, kNearMorphLoad, &kExtendedMorphStart) ||
        !PointAt(image, kFarMorphLoad, &kExtendedMorphStart))
        return false;
    char line[400];
    int length = sprintf_s(line, "Terrain mesh distance Extended: 8 x 8 mesh nodes per level, morph %.2f-%.2f node sizes "
        "(stock 7 x 7, %.2f-%.2f). Full detail ends, then morph ends, per mesh spacing:", kExtendedMorphStart,
        kExtendedMorphStart + 0.5f, kStockMorphStart, kStockMorphStart + 0.5f);
    for (int spacing = 1; spacing <= 32; spacing *= 2)
    {
        const float node = 16.0f * static_cast<float>(spacing);
        length += sprintf_s(line + length, sizeof(line) - length, " %d m %.0f-%.0f (stock %.0f-%.0f)%s", spacing,
            kExtendedMorphStart * node, (kExtendedMorphStart + 0.5f) * node, kStockMorphStart * node,
            (kStockMorphStart + 0.5f) * node, spacing < 32 ? "," : ".");
    }
    Log(line);
    StartMemoryWatch();
    return true;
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
    if (jc2::logging::Enabled(ini.c_str(), L"General"))
    {
        const auto log = root / L"GraphicsOptions.log";
        wcscpy_s(logPath, log.c_str());
        DeleteFileW(log.c_str());
        Log("Graphics Options " MOD_VERSION " loaded.");
    }

    MigrateAntiAliasing(ini.c_str());
    auto options = ReadOptions(ini.c_str());
    if (options.hdr && (GetAsyncKeyState(VK_SHIFT) & 0x8000))
    {
        options.hdr = 0;
        Log("Shift held at startup. HDR disabled for this session.");
    }
    options.frameLimit = FrameLimit(jc2::PageFile(root, "jc2.graphics-options", "FRAME_LIMIT"));
    jc2::DisplayOptionsV1 display{};
    display.renderScale = static_cast<unsigned>(options.renderScale);
    display.nativeHud = options.nativeHud;
    display.hdr = static_cast<jc2::HdrMode>(options.hdr);
    SetCalibration(display, options);
    if (!jc2::ConfigureDisplay(display))
        Log("Could not set the display output. Render Scale and HDR need Asset Composition 0.19.0 or later.");
    const int roadMips = Setting(ini.c_str(), L"RoadMips", 0);
    if (roadMips > 0)
        Log(roadMips == 1 ? "Texture Mips: Complete. Asset Composition publishes the rebuilt textures."
                          : "Texture Mips: Fade Detail. Asset Composition publishes the rebuilt textures.");
    if (options.mipBias > 0)
    {
        char line[64];
        sprintf_s(line, "Texture mip bias +%.2f.", options.mipBias / 100.0);
        Log(line);
    }
    gameImage = image;
    if (options.lodDistance > 100 && !ExtendLodDistance(image, options.lodDistance))
        Log("Could not extend the LOD distance.");
    if (options.terrainDistance > 0 && !ExtendTerrainDistance(image))
        Log("Could not extend the terrain mesh distance.");
    shaderOptions = {kSoftGlowEdge[options.softGlow], options.water, options.sky, options.clouds > 0,
        true, true, options.precipitation, options.terrainDetail, *logPath != L'\0', true};
    graphics::shadercache::Initialize(root);
    if (shaderOptions.Any())
        graphics::QueueShaderCompile(shaderOptions, &Log);
    if ((options.mipBias > 0 || shaderOptions.Any()) &&
        !graphics::WatchDevice(image, options.mipBias / 100.0f, shaderOptions.Any() ? &DeviceCreated : nullptr, &Log))
        Log("Could not watch device creation. Mip bias and shader swaps are off.");
    if (options.water > 0)
    {
        static std::filesystem::path packRoot;
        packRoot = root;
        if (!jc2::ScheduleStartup("GraphicsOptions::WaterTextures", [] { return graphics::water::RegisterPacks(packRoot, &Log); }))
            Log("Could not queue the water texture packs. Install Asset Composition 0.23.0 or later.");
    }
    gameRoot = root;
    StartBakes(options.water > 0 || options.distantGrass > 0, options.distantLights > 0);
    const auto filters = Filters(options);
    launchFilters = filters;
    graphics::SetLevels(options.brightness / 100.0f, options.gamma / 100.0f);
    {
        char line[320];
        sprintf_s(line, "Scene filters: anti-aliasing %d, sharpening %d%%, height fog %d, sun shafts %d, clouds %d, bounce light %d, "
            "precipitation %d, cloud shadows %d, sky ambient %d, weather grade %d, underwater %d, distant grass %d, distant lights %d, far traffic %d, bokeh %d.",
            options.antiAliasing, options.sharpening, options.fog, options.sunShafts, options.clouds, options.bounce,
            options.precipitation, filters.cloudShadows ? 1 : 0, options.skyAmbient, options.weatherGrade,
            filters.underwater ? 1 : 0, options.distantGrass, options.distantLights, options.farTraffic, options.bokeh);
        Log(line);
        wcscpy_s(settingsPath, ini.c_str());
        graphics::SetFrameCallback(&ReadLive);
        if (!graphics::InstallSceneFilters(image, filters, &Log))
            Log("Could not hook the HUD pass. Scene filters are off.");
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
    if (!InstallHook())
    {
        suffix.clear();
        Log("Could not hook the command line. The game keeps its own settings.");
        return;
    }
    Log("Hooked the command line. Waiting for the game to read it.");
}
