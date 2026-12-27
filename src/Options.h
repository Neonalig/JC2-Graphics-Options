#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <string_view>

namespace graphics
{
/// <summary>Leaves a setting to the game's own saved value.</summary>
constexpr int kGameSetting = -1;

enum class WindowMode { Game, Fullscreen, Windowed, Borderless };

/// <summary>Display choices from the Mods menu, as JC2 launch option values.</summary>
/// <remarks>
/// Percentages are 100 for the stock value. Zero frame limit, latency or refresh rate means unset.
/// Anisotropy is the game's /aniso index: 0 to 6 for 2x, 4x, 6x, 8x, 10x, 12x and 16x.
/// Swap chain buffers is the DXGI back buffer count, 1 to 3. Zero leaves the game's choice.
/// Input smoothing is a percentage of the game's /inputsmoothing exponent, 100 for stock.
/// Mip bias is in hundredths of a mip level and sharpening in hundredths of full strength. Anti-aliasing is 0 for off,
/// 1 for FXAA Low, 2 for FXAA High, 3 for SMAA and 4 for TAA; the menu offers FXAA High only. Fog, sun shafts and clouds are 0 for off, then three strengths; clouds scale the weather's coverage. None of these
/// six is a launch option.
/// Render scale is the 3D resolution in percent of the window, 50 to 200. Native HUD draws the HUD at the window
/// resolution. HDR paper white and peak are in nits; zero peak uses the display's own. Asset Composition applies these
/// five.
/// </remarks>
struct Options
{
    WindowMode window{WindowMode::Game};
    int frameLimit{};
    int vsync{kGameSetting};
    int refreshRate{};
    int fieldOfView{100};
    int inputSmoothing{100};
    int frameLatency{};
    int filmGrain{kGameSetting};
    int edgeFade{kGameSetting};
    int shadowDistance{100};
    int hbao{kGameSetting};
    int geometricDetail{kGameSetting};
    int lodDistance{100}; // Percent of the Ultra LOD distances; above 100 sets Geometric Detail to Ultra.
    int adapter{kGameSetting};
    int anisotropy{kGameSetting};
    int ambientOcclusion{kGameSetting};
    int shadowResolution{kGameSetting};
    int pointLightSpecular{kGameSetting};
    int postEffects{kGameSetting};
    int swapChainBuffers{};
    int mipBias{};
    int sharpening{};
    int bokeh{}; // 0 off, 1 subtle, 2 cinematic.
    int antiAliasing{};
    int fog{};
    int sunShafts{};
    int clouds{};
    int bounce{}; // Bounce light: 0 off, 1 Low, 2 High.
    int cloudShadows{};
    int skyAmbient{};
    int weatherGrade{};
    int softGlow{}; // 0 off, 1 Soft, 2 Softer.
    int water{};    // 0 Vanilla, 1 Enhanced, 2 Enhanced with screen-space reflections.
    int sky{};      // 0 Vanilla, 1 Enhanced, 2 Physical.
    int precipitation{}; // 0 Vanilla, 1 Enhanced.
    int distantGrass{};  // 0 off, then grass to 200, 400 and 800 m.
    int distantLights{}; // 0 off, 1 Dim, 2 Bright.
    int farTraffic{};    // 0 off, 1 on.
    int terrainDetail{}; // Road detail: 0 stock roads, 1 warped surface and hashed cracks.
    int terrainDistance{};  // 0 stock terrain mesh rings, 1 extended.
    int renderScale{100};
    bool nativeHud{true};
    int hdr{}; // 0 off, 1 HDR10, 2 scRGB.
    int hdrPaperWhite{}; // 0 follows the Windows SDR content brightness.
    int hdrContrast{115};
    int hdrSaturation{110};
    int hdrHighlights{100};
    int hdrPeak{};
    int cloudQuality{2}; // 1 Low, 2 Medium, 3 High.
    int msaa{kGameSetting}; // The game's MSAA sample count: 1 for off, 2, 4 or 8.
    int brightness{100}; // Percent of the 3D scene's linear light.
    int gamma{100};      // Gamma in hundredths; above 100 lifts mid tones.
};

/// <summary>Clamps a setting to a range, returning the fallback outside it.</summary>
constexpr int Within(int value, int low, int high, int fallback)
{
    return value >= low && value <= high ? value : fallback;
}

/// <summary>Anti-Aliasing menu choice: the post anti-aliasing mode times 100 plus the MSAA sample count.</summary>
/// <remarks>An MSAA count of 0 keeps the game's saved MSAA.</remarks>
constexpr int AntiAliasingChoice(int post, int msaa)
{
    return post * 100 + (msaa == kGameSetting ? 0 : msaa);
}

/// <summary>Maps the separate Post Anti-Aliasing and MSAA settings of 0.14.29 and earlier to an Anti-Aliasing choice.</summary>
constexpr int AntiAliasingFromLegacy(int post, int msaa)
{
    if (post <= 0 || post > 4)
        return AntiAliasingChoice(0, msaa == 1 || msaa == 8 ? msaa : msaa == 2 || msaa == 4 ? 4 : kGameSetting);
    if (post == 1)
        post = 2; // FXAA Low became FXAA.
    return AntiAliasingChoice(post, post == 4 || msaa == 1 ? 1 : 4);
}
static_assert(AntiAliasingFromLegacy(4, 1) == 401 && AntiAliasingFromLegacy(2, 4) == 204 && AntiAliasingFromLegacy(0, -1) == 0 &&
    AntiAliasingFromLegacy(1, 8) == 204 && AntiAliasingFromLegacy(0, 2) == 4 && AntiAliasingFromLegacy(3, -1) == 304 &&
    AntiAliasingFromLegacy(4, 8) == 401, "Old anti-aliasing settings map to the nearest Anti-Aliasing choice.");

/// <summary>Returns the options with every value inside the range the game accepts.</summary>
inline Options Sanitized(Options options)
{
    if (options.window < WindowMode::Game || options.window > WindowMode::Borderless)
        options.window = WindowMode::Game;
    options.frameLimit = Within(options.frameLimit, 0, 1000, 0);
    options.vsync = Within(options.vsync, kGameSetting, 1, kGameSetting);
    options.refreshRate = Within(options.refreshRate, 0, 500, 0);
    options.fieldOfView = Within(options.fieldOfView, 50, 200, 100);
    options.inputSmoothing = Within(options.inputSmoothing, 0, 300, 100);
    options.frameLatency = Within(options.frameLatency, 0, 3, 0);
    options.filmGrain = Within(options.filmGrain, kGameSetting, 1, kGameSetting);
    options.edgeFade = Within(options.edgeFade, kGameSetting, 1, kGameSetting);
    options.shadowDistance = Within(options.shadowDistance, 50, 400, 100);
    options.hbao = Within(options.hbao, kGameSetting, 1, kGameSetting);
    options.geometricDetail = Within(options.geometricDetail, kGameSetting, 3, kGameSetting);
    options.lodDistance = Within(options.lodDistance, 100, 300, 100);
    if (options.lodDistance > 100)
        options.geometricDetail = 3;
    options.adapter = Within(options.adapter, kGameSetting, 7, kGameSetting);
    options.anisotropy = Within(options.anisotropy, kGameSetting, 6, kGameSetting);
    options.ambientOcclusion = Within(options.ambientOcclusion, kGameSetting, 1, kGameSetting);
    // A saved Very High (2) reads as High.
    options.shadowResolution = options.shadowResolution == 2 ? 1 : Within(options.shadowResolution, kGameSetting, 1, kGameSetting);
    options.pointLightSpecular = Within(options.pointLightSpecular, kGameSetting, 1, kGameSetting);
    options.postEffects = Within(options.postEffects, kGameSetting, 1, kGameSetting);
    options.swapChainBuffers = Within(options.swapChainBuffers, 0, 3, 0);
    options.mipBias = Within(options.mipBias, 0, 200, 0);
    options.sharpening = Within(options.sharpening, 0, 100, 0);
    options.bokeh = Within(options.bokeh, 0, 2, 0);
    options.antiAliasing = Within(options.antiAliasing, 0, 4, 0);
    options.cloudQuality = Within(options.cloudQuality, 1, 3, 2);
    options.msaa = options.msaa == 1 || options.msaa == 2 || options.msaa == 4 || options.msaa == 8 ? options.msaa :
        kGameSetting;
    options.brightness = Within(options.brightness, 50, 200, 100);
    options.gamma = Within(options.gamma, 70, 130, 100);
    options.fog = Within(options.fog, 0, 3, 0);
    options.sunShafts = Within(options.sunShafts, 0, 3, 0);
    options.clouds = Within(options.clouds, 0, 3, 0);
    options.bounce = Within(options.bounce, 0, 2, 0);
    options.cloudShadows = Within(options.cloudShadows, 0, 1, 0);
    options.skyAmbient = Within(options.skyAmbient, 0, 1, 0);
    options.weatherGrade = Within(options.weatherGrade, 0, 1, 0);
    options.renderScale = Within(options.renderScale, 50, 200, 100);
    options.hdr = Within(options.hdr, 0, 2, 0);
    options.softGlow = Within(options.softGlow, 0, 2, 0);
    options.water = Within(options.water, 0, 2, 0);
    options.sky = Within(options.sky, 0, 2, 0);
    options.precipitation = Within(options.precipitation, 0, 1, 0);
    options.distantGrass = Within(options.distantGrass, 0, 3, 0);
    options.distantLights = Within(options.distantLights, 0, 2, 0);
    options.farTraffic = Within(options.farTraffic, 0, 1, 0);
    options.terrainDetail = Within(options.terrainDetail, 0, 1, 0);
    options.terrainDistance = Within(options.terrainDistance, 0, 1, 0);
    options.hdrPaperWhite = options.hdrPaperWhite == 0 ? 0 : Within(options.hdrPaperWhite, 80, 500, 0);
    options.hdrContrast = Within(options.hdrContrast, 50, 200, 115);
    options.hdrSaturation = Within(options.hdrSaturation, 0, 200, 110);
    options.hdrHighlights = Within(options.hdrHighlights, 0, 200, 100);
    options.hdrPeak = Within(options.hdrPeak, 0, 10000, 0);
    return options;
}

/// <summary>Returns true when a command line already passes the named JC2 option.</summary>
/// <remarks>JC2 splits options on '/' and reads a value after '=' or ':'. Names compare case-insensitively.</remarks>
inline bool HasOption(std::string_view commandLine, std::string_view name)
{
    for (size_t slash = commandLine.find('/'); slash != std::string_view::npos; slash = commandLine.find('/', slash + 1))
    {
        const auto token = commandLine.substr(slash + 1);
        if (token.size() < name.size())
            continue;
        bool same = true;
        for (size_t i = 0; i < name.size() && same; ++i)
            same = std::tolower(static_cast<unsigned char>(token[i])) == std::tolower(static_cast<unsigned char>(name[i]));
        const char next = token.size() > name.size() ? token[name.size()] : '\0';
        if (same && (next == '\0' || next == '=' || next == ':' || next == ' ' || next == '/' || next == '\t'))
            return true;
    }
    return false;
}

/// <summary>Builds the launch options to append, skipping any the command line already sets.</summary>
/// <param name="desktopWidth">Primary display width in pixels, used for a borderless window.</param>
/// <param name="skipped">Receives the names left to the existing command line, separated by spaces.</param>
inline std::string LaunchOptions(const Options& options, std::string_view commandLine, int desktopWidth, int desktopHeight,
                                 std::string* skipped = nullptr)
{
    std::string result;
    const auto add = [&](const char* name, const std::string& value) {
        if (HasOption(commandLine, name))
        {
            if (skipped)
                *skipped += std::string(skipped->empty() ? "" : " ") + name;
            return;
        }
        result += '/';
        result += name;
        if (!value.empty())
            result += '=' + value;
    };
    const auto number = [](int value) { return std::to_string(value); };
    const auto factor = [](int percent) {
        char text[16];
        std::snprintf(text, sizeof(text), "%.2f", percent / 100.0);
        return std::string(text);
    };

    switch (options.window)
    {
    case WindowMode::Fullscreen:
        add("fullscreen", {});
        break;
    case WindowMode::Windowed:
        add("windowed", {});
        break;
    case WindowMode::Borderless:
        add("windowed", {});
        add("borderless", {});
        if (desktopWidth > 0 && desktopHeight > 0)
        {
            add("widthW", number(desktopWidth));
            add("heightW", number(desktopHeight));
        }
        break;
    case WindowMode::Game:
        break;
    }
    if (options.frameLimit > 0)
        add("frameratecap", number(options.frameLimit));
    if (options.vsync != kGameSetting)
        add("vsync", number(options.vsync));
    if (options.refreshRate > 0)
        add("refreshrate", number(options.refreshRate));
    if (options.fieldOfView != 100)
        add("fovfactor", factor(options.fieldOfView));
    if (options.frameLatency > 0)
        add("dxframelatency", number(options.frameLatency));
    if (options.filmGrain != kGameSetting)
        add("filmgrain", number(options.filmGrain));
    if (options.edgeFade != kGameSetting)
        add("edgefade", number(options.edgeFade));
    if (options.shadowDistance != 100)
        add("shadowcull", factor(options.shadowDistance));
    if (options.hbao != kGameSetting)
        add("hbao", number(options.hbao));
    if (options.geometricDetail != kGameSetting)
        add("lodfactor", number(options.geometricDetail));
    if (options.adapter != kGameSetting)
        add("dxadapter", number(options.adapter));
    if (options.anisotropy != kGameSetting)
        add("aniso", number(options.anisotropy));
    if (options.ambientOcclusion != kGameSetting)
        add("ssao", number(options.ambientOcclusion));
    if (options.msaa != kGameSetting)
        add("msaa", number(options.msaa));
    if (options.shadowResolution != kGameSetting)
        add("shadowres", number((std::min)(options.shadowResolution, 1)));
    if (options.pointLightSpecular != kGameSetting)
        add("plspec", number(options.pointLightSpecular));
    if (options.postEffects != kGameSetting)
        add("posteffects", number(options.postEffects));
    if (options.swapChainBuffers > 0)
        add("dxbuffers", number(options.swapChainBuffers));
    if (options.inputSmoothing != 100)
        add("inputsmoothing", factor(options.inputSmoothing));
    return result;
}
}
