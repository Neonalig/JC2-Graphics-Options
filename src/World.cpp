#include "World.h"
#include <cmath>
#include <cstring>

namespace graphics
{
namespace
{
// RVA of the camera manager pointer. Its current camera getter (0x942830) returns the override camera at +0xC when
// set, else the active camera at +0x10.
constexpr DWORD kCameraWorld = 0xD919F4;
constexpr DWORD kCameraOverride = 0xC;
constexpr DWORD kCamera = 0x10;
constexpr DWORD kCameraTransform = 0x24;   // Camera world matrix, 16 floats.
constexpr DWORD kCameraProjection = 0x2A4;  // Row-vector projection, built by 0x4D0870.
constexpr DWORD kCameraFieldOfView = 0x618; // Vertical field of view in radians, set by 0x92C620.
// The scene's depth range, from the linear depth pass constants: 1 / (raw * 1.99998 + 0.00002) runs from 0.5 m at the
// near plane to 50 km at the far plane.
constexpr float kNearPlane = 0.5f, kFarPlane = 50000.0f;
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

ViewStatus ReadGuarded(const BYTE* image, float aspect, View& view)
{
    __try
    {
        const auto* cameras = At<const BYTE*>(image, kCameraWorld);
        if (!cameras)
            return ViewStatus::NoCameraManager;
        const auto* camera = At<const BYTE*>(cameras, kCameraOverride);
        if (!camera)
            camera = At<const BYTE*>(cameras, kCamera);
        if (!camera)
            return ViewStatus::NoCamera;
        float transform[16];
        std::memcpy(transform, camera + kCameraTransform, sizeof(transform));
        for (int i = 0; i < 3; ++i)
        {
            view.right[i] = transform[i];
            view.up[i] = transform[4 + i];
            view.back[i] = transform[8 + i];
            view.origin[i] = transform[12 + i];
        }
        if (!Finite(transform, 16))
            return ViewStatus::BadTransform;
        view.fieldOfView = At<float>(camera, kCameraFieldOfView);
        if (!std::isfinite(view.fieldOfView) || view.fieldOfView < 0.05f || view.fieldOfView > 3.0f)
            return ViewStatus::BadFieldOfView;
        const float yScale = 1.0f / std::tan(0.5f * view.fieldOfView);
        view.projection[0] = yScale / aspect;
        view.projection[5] = yScale;
        view.projection[10] = kFarPlane / (kNearPlane - kFarPlane);
        view.projection[11] = -1.0f;
        view.projection[14] = kNearPlane * kFarPlane / (kNearPlane - kFarPlane);
        // The camera's own projection at +0x2A4 holds the TAA jitter in P[8] and P[9].
        view.jitter[0] = -At<float>(camera, kCameraProjection + 0x20);
        view.jitter[1] = -At<float>(camera, kCameraProjection + 0x24);

        const auto* world = At<const BYTE*>(image, kGameWorld);
        const auto* environment = world ? At<const BYTE*>(world, kEnvironment) : nullptr;
        if (!environment)
            return ViewStatus::Ready;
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
        return ViewStatus::Ready;
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return ViewStatus::Fault;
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

bool ReadPrecipitation(const BYTE* image, float& intensity, float& snowShare) noexcept
{
    intensity = snowShare = 0.0f;
    if (!image)
        return false;
    __try
    {
        const auto* world = At<const BYTE*>(image, kGameWorld);
        const auto* environment = world ? At<const BYTE*>(world, kEnvironment) : nullptr;
        const auto* weather = environment ? At<const BYTE*>(environment, kWeather) : nullptr;
        const auto* precipitation = weather ? At<const BYTE*>(weather, kPrecipitation) : nullptr;
        if (!precipitation)
            return false;
        const float values[2]{At<float>(precipitation, kPrecipitationIntensity), At<float>(precipitation, kPrecipitationMix)};
        if (!Finite(values, 2))
            return false;
        intensity = values[0] < 0.0f ? 0.0f : values[0] > 1.0f ? 1.0f : values[0];
        snowShare = values[1] < 0.0f ? 0.0f : values[1] > 1.0f ? 1.0f : values[1];
        return true;
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return false;
    }
}

ViewStatus ReadView(const BYTE* image, float aspect, View& view) noexcept
{
    view = {};
    return image && aspect > 0.0f ? ReadGuarded(image, aspect, view) : ViewStatus::Fault;
}
}
