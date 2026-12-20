#include "World.h"
#include <cmath>
#include <cstring>

namespace graphics
{
namespace
{
constexpr DWORD kCameraWorld = 0xD919F4;  // RVA of the camera manager pointer. Active camera at +0x10.
constexpr DWORD kCamera = 0x10;
constexpr DWORD kCameraTransform = 0x24;  // Camera world matrix, 16 floats.
constexpr DWORD kCameraProjection = 0xA4; // Camera projection matrix, 16 floats.
constexpr DWORD kGameWorld = 0xD91C48;    // RVA of the world pointer. Environment at +0x2C.
constexpr DWORD kEnvironment = 0x2C;
// The sky update (0xA58A00) stores the sun light's travel direction before turning night light downwards, then the
// clamped light colour. The atmosphere update copies the direction into the sky gradient.
constexpr DWORD kLightTravel = 0x260;
constexpr DWORD kLightColor = 0x26C;
constexpr DWORD kWeather = 0x4CC;         // Weather object, created by the WeatherSettings.bin loader.
// Precipitation object. 0xA40080 returns rain as intensity * (1 - mix) and snow as intensity * mix. The atmosphere
// update scales the intensity into the rain render block.
constexpr DWORD kPrecipitation = 0x204;
constexpr DWORD kPrecipitationIntensity = 0x48;
constexpr DWORD kPrecipitationMix = 0x50;
// CRenderEngine slot 9 (0x92CA30) creates depth_buffer_copy, an R32_FLOAT render texture the COPY_DEPTHBUFFER pass
// fills after water. The render texture wrapper keeps its shader resource view at +8.
constexpr DWORD kDepthCopy = 0x15C;
constexpr DWORD kRenderTextureView = 8;

bool Finite(const float* values, int count)
{
    for (int i = 0; i < count; ++i)
        if (!std::isfinite(values[i]))
            return false;
    return true;
}

template<class T>
T At(const BYTE* base, DWORD offset)
{
    T value;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

bool ReadGuarded(const BYTE* image, const BYTE* engine, View& view)
{
    __try
    {
        const auto* cameras = At<const BYTE*>(image, kCameraWorld);
        const auto* camera = cameras ? At<const BYTE*>(cameras, kCamera) : nullptr;
        const auto* depthCopy = engine ? At<const BYTE*>(engine, kDepthCopy) : nullptr;
        view.depth = depthCopy ? At<ID3D10ShaderResourceView*>(depthCopy, kRenderTextureView) : nullptr;
        if (!camera || !view.depth)
            return false;
        float transform[16];
        std::memcpy(transform, camera + kCameraTransform, sizeof(transform));
        std::memcpy(view.projection, camera + kCameraProjection, sizeof(view.projection));
        for (int i = 0; i < 3; ++i)
        {
            view.right[i] = transform[i];
            view.up[i] = transform[4 + i];
            view.back[i] = transform[8 + i];
            view.origin[i] = transform[12 + i];
        }
        if (!Finite(transform, 16) || !Finite(view.projection, 16) || view.projection[0] == 0.0f ||
            view.projection[5] == 0.0f || view.projection[11] == 0.0f)
            return false;

        const auto* world = At<const BYTE*>(image, kGameWorld);
        const auto* environment = world ? At<const BYTE*>(world, kEnvironment) : nullptr;
        if (!environment)
            return true;
        float travel[3], color[3];
        std::memcpy(travel, environment + kLightTravel, sizeof(travel));
        std::memcpy(color, environment + kLightColor, sizeof(color));
        const float length = std::sqrt(travel[0] * travel[0] + travel[1] * travel[1] + travel[2] * travel[2]);
        if (Finite(travel, 3) && Finite(color, 3) && length > 1e-3f)
        {
            for (int i = 0; i < 3; ++i)
            {
                view.sun[i] = -travel[i] / length;
                view.sunColor[i] = color[i];
            }
            view.hasSun = true;
        }
        const auto* weather = At<const BYTE*>(environment, kWeather);
        if (const auto* precipitation = weather ? At<const BYTE*>(weather, kPrecipitation) : nullptr)
        {
            view.precipitation = At<float>(precipitation, kPrecipitationIntensity);
            view.precipitationMix = At<float>(precipitation, kPrecipitationMix);
        }
        return true;
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return false;
    }
}
}

bool ReadSun(const BYTE* image, float (&sun)[3]) noexcept
{
    if (!image)
        return false;
    __try
    {
        const auto* world = At<const BYTE*>(image, kGameWorld);
        const auto* environment = world ? At<const BYTE*>(world, kEnvironment) : nullptr;
        if (!environment)
            return false;
        float travel[3];
        std::memcpy(travel, environment + kLightTravel, sizeof(travel));
        const float length = std::sqrt(travel[0] * travel[0] + travel[1] * travel[1] + travel[2] * travel[2]);
        if (!Finite(travel, 3) || length <= 1e-3f)
            return false;
        for (int i = 0; i < 3; ++i)
            sun[i] = -travel[i] / length;
        return true;
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return false;
    }
}

bool ReadView(const BYTE* image, const void* engine, View& view) noexcept
{
    view = {};
    return image && ReadGuarded(image, static_cast<const BYTE*>(engine), view);
}
}
