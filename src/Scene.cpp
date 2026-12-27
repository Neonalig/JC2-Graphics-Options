#include "Scene.h"
#include "GameSites.h"
#include "GpuTimer.h"
#include "JC2Display.h"
#include "JC2Loading.h"
#include "Shaders.h"
#include "ShaderCache.h"
#include "SmaaData.h"
#include "WaterMap.h"
#include "Lights.h"
#include "../include/LivingPanauFarTraffic.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <iterator>
#include <new>
#include <string>
#include <tuple>

namespace graphics
{
namespace scene
{
using Microsoft::WRL::ComPtr;

constexpr UINT kSkyWidth = 64, kSkyHeight = 32, kSkyLastMip = 6;
constexpr ULONGLONG kSkyLogInterval = 10000, kPrecipitationLogInterval = 30000;

/// <summary>Constants for one band of distant grass, laid out as the Grass constant buffer.</summary>
struct alignas(16) GrassConstants
{
    float grid[4], band[4], look[4], base[4];
};

// Distant grass: tufts 1 m apart out to the first band's 48 m edge, then a band per doubling of distance, a quarter as
// dense each time. Bands per setting: to 192, 384 and 768 m.
constexpr float kGrassSpacing = 1.0f, kGrassFirstBand = 48.0f, kGrassHeight = 0.7f;
constexpr float kGrassFadeIn[2] = {30.0f, 45.0f};
constexpr int kGrassBands[] = {0, 3, 4, 5};
constexpr ULONGLONG kGrassLogInterval = 30000;

/// <summary>Constants for the distant lights, laid out as the Lights constant buffer.</summary>
struct alignas(16) LightConstants
{
    float look[4];
};

// Distant lights fade in past the game's own light glow, from 100 to 250 m, and show from when the sun is 7 degrees above
// the horizon until it is 1 degree below. Strength per setting.
constexpr float kLightFadeIn[2] = {100.0f, 250.0f};
constexpr float kLightDusk[2] = {0.12f, -0.02f};
constexpr float kLightStrength[] = {0.0f, 0.6f, 1.0f};

/// <summary>Constants for the far traffic, laid out as the Traffic constant buffer.</summary>
struct alignas(16) TrafficConstants
{
    float look[4];
};

/// <summary>Constants for the TAA resolve, laid out as the Temporal constant buffer.</summary>
struct alignas(16) TemporalConstants
{
    float right[4], up[4], back[4], move[4], lens[4], jitter[4];
};

/// <summary>Constants for one precipitation draw, laid out as the Precipitation constant buffer.</summary>
struct alignas(16) PrecipitationConstants
{
    float box[4], drift[4], motion[4], look[4], tint[4], lift[4];
};

// FXAA after Timothy Lottes' FXAA 3.11 quality algorithm. CAS after AMD FidelityFX CAS (MIT): reads the 3x3
// neighbourhood and sharpens less where local contrast is already high, so edges do not ring.
// Fog integrates exponential height fog along the view ray. Its colour follows the horizon sky, averaged over the
// visible sky and blended over time, plus forward scattering towards the sun. Sun shafts radially blur the bright sky
// around the sun in two passes, a fine one and a coarse one, after Mitchell's "Volumetric Light Scattering as a
// Post-Process" (GPU Gems 3). Clouds ray march a layer of fractal value noise at half resolution, lit by the sun
// with Henyey-Greenstein scattering and one shadow sample, after Schneider's "The Real-Time Volumetric Cloudscapes of
// Horizon Zero Dawn" (SIGGRAPH 2015) in a much cheaper form.
#define SCENE_STRING(x) #x
#define SCENE_STRINGIFY(x) SCENE_STRING(x)
constexpr char kShaders[] = R"(
float4 VertexMain(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

cbuffer Atmosphere : register(b0)
{
    float4 cameraRight, cameraUp, cameraBack, cameraOrigin;
    float4 projection;
    float4 depthTerms;
    float4 sunDirection;
    float4 sunColor;
    float4 sunScreen;
    float4 fogTerms;
    float4 cloudTerms;
    float4 sizes;
    float4 passTerms;
    float4 tintTerms;
    float4 weatherTerms;
    float4 lookTerms;
};

Texture2D<float4> image : register(t0);
Texture2D<float> sceneDepth : register(t1);
Texture2D<float4> historySample : register(t2);
Texture2D<float4> skyAverage : register(t3);
Texture2D<float> shafts : register(t4);
Texture2D<float4> clouds : register(t5);
Texture2D<float4> bounceLight : register(t6);
Texture2D<float4> groundColor : register(t7);
SamplerState linearClamp : register(s0);

// Brightness and gamma. levels.x scales the gamma 2 image, the square root of the factor on linear light; levels.y is
// one over the gamma.
cbuffer Levels : register(b2)
{
    float4 levels;
};

float4 LevelsMain(float4 position : SV_Position) : SV_Target
{
    return float4(pow(saturate(image.Load(int3(position.xy, 0)).rgb * levels.x), levels.y), 1.0);
}

float4 SharpenMain(float4 position : SV_Position) : SV_Target
{
    uint width, height;
    image.GetDimensions(width, height);
    int2 last = int2(width, height) - 1;
    int2 p = int2(position.xy);
#define AT(x, y) image.Load(int3(clamp(p + int2(x, y), 0, last), 0)).rgb
    float3 a = AT(-1, -1), b = AT(0, -1), c = AT(1, -1);
    float3 d = AT(-1, 0), f = AT(1, 0);
    float3 g = AT(-1, 1), h = AT(0, 1), i = AT(1, 1);
    float4 center = image.Load(int3(p, 0));
    float3 e = center.rgb;
    float3 low = min(min(min(d, e), min(f, b)), h);
    low += min(low, min(min(a, c), min(g, i)));
    float3 high = max(max(max(d, e), max(f, b)), h);
    high += max(high, max(max(a, c), max(g, i)));
    float3 amount = sqrt(saturate(min(low, 2.0 - high) / max(high, 1e-5)));
    float3 weight = amount * (-1.0 / lerp(8.0, 5.0, STRENGTH));
    return float4(saturate(((b + d + f + h) * weight + e) / (1.0 + 4.0 * weight)), center.a);
}

float Luma(float3 color)
{
    return dot(color, float3(0.299, 0.587, 0.114));
}

float LumaAt(float2 uv)
{
    return Luma(image.SampleLevel(linearClamp, uv, 0).rgb);
}

#if FXAA_HIGH
#define FXAA_STEPS 12
static const float kSteps[FXAA_STEPS] = {1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0};
#define FXAA_THRESHOLD 0.125
#define FXAA_THRESHOLD_MIN 0.0625
#define FXAA_SUBPIXEL 0.75
#else
#define FXAA_STEPS 5
static const float kSteps[FXAA_STEPS] = {1.0, 1.5, 2.0, 4.0, 12.0};
#define FXAA_THRESHOLD 0.166
#define FXAA_THRESHOLD_MIN 0.0833
#define FXAA_SUBPIXEL 0.5
#endif

float4 FxaaMain(float4 position : SV_Position) : SV_Target
{
    uint width, height;
    image.GetDimensions(width, height);
    float2 texel = 1.0 / float2(width, height);
    float2 uv = position.xy * texel;
    float4 center = image.SampleLevel(linearClamp, uv, 0);
    float lumaM = Luma(center.rgb);
    float lumaN = Luma(image.SampleLevel(linearClamp, uv, 0, int2(0, -1)).rgb);
    float lumaS = Luma(image.SampleLevel(linearClamp, uv, 0, int2(0, 1)).rgb);
    float lumaW = Luma(image.SampleLevel(linearClamp, uv, 0, int2(-1, 0)).rgb);
    float lumaE = Luma(image.SampleLevel(linearClamp, uv, 0, int2(1, 0)).rgb);
    float highest = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
    float lowest = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
    float range = highest - lowest;
    if (range < max(FXAA_THRESHOLD_MIN, highest * FXAA_THRESHOLD))
        return center;

    float lumaNW = Luma(image.SampleLevel(linearClamp, uv, 0, int2(-1, -1)).rgb);
    float lumaNE = Luma(image.SampleLevel(linearClamp, uv, 0, int2(1, -1)).rgb);
    float lumaSW = Luma(image.SampleLevel(linearClamp, uv, 0, int2(-1, 1)).rgb);
    float lumaSE = Luma(image.SampleLevel(linearClamp, uv, 0, int2(1, 1)).rgb);

    float average = (2.0 * (lumaN + lumaS + lumaW + lumaE) + lumaNW + lumaNE + lumaSW + lumaSE) / 12.0;
    float subpixel = smoothstep(0.0, 1.0, saturate(abs(average - lumaM) / range));
    subpixel = subpixel * subpixel * FXAA_SUBPIXEL;

    float horizontal = abs(lumaNW + lumaNE - 2.0 * lumaN) + 2.0 * abs(lumaW + lumaE - 2.0 * lumaM) +
                       abs(lumaSW + lumaSE - 2.0 * lumaS);
    float vertical = abs(lumaNW + lumaSW - 2.0 * lumaW) + 2.0 * abs(lumaN + lumaS - 2.0 * lumaM) +
                     abs(lumaNE + lumaSE - 2.0 * lumaE);
    bool isHorizontal = horizontal >= vertical;

    float luma1 = isHorizontal ? lumaN : lumaW;
    float luma2 = isHorizontal ? lumaS : lumaE;
    float gradient1 = abs(luma1 - lumaM);
    float gradient2 = abs(luma2 - lumaM);
    float stepLength = isHorizontal ? texel.y : texel.x;
    float lumaLocal, gradient;
    if (gradient1 >= gradient2)
    {
        stepLength = -stepLength;
        lumaLocal = 0.5 * (luma1 + lumaM);
        gradient = 0.25 * gradient1;
    }
    else
    {
        lumaLocal = 0.5 * (luma2 + lumaM);
        gradient = 0.25 * gradient2;
    }

    float2 edge = uv;
    if (isHorizontal)
        edge.y += 0.5 * stepLength;
    else
        edge.x += 0.5 * stepLength;
    float2 along = isHorizontal ? float2(texel.x, 0) : float2(0, texel.y);
    float2 uv1 = edge - along, uv2 = edge + along;
    float end1 = LumaAt(uv1) - lumaLocal, end2 = LumaAt(uv2) - lumaLocal;
    bool done1 = abs(end1) >= gradient, done2 = abs(end2) >= gradient;
    [loop]
    for (int i = 1; i < FXAA_STEPS && !(done1 && done2); ++i)
    {
        if (!done1)
        {
            uv1 -= along * kSteps[i];
            end1 = LumaAt(uv1) - lumaLocal;
            done1 = abs(end1) >= gradient;
        }
        if (!done2)
        {
            uv2 += along * kSteps[i];
            end2 = LumaAt(uv2) - lumaLocal;
            done2 = abs(end2) >= gradient;
        }
    }

    float distance1 = isHorizontal ? uv.x - uv1.x : uv.y - uv1.y;
    float distance2 = isHorizontal ? uv2.x - uv.x : uv2.y - uv.y;
    bool nearer1 = distance1 < distance2;
    float offset = 0.5 - min(distance1, distance2) / (distance1 + distance2);
    bool centerDarker = lumaM < lumaLocal;
    bool matches = ((nearer1 ? end1 : end2) < 0.0) != centerDarker;
    offset = max(matches ? offset : 0.0, subpixel);

    float2 result = uv;
    if (isHorizontal)
        result.y += offset * stepLength;
    else
        result.x += offset * stepLength;
    return float4(image.SampleLevel(linearClamp, result, 0).rgb, center.a);
}

float DepthAt(float2 uv)
{
    int2 last = int2(sizes.zw) - 1;
    return sceneDepth.Load(int3(clamp(int2(uv * sizes.zw), 0, last), 0));
}

bool IsSky(float depth)
{
    return depth >= cameraOrigin.w;
}

cbuffer Lens : register(b5)
{
    float2 pixelSize;
    float focusBlend;
    float aperture;
};

// Inverse metres keep the focus pull smooth all the way to infinity.
float Dioptres(float2 uv)
{
    uint width, height;
    sceneDepth.GetDimensions(width, height);
    int2 size = int2(width, height);
    float depth = sceneDepth.Load(int3(clamp(int2(uv * size), 0, size - 1), 0));
    return depth > 0.0 ? rcp(max(depth, 1.5)) : 0.0;
}

float FocusMain(float4 position : SV_Position) : SV_Target
{
    // Reject one foreground obstruction and one gap through the subject.
    float2 stepUV = pixelSize * (0.012 / pixelSize.y);
    float a = Dioptres(0.5);
    float b = Dioptres(0.5 + float2(stepUV.x, 0.0));
    float c = Dioptres(0.5 - float2(stepUV.x, 0.0));
    float d = Dioptres(0.5 + float2(0.0, stepUV.y));
    float e = Dioptres(0.5 - float2(0.0, stepUV.y));
    float low = min(a, min(min(b, c), min(d, e)));
    float high = max(a, max(max(b, c), max(d, e)));
    float focus = (a + b + c + d + e - low - high) / 3.0;
    return lerp(historySample.Load(int3(0, 0, 0)).r, focus, focusBlend);
}

float4 BokehMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy * pixelSize;
    float4 center = image.Load(int3(position.xy, 0));
    float focus = historySample.Load(int3(0, 0, 0)).r;
    float here = Dioptres(uv);
    // Rico stands between the camera and the crosshair. Only defocus the background.
    float delta = focus - here;
    float radius = aperture * saturate((delta - 0.015) * 5.0);
    [branch] if (radius < 0.5)
        return center;

    float3 sum = center.rgb * center.rgb;
    float weight = 1.0;
    // Vogel disc in linear light. Reject taps across a silhouette on the way to the focal plane.
    [unroll] for (int i = 0; i < BOKEH_TAPS; ++i)
    {
        float angle = i * 2.39996323;
        float2 offset = float2(cos(angle), sin(angle)) * sqrt((i + 0.5) / BOKEH_TAPS);
        float2 sampleUV = uv + offset * pixelSize * radius;
        float sampleDepth = Dioptres(sampleUV);
        float coverage = saturate((focus - sampleDepth) / delta * 2.0);
        float3 color = image.SampleLevel(linearClamp, sampleUV, 0).rgb;
        float highlight = smoothstep(0.72, 1.0, max(color.r, max(color.g, color.b)));
        float w = coverage * (1.0 + 3.0 * highlight);
        sum += color * color * w;
        weight += w;
    }
    return float4(lerp(center.rgb, sqrt(sum / weight), smoothstep(0.5, 1.5, radius)), center.a);
}

float2 Ndc(float2 uv)
{
    return float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
}

float3 ViewRay(float2 uv)
{
    float2 ndc = Ndc(uv);
    float z = 1.0 / depthTerms.y;
    float x = (ndc.x - z * projection.z) / projection.x;
    float y = (ndc.y - z * projection.w) / projection.y;
    return normalize(x * cameraRight.xyz + y * cameraUp.xyz + z * cameraBack.xyz);
}

// The depth target holds clip w, the distance along the camera axis.
float3 ViewOffset(float2 uv, float distance)
{
    float2 ndc = Ndc(uv);
    float z = (distance - depthTerms.w) / depthTerms.y;
    float x = (ndc.x * distance - z * projection.z) / projection.x;
    float y = (ndc.y * distance - z * projection.w) / projection.y;
    return x * cameraRight.xyz + y * cameraUp.xyz + z * cameraBack.xyz;
}

float4 SkyMain(float4 position : SV_Position) : SV_Target
{
    float4 sum = 0;
    int2 last = int2(sizes.xy) - 1;
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        [unroll]
        for (int i = 0; i < 4; ++i)
        {
            float2 uv = (floor(position.xy) + (float2(i, j) + 0.5) / 4.0) / passTerms.zw;
            // A ridge can hide the entire horizon. Sample higher under overcast skies.
            float elevation = ViewRay(uv).y;
            float band = saturate(1.0 - abs(elevation) * (elevation > 0.0 ?
                lerp(20.0, 3.0, smoothstep(0.6, 0.8, weatherTerms.w)) : 20.0));
            float weight = IsSky(DepthAt(uv)) ? band : 0.0;
            float3 color = image.Load(int3(clamp(int2(uv * sizes.xy), 0, last), 0)).rgb;
            sum += float4(color * weight, weight);
        }
    }
    return sum / 16.0;
}

float4 HistoryMain(float4 position : SV_Position) : SV_Target
{
    float4 previous = historySample.Load(int3(0, 0, 0));
    float4 average = skyAverage.Load(int3(0, 0, SKY_LAST_MIP));
    if (average.a < 1e-5)
        return previous;
    float3 color = average.rgb / average.a;
    // A sudden brightening, such as the game's lightning flashing the sky, comes through at once and eases back.
    float rate = Luma(color) > Luma(previous.rgb) * 1.25 + 0.01 ? 1.0 : passTerms.y;
    return float4(previous.a > 0.0 ? lerp(previous.rgb, color, rate) : color, 1.0);
}

// Distance along a view ray to the sea surface, or a large value when the ray does not reach it. The scene depth is
// written before the water, so water pixels hold the sea bed or the far plane.
float SeaDistance(float3 ray)
{
    float above = cameraOrigin.y - fogTerms.z;
    return above > 0.0 && ray.y < -1e-5 ? above / -ray.y : 1e9;
}

// The sky's horizon colour, averaged over the last frames.
float3 HorizonSky()
{
    float4 history = historySample.Load(int3(0, 0, 0));
    return history.a > 0.0 ? history.rgb : float3(0.55, 0.68, 0.86);
}

// How clear the air is, 0 to 1: 1 in dry weather under at most scattered cloud, 0 in rain, snow, dust or overcast.
float ClearAir()
{
    return saturate(1.0 - weatherTerms.x * 2.0 - weatherTerms.y - weatherTerms.z) * saturate((0.9 - weatherTerms.w) * 2.5);
}

// Another mod's fog colour in the sky's light: it may be no brighter than the horizon, so a grey fog stays dark at night.
float3 LitTint(float3 sky)
{
    float lit = dot(sky, float3(0.2126, 0.7152, 0.0722)) * 1.2;
    float own = dot(tintTerms.rgb, float3(0.2126, 0.7152, 0.0722));
    return tintTerms.rgb * min(1.0, lit / max(own, 1e-4));
}

// The haze colour: the sky's horizon colour, coloured by another mod's fog colour. Clear air scatters blue light, so
// on a clear day the haze takes a bluer shade of the horizon at the same brightness.
float3 HazeColor()
{
    float3 sky = HorizonSky();
    float3 blue = sky * float3(0.8, 0.98, 1.3);
    blue *= Luma(sky) / max(Luma(blue), 1e-5);
    sky = lerp(sky, blue, ClearAir() * 0.7);
    return lerp(sky, LitTint(sky), tintTerms.w);
}

float4 FogMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float depth = DepthAt(uv);
    float3 ray = ViewRay(uv);
    // The sky takes the haze of a path out to the sky distance, so it meets far land and sea in the same colour.
    float distance = IsSky(depth) ? cameraOrigin.w : length(ViewOffset(uv, depth));
    distance = min(distance, SeaDistance(ray));
    float rate = fogTerms.y;
    float cameraHeight = max(cameraOrigin.y - fogTerms.z, 0.0);
    float pointHeight = max(cameraOrigin.y + ray.y * distance - fogTerms.z, 0.0);
    float atCamera = exp(-cameraHeight * rate);
    float climb = (pointHeight - cameraHeight) * rate;
    float mean = abs(climb) > 1e-4 ? (atCamera - exp(-pointHeight * rate)) / climb : atCamera;
    float amount = min(1.0 - exp(-fogTerms.x * distance * mean), 0.97);
    float3 haze = HazeColor();
    float glow = pow(saturate(dot(ray, sunDirection.xyz)), 8.0) * fogTerms.w * sunDirection.w;
    float3 color = saturate(haze + sunColor.rgb * glow);
    // Land and sea near the far plane at the horizon line take the haze colour, so they meet the sky without a band.
    // Nearer, only the fog density hazes them. Above the horizon the band narrows to keep the sky's own gradient, such
    // as a sunset's.
    float horizon = smoothstep(cameraOrigin.w * 0.6, cameraOrigin.w, distance) *
        saturate(1.0 - abs(ray.y) * (IsSky(depth) && ray.y >= 0.0 ? 40.0 : 12.0));
    float total = 1.0 - (1.0 - amount) * (1.0 - horizon);
    float3 scatter = color * amount + haze * horizon * (1.0 - amount);
    // JC2 has already tinted distant terrain blue. Under cloud cover, bring that tint towards the
    // haze at the terrain's own brightness so the mountain retains its detail.
    if (!IsSky(depth) && distance < SeaDistance(ray) && weatherTerms.w > 0.6)
    {
        float3 land = image.Load(int3(position.xy, 0)).rgb;
        float light = Luma(land);
        float3 tint = haze / max(Luma(haze), 1e-3);
        float blue = (land.b - land.r) / max(light, 0.05) - (tint.b - tint.r);
        float overcast = smoothstep(0.6, 0.8, weatherTerms.w) * sunDirection.w;
        overcast *= 1.0 - smoothstep(cloudTerms.x - 300.0, cloudTerms.x,
            max(cameraOrigin.y, pointHeight + fogTerms.z));
        float weight = (1.0 - total) * overcast * smoothstep(0.0, 0.6, blue) *
            smoothstep(150.0, 1200.0, distance) * smoothstep(0.0, 0.1, amount);
        scatter += tint * light * weight;
        total += weight;
    }
    return float4(scatter / max(total, 1e-4), total);
}

float ShaftMaskMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / passTerms.zw;
    if (!IsSky(DepthAt(uv)))
        return 0.0;
    float bright = smoothstep(0.75, 1.0, Luma(image.SampleLevel(linearClamp, uv, 0).rgb));
    float falloff = saturate(1.0 - length((uv - sunScreen.xy) * float2(sunScreen.w, 1.0)) / 0.5);
    return bright * falloff * falloff;
}

float ShaftBlurMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / passTerms.zw;
    float2 delta = (sunScreen.xy - uv) * passTerms.x / 32.0;
    float noise = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));
    float2 p = uv + delta * noise;
    float sum = 0.0, total = 0.0, weight = 1.0;
    [unroll]
    for (int i = 0; i < 32; ++i)
    {
        sum += shafts.SampleLevel(linearClamp, p, 0) * weight;
        total += weight;
        weight *= passTerms.y;
        p += delta;
    }
    return sum / total;
}

float Hash(float3 p)
{
    p = frac(p * 0.3183099 + 0.1) * 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float Noise(float3 x)
{
    float3 i = floor(x);
    float3 f = frac(x);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(lerp(Hash(i), Hash(i + float3(1, 0, 0)), f.x),
                     lerp(Hash(i + float3(0, 1, 0)), Hash(i + float3(1, 1, 0)), f.x), f.y),
                lerp(lerp(Hash(i + float3(0, 0, 1)), Hash(i + float3(1, 0, 1)), f.x),
                     lerp(Hash(i + float3(0, 1, 1)), Hash(i + float3(1, 1, 1)), f.x), f.y), f.z);
}

float Fbm(float3 p, int octaves)
{
    float value = 0.0, amplitude = 0.5, total = 0.0;
    [loop]
    for (int i = 0; i < octaves; ++i)
    {
        value += Noise(p) * amplitude;
        total += amplitude;
        p = p * 2.03 + float3(17.1, 3.7, 9.2);
        amplitude *= 0.5;
    }
    return value / total;
}

// Cloud density at a world point. A warped low-frequency shape sets where clouds are; with detail, finer noise erodes
// their edges into billows and wisps. Bases are flat and tops round off.
float CloudDensity(float3 world, bool detail)
{
    float height = saturate((world.y - cloudTerms.x) / (cloudTerms.y - cloudTerms.x));
    float3 moved = world + float3(cloudTerms.w, 0.0, cloudTerms.w * 0.4);
    float3 p = moved / float3(3000.0, 1500.0, 3000.0);
    p.xz += (float2(Noise(p * 0.35 + 5.3), Noise(p * 0.35 + 11.7)) - 0.5) * 0.8;
    float shape = Fbm(p, 3);
    float profile = saturate(height * 6.0) * saturate((1.0 - height) * 1.6) * lerp(1.0, 0.8, height);
    float density = saturate((shape * profile - (0.78 - 0.62 * cloudTerms.z)) * 3.0);
    if (detail && density > 0.0)
    {
        float fine = Fbm(moved / 420.0 + float3(0.0, cloudTerms.w / 300.0, 0.0), 2);
        // Wispy at the base, billowing at the top.
        fine = lerp(1.0 - fine, fine, saturate(height * 3.0));
        density = saturate((density - fine * 0.35 * (1.0 - density)) * 1.4);
    }
    return density;
}

float Phase(float cosine, float g)
{
    float g2 = g * g;
    return (1.0 - g2) / (12.566371 * pow(abs(1.0 + g2 - 2.0 * g * cosine), 1.5));
}

float4 CloudMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / passTerms.zw;
    float3 ray = ViewRay(uv);
    float depth = DepthAt(uv);
    float limit = min(IsSky(depth) ? 80000.0 : length(ViewOffset(uv, depth)), SeaDistance(ray));
    float slope = abs(ray.y) < 1e-4 ? 1e-4 : ray.y;
    float toBase = (cloudTerms.x - cameraOrigin.y) / slope, toTop = (cloudTerms.y - cameraOrigin.y) / slope;
    float start = max(min(toBase, toTop), 0.0);
    float end = min(min(max(toBase, toTop), limit), start + 24000.0);
    if (end <= start)
        return float4(0.0, 0.0, 0.0, 1.0);
    // Clouds take another mod's fog colour only lightly; the sky and haze carry it.
    float3 sky = HorizonSky();
    sky = lerp(sky, LitTint(sky), tintTerms.w * 0.15);
    // Daylight from above is a little whiter than the horizon, at the sky's own brightness; night skylight keeps its blue.
    float3 ambient = lerp(sky, max(sky.r, max(sky.g, sky.b)) * 1.33, 0.2 * sunDirection.w);
    float cosine = dot(ray, sunDirection.xyz);
    // Forward scattering gives the silver lining towards the sun, back scattering the lit side away from it.
    float phase = min(lerp(Phase(cosine, 0.6), Phase(cosine, -0.25), 0.4) * 12.566371, 3.0);
    float3 sunLight = sunColor.rgb * sunDirection.w * 0.9;
    // After sunset the game's light colour is the moon's, opposite the sun, here mostly in the sky's hue.
    float3 moonLight = lerp(sunColor.rgb, sky / max(max(sky.r, max(sky.g, sky.b)), 1e-4) *
        max(sunColor.r, max(sunColor.g, sunColor.b)), 0.75) * (1.0 - sunDirection.w) * saturate(-sunDirection.y * 4.0) * 0.12;
    float moonPhase = min(Phase(-cosine, 0.6) * 12.566371, 3.0);
    float step = (end - start) / CLOUD_STEPS;
    // Interleaved gradient noise spreads the start over the step; the composite's filter averages it out.
    float t = start + step * frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));
    float3 color = 0.0;
    float transmittance = 1.0;
    [loop]
    for (int i = 0; i < CLOUD_STEPS && transmittance > 0.02; ++i)
    {
        float3 world = cameraOrigin.xyz + ray * t;
        float density = CloudDensity(world, true);
        if (density > 0.005)
        {
            float shadow = CloudDensity(world + sunDirection.xyz * 400.0, false) * 1.6;
            float height = saturate((world.y - cloudTerms.x) / (cloudTerms.y - cloudTerms.x));
            // Beer's law with the powder term: thick cores darken on the side facing the sun.
            float beer = exp(-shadow * 2.2);
            float powder = 1.0 - exp(-density * 6.0);
            float3 lit = sunLight * beer * lerp(1.0, powder, 0.5 * saturate(1.0 - cosine)) * (0.45 + 0.55 * phase) +
                ambient * lerp(0.4, 1.0, height) + moonLight * lerp(0.5, 1.0, height) * (0.45 + 0.55 * moonPhase);
            float opacity = 1.0 - exp(-density * 0.01 * step);
            color += transmittance * opacity * lit;
            transmittance *= 1.0 - opacity;
        }
        t += step;
    }
    float haze = saturate(start / 12000.0);
    color = lerp(color, sky * (1.0 - transmittance), haze * haze);
    return float4(color, transmittance);
}

// Upsamples the reduced clouds with weights that drop across depth edges, so clouds behind a silhouette stay off it
// and the sky beside it keeps its clouds. The 3x3 footprint also averages out the march noise.
float4 CloudCompositeMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float depth = DepthAt(uv);
    bool sky = IsSky(depth);
    float2 low = uv * passTerms.zw - 0.5;
    int2 centre = int2(floor(low + 0.5));
    int2 last = int2(passTerms.zw) - 1;
    float4 sum = 0.0, nearest = float4(0.0, 0.0, 0.0, 1.0);
    float total = 0.0, closest = 1e30;
    [unroll]
    for (int j = -1; j <= 1; ++j)
    {
        [unroll]
        for (int i = -1; i <= 1; ++i)
        {
            int2 texel = clamp(centre + int2(i, j), 0, last);
            float texelDepth = DepthAt((texel + 0.5) / passTerms.zw);
            float gap = IsSky(texelDepth) != sky ? 1e3 : sky ? 0.0 : abs(texelDepth - depth) / max(depth, 1.0);
            float2 offset = texel - low;
            float weight = exp(-dot(offset, offset) * 0.9 - gap * 40.0);
            float4 value = clouds.Load(int3(texel, 0));
            sum += value * weight;
            total += weight;
            if (gap < closest)
            {
                closest = gap;
                nearest = value;
            }
        }
    }
    return total > 1e-4 ? sum / total : nearest;
}

// Bounce light. The gather pass writes a quarter-size copy of the lit scene with the sky left out, so its mips average
// the light around each point; weight in alpha.
float4 BounceGatherMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / passTerms.zw;
    float ground = IsSky(DepthAt(uv)) ? 0.0 : 1.0;
    return float4(image.SampleLevel(linearClamp, uv, 0).rgb * ground, ground);
}

// Lights each surface with the average colour of the surfaces within about 6 m, tinted by its own colour, fading out
// by 300 m. passTerms.x holds the last mip and y the strength.
float4 BounceMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float depth = DepthAt(uv);
    if (IsSky(depth))
        discard;
    float distance = length(ViewOffset(uv, depth));
    float radius = 6.0 * projection.y * passTerms.w * 0.5 / max(distance, 1.0);
    float level = clamp(log2(max(radius, 1.0)), 0.0, passTerms.x);
    float4 around = bounceLight.SampleLevel(linearClamp, uv, level);
    float3 light = around.rgb / max(around.a, 1e-3);
    float3 albedo = image.Load(int3(position.xy, 0)).rgb;
    float fade = 1.0 - smoothstep(80.0, 300.0, distance);
    return float4(albedo * light * passTerms.y * fade, 0.0);
}

float4 ShaftCompositeMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float reach = saturate(1.0 - length((uv - sunScreen.xy) * float2(sunScreen.w, 1.0)) / 1.2);
    float light = shafts.SampleLevel(linearClamp, uv, 0) * reach * reach;
    return float4(light * sunColor.rgb * sunColor.w * sunScreen.z * sunDirection.w, 0.0);
}
// The colour of the sky lighting shaded ground, from the sky's horizon colour at unit brightness.
float3 SkyTint()
{
    float4 history = historySample.Load(int3(0, 0, 0));
    float3 sky = history.a > 0.0 ? history.rgb : float3(0.62, 0.68, 0.75);
    return clamp(sky / max(Luma(sky), 1e-3), 0.6, 1.6);
}

// Share of the sun the volumetric clouds hold back from a world point, from the cloud shapes the sun ray crosses.
float CloudShadow(float3 world)
{
    if (cloudTerms.z <= 0.0 || sunDirection.y <= 0.02)
        return 0.0;
    float density = 0.0;
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        float height = lerp(cloudTerms.x, cloudTerms.y, 0.12 + 0.25 * i);
        float t = (height - world.y) / sunDirection.y;
        density += t > 0.0 ? CloudDensity(world + sunDirection.xyz * t, false) : 0.0;
    }
    // Optical depth as the cloud pass counts it: 0.01 per metre at full density, through the layer along the sun.
    return 1.0 - exp(-density / 3.0 * 0.01 * (cloudTerms.y - cloudTerms.x) / max(sunDirection.y, 0.2));
}

// Light on the ground, drawn as a factor over the scene. Under a cloud only the sky lights the ground: the sun's share
// goes and the rest takes the sky's colour. With sky ambient, dark tones, lit mostly by the sky, take its colour too.
// Shadows fade as the sky closes over, where the game's own light already dims. The image is gamma 2, so the factor
// drawn is the square root of the light's.
float4 ShadeMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float depth = DepthAt(uv);
    if (IsSky(depth))
        discard;
    float3 ray = ViewRay(uv);
    float distance = min(length(ViewOffset(uv, depth)), SeaDistance(ray));
    float3 world = cameraOrigin.xyz + ray * distance;
    float3 tint = SkyTint();
    float3 factor = 1.0;
    if (lookTerms.y > 0.0)
    {
        float shade = 1.0 - smoothstep(0.03, 0.35, Luma(image.Load(int3(position.xy, 0)).rgb));
        factor = lerp(1.0, tint, shade * 0.5);
    }
    if (lookTerms.x > 0.0)
    {
        float shadow = (distance < 20000.0 ? CloudShadow(world) : 0.0) * sunDirection.w * (1.0 - smoothstep(6000.0, 20000.0, distance)) *
            (1.0 - 0.7 * smoothstep(0.6, 0.95, cloudTerms.z));
        factor *= lerp(1.0, 0.5 * lerp(1.0, tint, 0.6), shadow);
    }
    return float4(sqrt(factor), 1.0);
}

// Average colour of the ground in view, weighted towards the middle of the screen, like SkyMain.
float4 GroundMain(float4 position : SV_Position) : SV_Target
{
    float4 sum = 0;
    int2 last = int2(sizes.xy) - 1;
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        [unroll]
        for (int i = 0; i < 4; ++i)
        {
            float2 uv = (floor(position.xy) + (float2(i, j) + 0.5) / 4.0) / passTerms.zw;
            float2 centre = uv - 0.5;
            float weight = IsSky(DepthAt(uv)) ? 0.0 : saturate(1.0 - dot(centre, centre) * 2.0);
            float3 color = image.Load(int3(clamp(int2(uv * sizes.xy), 0, last), 0)).rgb;
            sum += float4(color * weight, weight);
        }
    }
    return sum / 16.0;
}

// Colour grade from the weather and the ground in view. Storms turn teal with less contrast and colour, dust
// storms pale and dusty rather than orange, and bright sand under a clear sun high-key and warm.
float4 GradeMain(float4 position : SV_Position) : SV_Target
{
    float3 color = image.Load(int3(position.xy, 0)).rgb;
    float rain = weatherTerms.x, dust = weatherTerms.z;
    float storm = saturate(max(rain * 1.2, (weatherTerms.w - 0.6) * 1.5));
    float4 ground = groundColor.Load(int3(0, 0, 0));
    float3 average = ground.a > 0.0 ? ground.rgb : 0.3;
    float groundLuma = Luma(average);
    float warm = (average.r - average.b) / max(groundLuma, 1e-3);
    float desert = smoothstep(0.2, 0.5, warm) * smoothstep(0.2, 0.4, groundLuma) * (1.0 - storm) * (1.0 - dust) *
        sunDirection.w;
    float luma = Luma(color);
    float3 graded = lerp(color, luma, 0.3 * storm);
    graded = lerp(graded, 0.4 + (graded - 0.4) * 0.85, storm);
    graded *= lerp(1.0, float3(0.9, 1.02, 1.06), storm);
    graded = lerp(graded, Luma(graded) * float3(1.03, 1.0, 0.94), 0.5 * dust);
    graded = lerp(graded, graded * 0.9 + 0.05, dust);
    graded = lerp(graded, lerp(Luma(graded), graded, 1.08) * float3(1.1, 1.05, 0.96), desert);
    return float4(max(graded, 0.0), 1.0);
}

// Precipitation. Particles live on a lattice that drifts with the weather and wraps around a box centred on the camera,
// so they keep their world positions as the camera moves. Each draws as a capsule along its motion over the shutter
// time, at least a pixel wide with its opacity scaled by the share of the pixel it covers.
cbuffer Precipitation : register(b1)
{
    float4 particleBox;    // half width and height in metres, particle count, kind
    float4 particleDrift;  // lattice offset in metres, clock in seconds modulo 256
    float4 particleMotion; // velocity relative to the camera in m/s, shutter in seconds
    float4 particleLook;   // size in metres, opacity, splash life in seconds, pixels per metre at 1 m
    float4 particleTint;   // albedo, turbulence in metres
    float4 particleLift;   // box centre above the camera as a share of its height, sheet fall offsets
};

static const float kTau = 6.2831853;
static const float kRain = 0.0, kSnow = 1.0, kSplash = 4.0;

uint3 Pcg3(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

float3 Random3(uint a, uint b)
{
    return float3(Pcg3(uint3(a, b, a ^ 0x9E3779B9u)) >> 8u) * (1.0 / 16777216.0);
}

float4 ToClip(float3 world)
{
    float3 d = world - cameraOrigin.xyz;
    float3 v = float3(dot(d, cameraRight.xyz), dot(d, cameraUp.xyz), dot(d, cameraBack.xyz));
    return float4(v.x * projection.x + v.z * projection.z, v.y * projection.y + v.z * projection.w,
        v.z * depthTerms.x + depthTerms.z, v.z * depthTerms.y + depthTerms.w);
}

// Sky light and sun light on a small particle seen along a ray, with forward scattering towards the sun.
float3 ParticleLight(float3 ray)
{
    float scatter = Phase(dot(ray, sunDirection.xyz), 0.6) * 12.566371;
    return HazeColor() + sunColor.rgb * sunDirection.w * (0.3 + 0.25 * scatter);
}

struct Particle
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float4 shape : TEXCOORD0; // across and along the capsule in pixels, its length and radius
    float3 extra : TEXCOORD1; // view distance, splash age, spin
};

Particle Hidden()
{
    Particle output = (Particle)0;
    output.position = float4(0.0, 0.0, 0.0, -1.0);
    return output;
}

Particle ParticleVertex(uint id : SV_VertexID)
{
    static const float2 kCorners[6] = {float2(-1, -1), float2(1, -1), float2(-1, 1), float2(-1, 1), float2(1, -1),
        float2(1, 1)};
    uint index = id / 6u;
    float2 corner = kCorners[id % 6u];
    float kind = particleBox.w;
    float3 seed = Random3(index, (uint)kind);
    float fade = saturate(particleBox.z - index);
    float size = particleLook.x * lerp(0.6, 1.4, seed.y);
    float3 motion = particleMotion.xyz * particleMotion.w;
    float3 world;
    float age = 0.0;
    [branch]
    if (kind == kSplash)
    {
        // A fresh spot every life, fixed in the world for that life: a random point in a 60 m square that wraps around
        // the camera, placed on the ground the scene depth shows there, and kept where the ground faces up within
        // 30 m.
        float life = particleDrift.w / particleLook.z + seed.x;
        age = frac(life);
        float2 pick = Random3(index, (uint)floor(life) * 7u + 5u).xy;
        float2 ground = (frac(pick - cameraOrigin.xz / 60.0 + 0.5) - 0.5) * 60.0 + cameraOrigin.xz;
        // The ground height under the spot, by bisection along the vertical through it: a point in front of the scene
        // depth is in the air, one behind it is under the ground.
        float low = cameraOrigin.y - 60.0, high = cameraOrigin.y + 2.0;
        [unroll]
        for (int step = 0; step < 12; ++step)
        {
            float middle = 0.5 * (low + high);
            float4 at = ToClip(float3(ground.x, middle, ground.y));
            float2 seen = at.xy / max(at.w, 1e-3) * float2(0.5, -0.5) + 0.5;
            bool above = at.w < 0.3 || seen.y < 0.0 || (seen.y <= 1.0 && DepthAt(saturate(seen)) > at.w);
            low = above ? low : middle;
            high = above ? middle : high;
        }
        float3 surface = float3(ground.x, 0.5 * (low + high), ground.y);
        float4 at = ToClip(surface);
        float2 uv = at.xy / max(at.w, 1e-3) * float2(0.5, -0.5) + 0.5;
        if (at.w < 0.3 || any(uv < 0.0) || any(uv > 1.0))
            return Hidden();
        float depth = DepthAt(uv);
        // Hidden behind something nearer, or off the end of the search.
        if (IsSky(depth) || depth > 30.0 || abs(depth - at.w) > 0.05 * at.w + 0.3)
            return Hidden();
        float2 texel = 2.0 / sizes.zw;
        float3 here = ViewOffset(uv, depth);
        float3 across = ViewOffset(uv + float2(texel.x, 0.0), DepthAt(uv + float2(texel.x, 0.0))) - here;
        float3 down = ViewOffset(uv + float2(0.0, texel.y), DepthAt(uv + float2(0.0, texel.y))) - here;
        if (abs(normalize(cross(across, down)).y) < 0.8)
            return Hidden();
        // A ring lying on the ground, spreading as it fades. Drawn in perspective, not as a capsule.
        float radius = size * (1.0 + 1.5 * seed.z);
        float3 spot = surface + float3(0.0, 0.02, 0.0);
        float4 clip = ToClip(spot + float3(corner.x, 0.0, corner.y) * radius);
        float4 centreClip = ToClip(spot);
        if (centreClip.w < 0.3)
            return Hidden();
        float pixels = 2.0 * radius * particleLook.w / centreClip.w;
        Particle splash;
        splash.position = float4(clip.xy, 0.5 * clip.w, clip.w);
        splash.shape = float4(corner, 0.0, 0.0);
        splash.extra = float3(clip.w, age, seed.x * kTau);
        float3 ray = normalize(spot - cameraOrigin.xyz);
        splash.color = float4(ParticleLight(ray) * 1.2, particleLook.y * fade * saturate(pixels / 4.0));
        return splash;
    }
    else
    {
        float3 extent = float3(2.0 * particleBox.x, particleBox.y, 2.0 * particleBox.x);
        float3 centre = cameraOrigin.xyz + float3(0.0, particleLift.x * particleBox.y, 0.0);
        float3 offset = (frac((seed * extent + particleDrift.xyz - centre) / extent + 0.5) - 0.5) * extent;
        // Turbulence at whole turns of the clock, so it never jumps when the clock wraps.
        float3 phase = Random3(index, 99u);
        float3 rate = floor(phase * 24.0 + 12.0) * (kTau / 256.0);
        offset += particleTint.w * float3(sin(particleDrift.w * rate.x + phase.y * kTau),
            0.3 * sin(particleDrift.w * rate.y + phase.z * kTau), cos(particleDrift.w * rate.z + phase.x * kTau));
        float3 edge = saturate((1.0 - abs(offset) / (0.5 * extent)) * 4.0);
        fade *= edge.x * edge.y * edge.z;
        world = centre + offset;
    }
    float4 head = ToClip(world), tail = ToClip(world - motion);
    if (head.w < 0.3 || tail.w < 0.3 || fade <= 0.0)
        return Hidden();
    float2 scale = 0.5 * sizes.xy;
    float2 a = tail.xy / tail.w * scale, b = head.xy / head.w * scale;
    float span = length(b - a);
    float2 axis = span > 1e-3 ? (b - a) / span : float2(0.0, 1.0);
    float2 side = float2(-axis.y, axis.x);
    float pixels = size * particleLook.w / head.w;
    // Snowflakes close to the lens fall out of focus: larger, softer and fainter.
    float blur = kind == kSnow ? max(1.2 - head.w, 0.0) * 5.0 : 0.0;
    float radius = 0.5 * max(pixels, 1.0) + 0.5 + blur;
    float focus = (0.5 * max(pixels, 1.0) + 0.5) / radius;
    float2 pixel = lerp(a, b, corner.y * 0.5 + 0.5) + (axis * corner.y + side * corner.x) * radius;
    Particle output;
    output.position = float4(pixel / scale, 0.5, 1.0);
    output.shape = float4(corner.x * radius, (corner.y * 0.5 + 0.5) * span + corner.y * radius, span, radius);
    output.extra = float3(lerp(tail.w, head.w, corner.y * 0.5 + 0.5), age, seed.z * kTau + particleDrift.w * (seed.x - 0.5));
    float3 ray = normalize(world - cameraOrigin.xyz);
    output.color = float4(particleTint.rgb * ParticleLight(ray),
        particleLook.y * fade * saturate(pixels) * focus * focus);
    return output;
}

float4 ParticlePixel(Particle input) : SV_Target
{
    float kind = particleBox.w;
    float radius = input.shape.w;
    float along = clamp(input.shape.y, 0.0, input.shape.z);
    float2 local = float2(input.shape.x, input.shape.y - along);
    float edge = saturate(1.0 - length(local) / radius);
    float alpha = edge * edge * (3.0 - 2.0 * edge);
    float3 color = input.color.rgb;
    float2 uv = input.position.xy / sizes.xy;
    float scene = DepthAt(uv);
    if (kind == kRain)
    {
        // Drops refract the scene behind them and brighten it a little with the sky light they catch, so they take
        // the scene's light: faint glints at night, brighter by day.
        float3 behind = image.SampleLevel(linearClamp, uv - local / sizes.xy * 4.0, 0).rgb;
        color = behind * 1.25 + color * 0.15;
    }
    if (kind == kSnow && radius > 2.5)
    {
        float angle = atan2(local.y, local.x) + input.extra.z;
        alpha *= 0.8 + 0.2 * cos(6.0 * angle);
    }
    float soft = 0.3;
    if (kind == kSplash)
    {
        // A soft ring that widens and thins with age, broken into droplets around its rim, with a bright fleck at the
        // impact early in its life.
        float age = input.extra.y;
        float r = length(input.shape.xy);
        float ringRadius = 0.25 + 0.6 * age, width = 0.08 + 0.12 * age;
        float rim = (r - ringRadius) / width;
        float beads = 0.8 + 0.2 * cos(7.0 * atan2(input.shape.y, input.shape.x) + input.extra.z);
        alpha = exp(-rim * rim) * beads * pow(1.0 - age, 3.0) + exp(-r * r / 0.02) * saturate(1.0 - age * 5.0);
        alpha *= saturate((1.0 - r) * 4.0);
        scene += 0.2;
        // Spray brightens the ground it lands on rather than painting it white.
        color = image.SampleLevel(linearClamp, uv, 0).rgb * 1.5 + color * 0.15;
    }
    alpha *= input.color.a * saturate((scene - input.extra.x) / soft);
    return float4(color, alpha);
}

// The step from here to the scene a span of texels along step, from whichever side stays on the same surface.
float3 SurfaceStep(float2 uv, float3 here, float depth, float2 step)
{
    float behind = DepthAt(uv - step), ahead = DepthAt(uv + step);
    return abs(ahead - depth) <= abs(behind - depth) ? ViewOffset(uv + step, ahead) - here :
        here - ViewOffset(uv - step, behind);
}

// Rain cover: the highest scene surface seen over each cell of a map centred near the camera, kept across frames and
// sinking slowly so that cover seen on the way in still shelters the ground once it is off screen. particleLook holds
// the map's centre x and z, metres per cell and cells across; particleTint.x the sink in metres, yz the previous centre.
Texture2D<float> rainCover : register(t9);

struct CoverPoint
{
    float4 position : SV_Position;
    float height : TEXCOORD0;
};

// One point per 4x4 pixel block of the scene depth, at its cell. Sky and the nearest 2 m are left out.
CoverPoint CoverVertex(uint id : SV_VertexID)
{
    uint across = (uint(sizes.z) + 3) / 4;
    float2 uv = (float2(id % across, id / across) * 4.0 + 2.0) / sizes.zw;
    float depth = DepthAt(uv);
    float3 world = cameraOrigin.xyz + ViewOffset(uv, depth);
    float2 cell = (world.xz - particleLook.xy) / (particleLook.z * particleLook.w);
    CoverPoint output;
    output.position = IsSky(depth) || depth < 2.0 ? float4(2.0, 2.0, 0.5, 1.0) : float4(cell.x * 2.0, -cell.y * 2.0, 0.5, 1.0);
    output.height = world.y;
    return output;
}

float4 CoverPixel(CoverPoint input) : SV_Target
{
    return input.height;
}

float4 CoverSinkMain(float4 position : SV_Position) : SV_Target
{
    return particleTint.x;
}

// The previous map carried to the new centre; cells that were outside it start empty.
float4 CoverShiftMain(float4 position : SV_Position) : SV_Target
{
    int2 from = int2(floor(position.xy + (particleLook.xy - particleTint.yz) / particleLook.z));
    int last = int(particleLook.w) - 1;
    return any(from < 0) || any(from > last) ? -10000.0 : rainCover.Load(int3(from, 0));
}

// How far a point is under cover, 0 to 1: the cells around it holding a surface more than 1 m above it, blended
// between cell centres.
float RainCovered(float3 world)
{
    if (particleLook.w <= 0.0)
        return 0.0;
    float2 cell = (world.xz - particleLook.xy) / particleLook.z + particleLook.w * 0.5 - 0.5;
    int2 at = int2(floor(cell));
    float2 along = cell - at;
    int last = int(particleLook.w) - 1;
    float4 covered = float4(rainCover.Load(int3(clamp(at, 0, last), 0)),
        rainCover.Load(int3(clamp(at + int2(1, 0), 0, last), 0)), rainCover.Load(int3(clamp(at + int2(0, 1), 0, last), 0)),
        rainCover.Load(int3(clamp(at + int2(1, 1), 0, last), 0))) > world.y + 1.0;
    return lerp(lerp(covered.x, covered.y, along.x), lerp(covered.z, covered.w, along.x), along.y);
}

// Rain-soaked ground. Upward surfaces not under rain cover within 200 m darken and mirror the scene and the sky with
// Schlick's Fresnel, more as the rain goes on; particleBox.w is the wetness, 0 to 1. Normals come from the scene depth
// over a span that widens with distance. How wet a surface gets follows its own slope at every distance; only the
// reflection direction flattens towards straight up past 40 m, so far triangles do not show in it.
// Reflections march the scene depth in 16 growing steps and fall back to the horizon sky.
float4 WetMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float depth = DepthAt(uv);
    if (IsSky(depth) || depth > 200.0)
        discard;
    float3 here = ViewOffset(uv, depth);
    float2 texel = clamp(depth / 15.0, 1.0, 6.0) / sizes.zw;
    float3 normal = normalize(cross(SurfaceStep(uv, here, depth, float2(texel.x, 0.0)),
        SurfaceStep(uv, here, depth, float2(0.0, texel.y))));
    normal *= dot(normal, here) > 0.0 ? -1.0 : 1.0;
    float level = smoothstep(0.8, 0.97, normal.y);
    normal = normalize(lerp(normal, float3(0.0, 1.0, 0.0), 0.85 * smoothstep(40.0, 160.0, depth)));
    float2 ground = cameraOrigin.xz + here.xz;
    float puddle = smoothstep(0.45, 0.7, Fbm(float3(ground * 0.35, 0.0), 2));
    // The sea keeps its own surface: wetting fades in from 0.1 to 0.8 m above sea level.
    float wet = particleBox.w * level * (1.0 - smoothstep(120.0, 200.0, depth)) *
        lerp(0.6, 1.0, puddle) * smoothstep(0.1, 0.8, cameraOrigin.y + here.y - fogTerms.z);
    if (wet <= 0.01)
        discard;
    wet *= 1.0 - RainCovered(cameraOrigin.xyz + here);
    if (wet <= 0.01)
        discard;
    float3 view = normalize(here);
    float3 reflected = reflect(view, normal);
    float fresnel = 0.02 + 0.98 * pow(1.0 - saturate(dot(-view, normal)), 5.0);
    float3 reflection = HazeColor() * 1.1;
    float travel = 0.3;
    [loop]
    for (int i = 0; i < 16; ++i)
    {
        float3 probe = here + reflected * travel;
        float4 clip = ToClip(cameraOrigin.xyz + probe);
        float2 at = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
        if (clip.w <= 0.3 || any(at < 0.0) || any(at > 1.0))
            break;
        float behind = clip.w - DepthAt(at);
        if (behind > 0.05 && behind < travel * 0.5 + 0.3)
        {
            float edge = saturate(min(min(at.x, 1.0 - at.x), min(at.y, 1.0 - at.y)) * 10.0);
            reflection = lerp(reflection, image.SampleLevel(linearClamp, at, 0).rgb, edge);
            break;
        }
        travel *= 1.35;
    }
    float3 base = image.Load(int3(position.xy, 0)).rgb;
    return float4(base * lerp(1.0, 0.65, wet) + reflection * fresnel * wet * lerp(0.5, 1.0, puddle), 1.0);
}

// Three cylinders carry distant precipitation. The rain cylinders lean along the same velocity as nearby drops.
float4 SheetMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float depth = DepthAt(uv);
    float sceneDistance = IsSky(depth) ? 1e6 : length(ViewOffset(uv, depth));
    float3 ray = ViewRay(uv);
    float flat = length(ray.xz);
    // The cylinders stretch their streaks and dots when seen from far above or below.
    float upright = smoothstep(0.6, 0.9, flat);
    float angle = atan2(ray.z, ray.x);
    float2 tangent = float2(-sin(angle), cos(angle));
    float windAround = dot(particleMotion.xy, tangent);
    // At any height along a drop's path, its horizontal intercept at camera height is constant.
    // Measuring azimuth there keeps a projected streak straight even when looking into a gale.
    float2 intercept = ray.xz + ray.y * particleMotion.xy * particleMotion.z;
    float radius = length(intercept);
    float rainAngle = radius > 0.1 ? atan2(intercept.y, intercept.x) : 0.0;
    float pixel = 2.0 / (projection.y * sizes.y);
    float3 light = ParticleLight(ray);
    float3 sum = 0;
    float alpha = 0;
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        float distance = 16.0 * pow(2.2, i);
        float reach = distance / max(flat, 1e-3);
        float visible = upright * saturate((sceneDistance - reach) / (0.3 * reach));
        float height = ray.y * reach;
        float around = angle * distance;
        float width = pixel * reach;
        float a = 0.0;
        float rain = 0.0;
        float3 c = light;
        if (particleBox.x > 0.0)
        {
            float rainReach = distance / max(radius, 1e-3);
            float fade = smoothstep(0.1, 0.4, radius) * saturate((sceneDistance - rainReach) / (0.3 * rainReach));
            float spacing = (kTau / 700.0) * distance, cell = 30.0 * spacing;
            float2 coord = float2(rainAngle * distance, ray.y * rainReach + particleLift.y + i * 3.1);
            float column = floor(coord.x / spacing);
            float offset = Hash(float3(column, i, 1.0)), start = Hash(float3(column, i, 2.0));
            float x = (frac(coord.x / spacing) - 0.2 - 0.6 * offset) * spacing;
            float thickness = max(0.002, pixel * rainReach * 0.7);
            float segment = frac(coord.y / cell + start);
            float streak = saturate(1.0 - abs(segment - 0.5) / (0.36 / cell));
            rain = exp(-x * x / (thickness * thickness)) * streak * (0.003 / thickness) * particleBox.x * 1.6 * fade;
        }
        if (particleBox.y > 0.0)
        {
            float spacing = 0.03 * distance;
            float2 coord = float2(around + height * windAround / 1.0, height + particleLift.z + i * 5.3) / spacing;
            float2 cellIndex = floor(coord);
            float2 at = float2(Hash(float3(cellIndex, i + 4.0)), Hash(float3(cellIndex, i + 8.0)));
            float r = length((frac(coord) - 0.2 - 0.6 * at) * spacing);
            float flake = max(0.01, width * 0.8);
            a += exp(-r * r / (flake * flake)) * min(0.012 / flake, 1.0) * particleBox.y * 1.2;
        }
        if (particleBox.z > 0.0)
        {
            // Wisps are noise fixed in the air and carried by the wind, sampled where the ray meets the cylinder, so they
            // drift across the view and break into clumps that thin out with height.
            float2 drift = normalize(particleMotion.xy + float2(1e-4, 0.0)) * particleLift.w;
            float2 at = cameraOrigin.xz + ray.xz * reach - drift;
            float3 p = float3(at / 14.0, height / 7.0 + particleLift.w * 0.01 + i * 7.31);
            float wisp = saturate(Fbm(p, 3) * 2.2 - 0.8) * saturate(1.0 - height / 60.0);
            float dust = wisp * particleBox.z * 0.3;
            c = lerp(c, particleTint.rgb * light, saturate(dust / max(a + dust, 1e-4)));
            a += dust;
        }
        a = saturate(a * visible + rain);
        sum = sum * (1.0 - a) + c * a;
        alpha = alpha * (1.0 - a) + a;
    }
    return float4(alpha > 0.0 ? sum / alpha : light, alpha);
}

// Under the sea. Light loses red first, then green, over its path through the water, and the water in front scatters
// back the colour the sea shows from above: turquoise over sand, teal to navy with depth, lit by the sun and the sky.
// The surface above shows the world inside Snell's window and mirrors the sea outside it. Daylight draws shafts down
// from the surface and caustics on the bed. The game's image is gamma 2, so light adds in its square.
Texture2D<float4> worldWater : register(t)" SCENE_STRINGIFY(GRAPHICS_WATER_MAP_SLOT) R"();

float3 SeaMap(float2 position)
{
    uint width, height;
    worldWater.GetDimensions(width, height);
    if (width == 0)
        return float3(-1000.0, 10000.0, 0.0);
    float2 texel = (position + width * )" SCENE_STRINGIFY(GRAPHICS_WATER_MAP_TEXEL) R"(.0 * 0.5) / )" SCENE_STRINGIFY(GRAPHICS_WATER_MAP_TEXEL) R"(.0 - 0.5;
    float2 base = floor(texel), along = texel - base;
    int2 i = int2(clamp(base, 0.0, width - 2.0));
    float3 a = worldWater.Load(int3(i, 0)).xyz, b = worldWater.Load(int3(i + int2(1, 0), 0)).xyz;
    float3 c = worldWater.Load(int3(i + int2(0, 1), 0)).xyz, d = worldWater.Load(int3(i + int2(1, 1), 0)).xyz;
    return lerp(lerp(a, b, along.x), lerp(c, d, along.x), along.y);
}

// A net of bright lines from two drifting layers of warped sines, 0 to about 1.
float Caustic(float2 p, float time)
{
    float light = 1.0;
    [unroll]
    for (int i = 0; i < 2; ++i)
    {
        float2 q = p * (i ? 0.53 : 0.37) + float2(0.11, -0.07) * time * (i ? -1.0 : 1.0);
        q += 0.7 * float2(sin(q.y * 1.7 + time * 0.9), sin(q.x * 1.3 - time * 0.7));
        float net = abs(sin(q.x * 2.0) + sin(q.y * 2.0) + sin((q.x + q.y) * 1.4)) / 3.0;
        light *= 0.35 + pow(saturate(1.0 - net), 6.0) * 1.6;
    }
    return light;
}

// Specks of silt and plankton hanging in the water, one in some of the 0.4 m cells along the ray, found by stepping
// through the cells out to reach. Each is a 3 mm dot spread over at least a pixel, its light kept as it spreads. Returns
// the light they add per unit of lighting.
float3 Specks(float3 eye, float3 ray, float reach, float pixel, float share, float3 extinction)
{
    static const float kCell = 0.4, kRadius = 0.0015;
    float3 p = eye / kCell;
    int3 cell = int3(floor(p));
    float3 safe = sign(ray) * max(abs(ray), 1e-5);
    int3 stride = int3(sign(safe));
    float3 delta = abs(1.0 / safe);
    float3 next = ((float3(cell) + max(float3(stride), 0.0)) - p) / safe;
    float3 sum = 0;
    [loop]
    for (int i = 0; i < 40; ++i)
    {
        float3 seed = Random3(asuint(cell.x) * 73856093u ^ asuint(cell.y) * 19349663u, asuint(cell.z) * 83492791u);
        float3 speck = (float3(cell) + seed) * kCell;
        float3 to = speck - eye;
        float along = dot(to, ray);
        if (frac(seed.x * 7.13 + seed.z * 3.7) < share && along > 0.1)
        {
            float spread = max(pixel * along, kRadius);
            float miss = length(to - ray * along);
            sum += exp(-(miss * miss) / (spread * spread)) * (kRadius * kRadius) / (spread * spread) * exp(-extinction * along);
        }
        float t = min(next.x, min(next.y, next.z));
        if (t * kCell > reach)
            break;
        int3 move = int3(next.x <= t, next.y <= t, next.z <= t);
        cell += move * stride;
        next += float3(move) * delta;
    }
    return sum;
}

float UnderwaterDepth(float2 uv)
{
    float depth = DepthAt(uv);
    if (passTerms.x < 1.5)
        return depth;
    // JC2 reverses hardware Z after building the camera projection.
    float z = 1.0 - depth;
    return abs((depthTerms.z - z * depthTerms.w) / (z * depthTerms.y - depthTerms.x));
}

// Geometry precedes the game's image effects. At a silhouette the final colour can
// belong to the other side of the depth edge. Only move depth with a clear colour match.
float SwimmerDepth(float2 uv, float3 color, float depth)
{
    float best = 0.0, result = depth;
    float2 stepSize = max(4.0, 0.005 * sizes.y) / sizes.xy;
    [unroll]
    for (int axis = 0; axis < 2; ++axis)
    {
        float2 offset = axis == 0 ? float2(stepSize.x, 0) : float2(0, stepSize.y);
        float a = UnderwaterDepth(uv - offset), b = UnderwaterDepth(uv + offset);
        float nearDepth = min(a, b);
        if (nearDepth > 10.0 || abs(a - b) < max(0.75, nearDepth * 0.4))
            continue;
        float3 left = image.SampleLevel(linearClamp, uv - offset, 0).rgb - color;
        float3 right = image.SampleLevel(linearClamp, uv + offset, 0).rgb - color;
        float l = dot(left, left), r = dot(right, right);
        float match = (max(l, r) - min(l, r) * 4.0) / (max(l, r) + 0.003);
        if (match > best && min(l, r) < 0.008)
        {
            best = match;
            result = l < r ? a : b;
        }
    }
    return result;
}

float4 UnderwaterMain(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / sizes.xy;
    float3 color = image.Load(int3(position.xy, 0)).rgb;
    bool hasDepth = passTerms.x > 0.5;
    float depth = hasDepth ? SwimmerDepth(uv, color, UnderwaterDepth(uv)) : cameraOrigin.w;
    float3 ray = ViewRay(uv);
    float sceneDistance = IsSky(depth) ? 1e6 : length(ViewOffset(uv, depth));
    float3 eye = cameraOrigin.xyz;
    float sea = fogTerms.z;
    float below = max(sea - eye.y, 0.0);
    float time = cloudTerms.w / 6.0;
    float3 map = SeaMap(eye.xz);
    float bed = max(sea - map.x, below);
    float shallow = 1.0 - smoothstep(3.0, 40.0, bed);
    // Extinction per metre: pure water's absorption plus scattering by plankton and silt, clearer over sand.
    float3 extinction = lerp(float3(0.3, 0.065, 0.045), float3(0.25, 0.045, 0.035), shallow);
    // Sunlight reaches the camera's depth through the surface; the sky lights the water from all round.
    float sunUp = saturate(sunDirection.y) * sunDirection.w * (1.0 - 0.75 * weatherTerms.w);
    float3 sky = HazeColor();
    float3 light = (sunColor.rgb * sunUp * 2.0 + sky * sky * 0.8) * exp(-extinction * below * 0.5);
    float3 albedo = lerp(float3(0.02, 0.1, 0.2), float3(0.12, 0.55, 0.6), shallow);
    float3 scatter = albedo * light;

    float exit = ray.y > 1e-4 ? below / ray.y : 1e9;
    float path = min(sceneDistance, exit);
    float3 radiance = color * color;
    if (!hasDepth)
    {
        // Without geometry the native image already includes the surface and distant water.
        // Limit scattering to the first few metres so it cannot hide nearby swimmers.
        path = min(path, 4.0);
    }
    else if (sceneDistance >= exit - 0.5)
    {
        // The surface from below, tilted by the waves. Past the critical angle it mirrors the water under it, brightest
        // at the window's rim where the reflection turns total.
        float2 at = eye.xz + ray.xz * exit;
        float2 tilt = (float2(Noise(float3(at * 0.6, time * 0.5)), Noise(float3(at.yx * 0.6 + 7.3, time * 0.5))) - 0.5) * 0.25;
        float3 normal = normalize(float3(tilt.x, 1.0, tilt.y));
        float facing = dot(normal, ray);
        float window = smoothstep(0.63, 0.69, facing);

        // Screen colour includes swimmers and ends at the viewport. Estimate reflected light
        // from the water column and the sunlit bed in world space instead.
        float3 mirrored = reflect(ray, normal);
        float downward = saturate(-mirrored.y);
        float3 mirror = scatter * scatter * (1.0 - 0.45 * downward);
        if (downward > 0.05 && exit < 60.0)
        {
            float travel = min(60.0, max(sea - SeaMap(at).x, 0.0) / downward);
            float2 floorXZ = at + mirrored.xz * travel;
            float waterDepth = max(sea - SeaMap(floorXZ).x, 0.0);
            float visibility = smoothstep(0.05, 0.25, downward) * (1.0 - smoothstep(35.0, 60.0, max(exit, travel)));
            float sand = shallow * sunUp * exp(-waterDepth * 0.12);
            float ripple = Caustic(floorXZ, time);
            mirror += float3(0.12, 0.19, 0.16) * sunColor.rgb * sand * visibility *
                (0.5 + ripple) * exp(-extinction * travel);
        }
        float rim = exp(-pow((facing - 0.66) / 0.025, 2.0)) * 0.5;
        // Towards the horizon the mirror shows only far water, the same colour as the far water below the horizon.
        mirror = lerp(scatter * scatter, mirror, smoothstep(0.0, 0.25, ray.y));
        radiance = lerp(mirror, radiance, window) + scatter * scatter * rim * smoothstep(0.3, 0.6, ray.y);
    }
    else if (!IsSky(depth))
    {
        // Caustics on the bed, focused by the waves above it and fading out by 15 m down.
        float3 here = ViewOffset(uv, depth);
        float2 texel = 2.0 / sizes.zw;
        float2 right = uv + float2(texel.x, 0.0), lower = uv + float2(0.0, texel.y);
        float xDepth = UnderwaterDepth(right), yDepth = UnderwaterDepth(lower);
        float3 across = ViewOffset(right, xDepth) - here;
        float3 down = ViewOffset(lower, yDepth) - here;
        // A triangle spanning the swimmer and the seabed has no meaningful lighting normal.
        float discontinuity = max(abs(xDepth - depth), abs(yDepth - depth));
        float3 normal = discontinuity < 0.1 * depth ? normalize(cross(across, down)) : 0.0;
        normal *= normal.y < 0.0 ? -1.0 : 1.0;
        float3 spot = eye + here;
        float overhead = max(sea - spot.y, 0.0);
        float2 lit = spot.xz + sunDirection.xz / max(sunDirection.y, 0.2) * overhead;
        float focus = Caustic(lit, time) * saturate(normal.y) * exp(-overhead / 6.0) * sunUp;
        radiance *= 1.0 + focus * 2.5;
    }
    // Shafts: sunlight let through the surface in columns that sway with the waves, seen along the first 40 m.
    float3 shafts = 0;
    float reach = min(path, 40.0), step = reach / 12.0;
    [unroll]
    for (int i = 0; i < 12; ++i)
    {
        float t = (i + 0.5) * step;
        float3 p = eye + ray * t;
        float overhead = max(sea - p.y, 0.0);
        float2 lit = p.xz + sunDirection.xz / max(sunDirection.y, 0.2) * overhead;
        float column = Noise(float3(lit * 0.35, time * 0.3));
        // Columns only form a few metres down, where the waves' focus has spread into a beam.
        shafts += pow(column, 4.0) * exp(-extinction * (t + overhead)) * saturate(overhead / 4.0) * step;
    }
    float forward = 0.5 + 1.5 * pow(saturate(dot(ray, sunDirection.xyz)), 4.0);
    shafts *= sunColor.rgb * sunUp * forward * 0.09;
    float3 through = exp(-extinction * path);
    radiance = radiance * through + scatter * scatter * (1.0 - through) + shafts;
    // Specks catch the sunlight that reaches the camera's depth: bright in the shafts' daylight, gone at night.
    float pixel = 2.0 / (projection.y * sizes.y);
    float3 specks = Specks(eye, ray, min(path, 8.0), pixel, lerp(0.25, 0.7, shallow), extinction);
    radiance += specks * (light * forward * 1.5 + scatter * 2.0);
    return float4(sqrt(max(radiance, 0.0)), 1.0);
}

// Distant grass, after the far vegetation layers of Just Cause 3: past the game's own grass, tufts of blades stand on a
// world-fixed grid that thins by a quarter with each doubling of distance, while the tufts grow to keep their cover. A
// tuft that leaves its band shrinks into the ground, so density falls off with no line. Each tuft finds the ground under
// it in the scene depth, takes the ground's lit colour there and grows only where that colour reads as grass on gentle
// slopes. Blades narrower than a pixel merge into their mean cover.
cbuffer Grass : register(b1)
{
    float4 grassGrid; // band spacing in metres, first cell x and z in band cells, cells per side
    float4 grassBand; // inner and outer radius in metres, band index, last band index
    float4 grassLook; // blade height in metres, fade-in start and end in metres, clock in seconds
    float4 grassBase; // base spacing in metres, radius of the first band in metres
};

struct Tuft
{
    float4 base : POSITION0; // world position of the root, height in metres (0 hides the tuft)
    float4 color : COLOR0;   // ground colour, seed
    float4 size : TEXCOORD0; // width in metres, opacity
};

struct GrassFragment
{
    float4 position : SV_Position;
    float4 color : COLOR0;    // ground colour, opacity
    float4 shape : TEXCOORD0; // across the tuft and above its root in metres, tuft height, seed
    float4 extra : TEXCOORD1; // view depth, tuft width
};

uint TrailingZeros(int value)
{
    uint bits = (uint)abs(value);
    return value == 0 ? 31u : (uint)round(log2((float)(bits & (0u - bits))));
}

// Share of a colour that reads as living or dry grass: yellow-green to green hues with some saturation.
float Grassiness(float3 color)
{
    float high = max(color.r, max(color.g, color.b)), low = min(color.r, min(color.g, color.b));
    float chroma = high - low;
    if (chroma <= 1e-4)
        return 0.0;
    float hue = high == color.r ? (color.g - color.b) / chroma : high == color.g ? 2.0 + (color.b - color.r) / chroma :
        4.0 + (color.r - color.g) / chroma;
    hue = hue < 0.0 ? hue + 6.0 : hue;
    float green = smoothstep(0.72, 1.1, hue) * (1.0 - smoothstep(2.5, 3.0, hue));
    return green * smoothstep(0.06, 0.2, chroma / max(high, 1e-4));
}

// The whole tuft must fit on grass. A single green texel beside a path can otherwise seed a card several metres wide.
float GrassFootprint(float3 root, float3 balance, float width, float terrainHeight)
{
    float2 across = normalize(float2(cameraOrigin.z - root.z, root.x - cameraOrigin.x) + 1e-4);
    float2 forward = float2(-across.y, across.x);
    float2 axes[2] = {across, forward};
    float mask = 1.0;
    [unroll]
    for (int axis = 0; axis < 2; ++axis)
    {
        [unroll]
        for (int side = -1; side <= 1; side += 2)
        {
            float2 at = root.xz + axes[axis] * width * 0.5 * side;
            float ground = SeaMap(at).x;
            float4 clip = ToClip(float3(at.x, root.y + ground - terrainHeight, at.y));
            float2 uv = clip.xy / max(clip.w, 1e-3) * float2(0.5, -0.5) + 0.5;
            if (clip.w <= 0.0 || any(uv < 0.0) || any(uv > 1.0))
                continue;
            float depth = DepthAt(uv);
            if (IsSky(depth) || abs(depth - clip.w) > 0.01 * clip.w + width)
                continue;
            mask = min(mask, Grassiness(image.SampleLevel(linearClamp, uv, 0).rgb / balance));
        }
    }
    return mask;
}

Tuft HiddenTuft()
{
    return (Tuft)0;
}

Tuft GrassVertex(uint id : SV_VertexID)
{
    uint side = (uint)grassGrid.w;
    int2 cell = int2(grassGrid.yz) + int2(id % side, id / side);
    uint band = (uint)grassBand.z, last = (uint)grassBand.w;
    int2 index = cell * (1 << band);
    uint level = min(band + min(TrailingZeros(cell.x), TrailingZeros(cell.y)), last);
    float3 seed = Random3((uint)index.x * 73856093u ^ (uint)index.y * 19349663u, 11u);
    float2 ground = (float2(index) + (seed.xy - 0.5) * 0.8 * exp2((float)level)) * grassBase.x;
    float3 map = SeaMap(ground);
    if (map.x < -999.0)
        return HiddenTuft();
    float3 guess = float3(ground.x, map.x, ground.y);
    float distance = length(guess - cameraOrigin.xyz);
    if (distance <= grassBand.x || distance > grassBand.y)
        return HiddenTuft();
    float4 at = ToClip(guess);
    float2 seen = at.xy / max(at.w, 1e-3);
    if (at.w < 1.0 || any(abs(seen) > 1.1))
        return HiddenTuft();
    // A tuft at its own level's last band shrinks away towards the band's edge; coarser ones carry on to the next.
    float grow = smoothstep(grassLook.y, grassLook.z, distance);
    if (level == band)
        grow *= smoothstep(grassBand.y, 0.55 * grassBand.y, distance);
    // Gentle slopes only, from the map's terrain.
    float slope = length(float2(SeaMap(ground + float2(8.0, 0.0)).x - SeaMap(ground - float2(8.0, 0.0)).x,
        SeaMap(ground + float2(0.0, 8.0)).x - SeaMap(ground - float2(0.0, 8.0)).x)) / 16.0;
    grow *= 1.0 - smoothstep(0.45, 0.8, slope);
    if (grow <= 0.02)
        return HiddenTuft();
    // The ground under the tuft, by bisection along the vertical: a point in front of the scene depth is in the air.
    float low = map.x - 24.0, high = map.x + 24.0;
    [unroll]
    for (int step = 0; step < 12; ++step)
    {
        float middle = 0.5 * (low + high);
        float4 probe = ToClip(float3(ground.x, middle, ground.y));
        float2 uv = probe.xy / max(probe.w, 1e-3) * float2(0.5, -0.5) + 0.5;
        bool above = probe.w < 0.3 || uv.y < 0.0 || (uv.y <= 1.0 && DepthAt(saturate(uv)) > probe.w);
        low = above ? low : middle;
        high = above ? middle : high;
    }
    float3 root = float3(ground.x, 0.5 * (low + high), ground.y);
    float4 clip = ToClip(root);
    float2 uv = clip.xy / max(clip.w, 1e-3) * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || root.y < 200.4)
        return HiddenTuft();
    float depth = DepthAt(uv);
    // Hidden behind something nearer, or the search ran off its range.
    if (IsSky(depth) || abs(depth - clip.w) > 0.01 * clip.w + 0.25 || abs(root.y - map.x) > 20.0)
        return HiddenTuft();
    float3 color = image.SampleLevel(linearClamp, uv, 0).rgb;
    // Judged under white light, so a red sunset leaves the grass standing.
    float3 balance = sunColor.rgb / max(max(sunColor.r, max(sunColor.g, sunColor.b)), 1e-4);
    balance = lerp(1.0, max(balance, 0.2), 0.6);
    grow *= Grassiness(color / balance);
    if (grow <= 0.02)
        return HiddenTuft();
    // Tufts widen with distance in step with the thinning grid and stand a little taller to stay visible.
    float reach = max(distance / grassBase.y, 1.0);
    float width = grassBase.x * reach * lerp(0.8, 1.2, seed.x);
    grow *= GrassFootprint(root, balance, width, map.x);
    if (grow <= 0.02)
        return HiddenTuft();
    float height = grassLook.x * lerp(0.6, 1.3, seed.z) * (1.0 + 0.3 * log2(reach)) * grow;
    Tuft tuft;
    tuft.base = float4(root, height);
    tuft.color = float4(color, seed.y);
    tuft.size = float4(width, 1.0, 0.0, 0.0);
    return tuft;
}

[maxvertexcount(4)]
void GrassGeometry(point Tuft input[1], inout TriangleStream<GrassFragment> stream)
{
    Tuft tuft = input[0];
    if (tuft.base.w <= 0.0)
        return;
    float3 root = tuft.base.xyz;
    float height = tuft.base.w, width = tuft.size.x;
    float2 facing = normalize(cameraOrigin.xz - root.xz + 1e-4);
    float3 across = float3(-facing.y, 0.0, facing.x);
    // Cards lean halfway towards the screen's up, so tufts seen from above still show as clumps rather than slivers.
    float3 rise = normalize(float3(0.0, 1.0, 0.0) + cameraUp.xyz);
    float4 centre = ToClip(root);
    // Tufts under a pixel and a half tall fade rather than flicker.
    float pixels = height * projection.y * sizes.y * 0.5 / max(centre.w, 1e-3);
    float opacity = saturate(pixels / 1.5);
    float sway = sin(grassLook.w * 1.3 + tuft.color.w * kTau + dot(root.xz, float2(0.11, 0.07))) * 0.12 * height;
    static const float2 kCorners[4] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 1)};
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        float2 corner = kCorners[i];
        float up = lerp(-0.15, 1.0, corner.y) * height;
        float3 world = root + across * ((corner.x - 0.5) * width + sway * corner.y) + rise * up;
        float4 clip = ToClip(world);
        GrassFragment output;
        output.position = float4(clip.xy, 0.5 * clip.w, clip.w);
        output.color = float4(tuft.color.rgb, opacity);
        output.shape = float4(corner.x * width, up, height, tuft.color.w);
        output.extra = float4(clip.w, width, 0.0, 0.0);
        stream.Append(output);
    }
}

float4 GrassPixel(GrassFragment input) : SV_Target
{
    float along = input.shape.x, up = input.shape.y, height = input.shape.z, width = input.extra.y;
    // Ten blades across the tuft, each a tapering spike with its own height and lean; the tuft's ends are shorter.
    float blade = width / 10.0;
    float cell = floor(along / blade);
    float footprint = max(max(fwidth(along), fwidth(up)), 1e-4);
    uint seed = (uint)(input.shape.w * 16777216.0);
    float cover = 0.0;
    [unroll]
    for (int k = -1; k <= 1; ++k)
    {
        float c = cell + k;
        float3 r = Random3(seed, (uint)(c + 64.0));
        float edge = saturate((c + 0.5) * blade / width);
        float tall = height * lerp(0.45, 1.0, r.x) * sqrt(saturate(sin(edge * 3.14159)));
        float t = saturate(up / max(tall, 1e-3));
        float centre = (c + lerp(0.25, 0.75, r.y)) * blade + (r.z - 0.5) * blade * 2.0 * t * t;
        float halfWidth = blade * 0.5 * (1.0 - t);
        cover = max(cover, saturate((halfWidth - abs(along - centre)) / footprint + 0.5) * (up < tall ? 1.0 : 0.0));
    }
    // Blades under a pixel wide merge into their mean cover, thinning towards the tips.
    float rise = saturate(up / height);
    float mean = 0.6 * (1.0 - rise) * saturate(sin(saturate(along / width) * 3.14159) * 2.0);
    cover = lerp(cover, mean, saturate(footprint / blade - 0.5));
    // Drawn only where nothing nearer stands in front, softly so the roots grow out of the ground.
    float scene = DepthAt(input.position.xy / sizes.xy);
    float depth = input.extra.x;
    float visible = saturate((scene - depth) / (0.004 * depth + 0.15) + 0.5);
    // Shaded roots and sunlit tips over the ground colour, averaging to it, with a little yellow or green and a lighter
    // or darker shade per tuft.
    float vary = frac(input.shape.w * 7.13);
    float3 tint = lerp(float3(1.06, 1.0, 0.86), float3(0.94, 1.03, 1.0), vary) * lerp(0.9, 1.1, frac(input.shape.w * 3.7));
    float3 color = input.color.rgb * tint * lerp(0.78, 1.2, rise);
    return float4(color, cover * visible * input.color.a);
}
)" R"(
// Distant lights, after the far light sprites of Just Cause 3: each placed light of the world draws as a glowing point
// past the reach of the game's own light glow. A point keeps at least a pixel across like a real distant lamp, fades in
// at dusk and hides behind anything nearer.
cbuffer Lights : register(b1)
{
    float4 lightLook; // fade-in start and end in metres, strength, night from 0 to 1
};

struct LightPoint
{
    float4 position : POSITION0; // world position, radius in metres
    float4 color : COLOR0;       // diffuse colour times multiplier, seed
};

struct LightSprite
{
    float4 clip : POSITION0;  // clip position of the light
    float4 color : COLOR0;    // colour at the core, or 0 to hide the light
    float2 size : TEXCOORD0;  // core and halo radius in pixels
};

struct LightFragment
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float4 shape : TEXCOORD0; // offset from the centre in pixels, core and halo radius in pixels
};

LightSprite LightVertex(LightPoint input)
{
    LightSprite output = (LightSprite)0;
    float3 world = input.position.xyz;
    float distance = length(world - cameraOrigin.xyz);
    float fade = smoothstep(lightLook.x, lightLook.y, distance) * lightLook.w;
    float4 clip = ToClip(world);
    float2 ndc = clip.xy / max(clip.w, 1e-3);
    if (fade <= 0.0 || clip.w < 1.0 || any(abs(ndc) > 1.05))
        return output;
    // Five depth taps a pixel and a half apart give the share not hidden behind something nearer. A light sits inside
    // its lamp, so the fixture around it does not hide it.
    float2 uv = ndc * float2(0.5, -0.5) + 0.5;
    float2 texel = 1.5 / sizes.zw;
    float allowance = 1.5 + 0.01 * clip.w;
    static const float2 kTaps[5] = {float2(0, 0), float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1)};
    float seen = 0.0;
    [unroll]
    for (int i = 0; i < 5; ++i)
        seen += DepthAt(saturate(uv + kTaps[i] * texel)) + allowance >= clip.w ? 0.2 : 0.0;
    if (seen <= 0.0)
        return output;
    // The colour's hue at full brightness, dimmer for weak lights; bigger lights have bigger bulbs.
    float peak = max(input.color.r, max(input.color.g, input.color.b));
    float3 hue = input.color.rgb / max(peak, 1e-3);
    float power = lerp(0.45, 1.0, saturate(peak / 3.0));
    float bulb = 0.3 * clamp(sqrt(input.position.w / 8.0), 0.6, 1.6);
    float pixelsPerMetre = projection.y * sizes.y * 0.5 / clip.w;
    float core = max(bulb * pixelsPerMetre, 0.8);
    // A gentle loss over many kilometres; Height Fog adds the haze.
    float intensity = lightLook.z * fade * seen * power * lerp(1.0, 0.5, saturate(distance / 8000.0));
    output.clip = clip;
    output.color = float4(hue * intensity, 1.0);
    output.size = float2(core, core * 6.0 + 2.0);
    return output;
}

[maxvertexcount(4)]
void LightGeometry(point LightSprite input[1], inout TriangleStream<LightFragment> stream)
{
    LightSprite light = input[0];
    if (light.color.a <= 0.0)
        return;
    float halo = light.size.y;
    float2 toClip = 2.0 / sizes.xy * light.clip.w;
    static const float2 kCorners[4] = {float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1)};
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        float2 offset = kCorners[i] * halo;
        LightFragment output;
        output.position = float4(light.clip.xy + offset * toClip * float2(1, -1), 0.5 * light.clip.w, light.clip.w);
        output.color = light.color;
        output.shape = float4(offset, light.size);
        stream.Append(output);
    }
}

float4 LightPixel(LightFragment input) : SV_Target
{
    float r = length(input.shape.xy);
    float core = input.shape.z, halo = input.shape.w;
    float rim = saturate(1.0 - r / halo);
    float glow = exp2(-2.0 * r * r / (core * core)) + 0.07 * rim * rim;
    return float4(input.color.rgb * glow, 0.0);
}

// Far traffic from Living Panau: each vehicle draws as a small card in its paint by day and as headlight and tail light
// points at night, past the game's own traffic.
cbuffer Traffic : register(b1)
{
    float4 trafficLook; // night from 0 to 1, card strength from 0 to 1
};

struct FarVehicle
{
    float3 position : POSITION0; // road surface at the lane centre
    float3 forward : NORMAL0;    // unit direction of travel
    float2 motion : TEXCOORD0;   // speed in m/s, fade from 0 to 1
    uint2 look : TEXCOORD1;      // model hash, paint as 0x00RRGGBB
    uint4 flags : TEXCOORD2;     // kind, light bits, road class
    uint id : TEXCOORD3;
};

struct CardFragment
{
    float4 position : SV_Position;
    float4 color : COLOR0;    // paint, fade
    float4 shape : TEXCOORD0; // corner from -1 to 1, distance in metres
};

FarVehicle TrafficVertex(FarVehicle input)
{
    return input;
}

/// Length, width and height of a far vehicle in metres.
float3 VehicleSize(FarVehicle v)
{
    return v.flags.x == 1 ? float3(2.1, 0.8, 1.4) : float3(4.4, 1.8, 1.45);
}

float3 VehicleSide(float3 forward)
{
    float3 side = cross(float3(0, 1, 0), forward);
    return dot(side, side) > 1e-6 ? normalize(side) : float3(1, 0, 0);
}

[maxvertexcount(4)]
void TrafficCardGeometry(point FarVehicle input[1], inout TriangleStream<CardFragment> stream)
{
    FarVehicle v = input[0];
    float fade = v.motion.y * trafficLook.y;
    if (fade <= 0.0)
        return;
    float3 size = VehicleSize(v);
    float3 forward = normalize(v.forward);
    float4 clip = ToClip(v.position + float3(0, size.z * 0.5, 0));
    float2 ndc = clip.xy / max(clip.w, 1e-3);
    if (clip.w < 1.0 || any(abs(ndc) > 1.1))
        return;
    // The card spans the vehicle's outline seen from the camera, at least a pixel across.
    float across = 0.5 * (size.x * abs(dot(forward, cameraRight.xyz)) + size.y * abs(dot(VehicleSide(forward), cameraRight.xyz)));
    float pixelsPerMetre = projection.y * sizes.y * 0.5 / clip.w;
    float2 extent = max(float2(across, size.z * 0.5) * pixelsPerMetre, float2(0.75, 0.6));
    uint paint = v.look.y;
    float3 color = pow(float3((paint >> 16) & 255, (paint >> 8) & 255, paint & 255) / 255.0, 2.2);
    float2 toClip = 2.0 / sizes.xy * clip.w;
    static const float2 kCorners[4] = {float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1)};
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        CardFragment output;
        output.position = float4(clip.xy + kCorners[i] * extent * toClip, 0.5 * clip.w, clip.w);
        output.color = float4(color, fade);
        output.shape = float4(kCorners[i], clip.w, 0.0);
        stream.Append(output);
    }
}

float4 TrafficCardPixel(CardFragment input) : SV_Target
{
    float2 uv = input.position.xy / sizes.xy;
    float distance = input.shape.z;
    // Hidden behind anything nearer, allowing for the road the vehicle stands on.
    if (DepthAt(uv) + 2.0 + 0.01 * distance < distance)
        discard;
    float up = input.shape.y * 0.5 + 0.5;
    float across = abs(input.shape.x);
    // A body below, a narrower cabin of dark glass above and dark wheels at the bottom.
    if (up > 0.55 && (across > 0.72 || up > 0.95))
        discard;
    float3 surface = up < 0.12 ? float3(0.02, 0.02, 0.02) :
        up > 0.55 ? lerp(input.color.rgb, float3(0.04, 0.05, 0.06), 0.75) : input.color.rgb;
    // Lit like the ground behind it: the scene's brightness there sets the exposure.
    float ground = Luma(image.SampleLevel(linearClamp, uv, 0).rgb);
    return float4(surface * ground * 2.5, input.color.a);
}

[maxvertexcount(16)]
void TrafficLightGeometry(point FarVehicle input[1], inout TriangleStream<LightFragment> stream)
{
    FarVehicle v = input[0];
    float strength = v.motion.y * trafficLook.x * ((v.flags.y & 1) ? 1.0 : 0.0);
    if (strength <= 0.0)
        return;
    float3 size = VehicleSize(v);
    float3 forward = normalize(v.forward);
    float3 side = VehicleSide(forward);
    bool bike = v.flags.x == 1;
    // Headlights shine along the road; tail lights show from behind.
    float facing = dot(forward, normalize(cameraOrigin.xyz - v.position));
    float head = 0.15 + 1.6 * pow(saturate(facing), 3.0);
    float tail = 0.1 + 0.6 * saturate(-facing);
    float2 toClip = 2.0 / sizes.xy;
    static const float2 kCorners[4] = {float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1)};
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        bool front = i < 2;
        if (bike && (i & 1))
            continue;
        float sideways = bike ? 0.0 : ((i & 1) ? 0.36 : -0.36);
        float3 world = v.position + forward * size.x * (front ? 0.5 : -0.5) + side * size.y * sideways +
            float3(0, front ? 0.7 : 0.85, 0);
        float4 clip = ToClip(world);
        float2 ndc = clip.xy / max(clip.w, 1e-3);
        if (clip.w < 1.0 || any(abs(ndc) > 1.05) ||
            DepthAt(ndc * float2(0.5, -0.5) + 0.5) + 2.0 + 0.01 * clip.w < clip.w)
            continue;
        float pixelsPerMetre = projection.y * sizes.y * 0.5 / clip.w;
        float core = max(0.12 * pixelsPerMetre, 0.7);
        float2 extent = float2(core, core * 5.0 + 1.5);
        float distance = length(world - cameraOrigin.xyz);
        float3 color = (front ? float3(1.0, 0.9, 0.72) * head : float3(1.0, 0.06, 0.03) * tail) * strength *
            lerp(1.0, 0.5, saturate(distance / 8000.0));
        [unroll]
        for (int c = 0; c < 4; ++c)
        {
            float2 offset = kCorners[c] * extent.y;
            LightFragment output;
            output.position = float4(clip.xy + offset * toClip * clip.w * float2(1, -1), 0.5 * clip.w, clip.w);
            output.color = float4(color, 1.0);
            output.shape = float4(offset, extent);
            stream.Append(output);
        }
        stream.RestartStrip();
    }
}

// Temporal anti-aliasing: the game's projection jitters by a Halton (2, 3) offset each frame. Each pixel reprojects
// by object velocity or by camera motion at the nearest depth in a 3x3 neighbourhood, clips the history to the
// neighbourhood's colour spread in YCoCg (Salvi, "An Excursion in Temporal Supersampling", GDC 2016) and blends it in.
cbuffer Temporal : register(b4)
{
    float4 previousRight, previousUp, previousBack;
    float4 previousMove; // xyz: the camera's move since the last frame, w: 1 with history.
    float4 previousLens; // xy: last projection scale, z: resolved object motion available.
    float4 jitter;       // Current and previous jitter in texture coordinates.
};

Texture2D<float4> temporalHistory : register(t12);

float3 ToYCoCg(float3 c)
{
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 FromYCoCg(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

float4 TemporalMain(float4 position : SV_Position) : SV_Target
{
    int2 p = int2(position.xy);
    int2 last = int2(sizes.xy) - 1;
    float3 mean = 0, square = 0, current = 0;
    float nearest = 1e30;
    float2 nearestUv = position.xy / sizes.xy;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            int2 q = clamp(p + int2(x, y), 0, last);
            float3 c = ToYCoCg(image.Load(int3(q, 0)).rgb);
            if (x == 0 && y == 0)
                current = c;
            mean += c;
            square += c * c;
            float2 uv = (q + 0.5) / sizes.xy;
            float d = DepthAt(uv);
            if (d < nearest)
            {
                nearest = d;
                nearestUv = uv;
            }
        }
    }
    mean /= 9.0;
    float3 spread = sqrt(max(square / 9.0 - mean * mean, 0.0));
    float2 uv = nearestUv - jitter.xy;
    float3 offset = IsSky(nearest) ? ViewRay(uv) * cameraOrigin.w : ViewOffset(uv, nearest);
    float3 moved = offset + previousMove.xyz;
    float w = -dot(moved, previousBack.xyz);
    float2 ndc = float2(dot(moved, previousRight.xyz) * previousLens.x, dot(moved, previousUp.xyz) * previousLens.y) /
        max(w, 1e-4);
    float2 motion = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) - uv;
    if (previousLens.z > 0.5)
    {
        // JC2 stores previous UV minus current UV, scaled by 16 and biased by 0.5. The blue channel
        // encodes clip W in 100 m units. Ignore clears, clipped vectors and surfaces behind the visible one.
        float3 packed = historySample.Load(int3(p, 0)).xyz;
        float depth = DepthAt(position.xy / sizes.xy);
        if (all(packed > 0.0) && all(packed < 1.0) && abs(packed.z - depth * 0.01) <= 1.5 / 255.0)
        {
            float2 objectMotion = (packed.xy - 0.5) / 16.0 + jitter.xy - jitter.zw;
            // Half a UNORM step in either direction is indistinguishable from camera motion.
            float2 delta = abs(objectMotion - motion);
            if (any(delta > 0.51 / (255.0 * 16.0)))
                motion = objectMotion;
        }
    }
    float2 previousUv = position.xy / sizes.xy + motion;
    if (previousMove.w < 0.5 || w <= 0.0 || any(previousUv != saturate(previousUv)))
        return float4(FromYCoCg(current), 1.0);
    float3 past = ToYCoCg(temporalHistory.SampleLevel(linearClamp, previousUv, 0).rgb);
    float3 extent = spread + 1e-4;
    float3 away = (past - mean) / extent;
    float most = max(abs(away.x), max(abs(away.y), abs(away.z)));
    if (most > 1.0)
        past = mean + (past - mean) / most;
    // More of the current frame where the image moves fast, so motion stays sharp. Luma weights keep bright specks
    // from flickering.
    float alpha = lerp(0.08, 0.25, saturate(length(motion * sizes.xy) / 8.0));
    float a = alpha / (1.0 + current.x), b = (1.0 - alpha) / (1.0 + past.x);
    return float4(FromYCoCg((current * a + past * b) / (a + b)), 1.0);
}

float4 TemporalCopyMain(float4 position : SV_Position) : SV_Target
{
    return temporalHistory.Load(int3(position.xy, 0));
}
)";

// SMAA 1x after Jimenez et al., "SMAA: Enhanced Subpixel Morphological Antialiasing" (Eurographics 2012), MIT, vendored
// in third_party/smaa. Luma edges, then blending weights from the area and search textures, then neighbourhood blending.
constexpr char kSmaaPrefix[] = R"(
cbuffer SmaaMetrics : register(b3)
{
    float4 smaaMetrics;
};
#define SMAA_RT_METRICS smaaMetrics
#define SMAA_HLSL_4
#define SMAA_PRESET_HIGH
#define GAMMA_FOR_EDGE_DETECTION 1.0
float3 PositivePow(float3 base, float power)
{
    return pow(max(abs(base), 1e-30), power);
}
SamplerState LinearSampler : register(s0);
SamplerState PointSampler : register(s1);
)";

constexpr char kSmaaPasses[] = R"(
Texture2D colorTex : register(t0);
Texture2D edgesTex : register(t1);
Texture2D blendTex : register(t2);
Texture2D areaTex : register(t3);
Texture2D searchTex : register(t4);

float2 FullScreen(uint id, out float4 position)
{
    float2 uv = float2((id << 1) & 2, id & 2);
    position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return uv;
}

struct EdgeVertex
{
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
    float4 offset[3] : TEXCOORD1;
};

EdgeVertex SmaaEdgeVertex(uint id : SV_VertexID)
{
    EdgeVertex output;
    output.texcoord = FullScreen(id, output.position);
    SMAAEdgeDetectionVS(output.texcoord, output.offset);
    return output;
}

float2 SmaaEdgePixel(EdgeVertex input) : SV_Target
{
    return SMAALumaEdgeDetectionPS(input.texcoord, input.offset, colorTex);
}

struct WeightVertex
{
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
    float2 pixcoord : TEXCOORD1;
    float4 offset[3] : TEXCOORD2;
};

WeightVertex SmaaWeightVertex(uint id : SV_VertexID)
{
    WeightVertex output;
    output.texcoord = FullScreen(id, output.position);
    SMAABlendingWeightCalculationVS(output.texcoord, output.pixcoord, output.offset);
    return output;
}

float4 SmaaWeightPixel(WeightVertex input) : SV_Target
{
    return SMAABlendingWeightCalculationPS(input.texcoord, input.pixcoord, input.offset, edgesTex, areaTex, searchTex, 0);
}

struct BlendVertex
{
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
    float4 offset : TEXCOORD1;
};

BlendVertex SmaaBlendVertex(uint id : SV_VertexID)
{
    BlendVertex output;
    output.texcoord = FullScreen(id, output.position);
    SMAANeighborhoodBlendingVS(output.texcoord, output.offset);
    return output;
}

float4 SmaaBlendPixel(BlendVertex input) : SV_Target
{
    return SMAANeighborhoodBlendingPS(input.texcoord, input.offset, colorTex, blendTex);
}
)";

struct Target
{
    ComPtr<ID3D10Texture2D> texture;
    ComPtr<ID3D10RenderTargetView> target;
    ComPtr<ID3D10ShaderResourceView> view;
};

struct Resources
{
    ComPtr<ID3D10Device> device;
    ComPtr<ID3D10VertexShader> vertex;
    ComPtr<ID3D10VertexShader> particleVertex, grassVertex;
    ComPtr<ID3D10GeometryShader> grassGeometry;
    ComPtr<ID3D10PixelShader> grassPixel;
    ComPtr<ID3D10Buffer> grassConstants;
    ComPtr<ID3D10VertexShader> lightVertex;
    ComPtr<ID3D10GeometryShader> lightGeometry;
    ComPtr<ID3D10PixelShader> lightPixel;
    ComPtr<ID3D10InputLayout> lightLayout;
    ComPtr<ID3D10Buffer> lightConstants, lightPoints;
    UINT lightCount{};
    ComPtr<ID3D10VertexShader> trafficVertex;
    ComPtr<ID3D10GeometryShader> trafficCardGeometry, trafficLightGeometry;
    ComPtr<ID3D10PixelShader> trafficCardPixel, trafficLightPixel;
    ComPtr<ID3D10InputLayout> trafficLayout;
    ComPtr<ID3D10Buffer> trafficConstants, trafficPoints;
    UINT trafficCapacity{};
    // Per in-flight frame: disjoint and two timestamps around the grass draw, and its pipeline statistics.
    struct GrassTiming
    {
        ComPtr<ID3D10Query> disjoint, start, end, statistics;
        bool pending{};
    } grassTiming[4];
    unsigned grassTimingIndex{};
    ComPtr<ID3D10PixelShader> fxaa, sharpen, sky, history, fog, shaftMask, shaftBlur, shaftComposite, cloud,
        cloudComposite, bounceGather, bounce, particle, sheet, wet, shade, groundGather, grade, underwater, levels, coverPixel,
        coverSink, coverShift;
    ComPtr<ID3D10VertexShader> coverVertex;
    ComPtr<ID3D10BlendState> highest, sink;
    // The rain cover maps, the current one at coverIndex, and the current one's centre in metres.
    Target cover[2];
    unsigned coverIndex{};
    float coverCentre[2]{};
    bool coverStarted{};
    // SMAA: edge, weight and blend passes, the area and search lookup textures, the point sampler and the metrics.
    ComPtr<ID3D10VertexShader> smaaEdgeVertex, smaaWeightVertex, smaaBlendVertex;
    ComPtr<ID3D10PixelShader> smaaEdge, smaaWeight, smaaBlend;
    ComPtr<ID3D10ShaderResourceView> smaaArea, smaaSearch;
    ComPtr<ID3D10SamplerState> pointSampler;
    ComPtr<ID3D10Buffer> smaaMetrics;
    Target smaaEdges, smaaWeights;
    // TAA: the resolve and copy passes, the history pair with the current one at temporalIndex, the constants and the
    // last frame's camera.
    ComPtr<ID3D10PixelShader> temporal, temporalCopy;
    ComPtr<ID3D10Buffer> temporalConstants, temporalAtmosphere;
    Target temporalHistory[2];
    unsigned temporalIndex{};
    bool temporalValid{};
    int motionMode{-1};
    View previousView{};
    ComPtr<ID3D10PixelShader> focus, bokeh;
    ComPtr<ID3D10Buffer> lens;
    Target focusHistory[2];
    unsigned focusIndex{};
    std::chrono::steady_clock::time_point focusTime{};
    bool loggedBokeh{};
    ComPtr<ID3D10RasterizerState> raster;
    ComPtr<ID3D10SamplerState> sampler;
    ComPtr<ID3D10BlendState> blend, add, over, multiply;
    ComPtr<ID3D10Buffer> constants, precipitation, levelConstants;
    ComPtr<ID3D10StateBlock> state;
    ComPtr<ID3D10Texture2D> copy;
    ComPtr<ID3D10ShaderResourceView> view;
    D3D10_TEXTURE2D_DESC copyDesc{};
    Target skyAverage, horizon[2], shafts[2], clouds, bounceLight, groundAverage, ground[2];
    UINT bounceMips{};
    unsigned historyIndex{};
    unsigned groundIndex{};
};

SceneFilters filters{};
Resources* resources{};
std::atomic<float> levelBrightness{1.0f}, levelGamma{1.0f};
void (*frameCallback)(ID3D10Device*){};
LogLine log{};
BYTE* gameImage{};
std::atomic<bool> failed{};
std::atomic<float> fogAtCamera{};
std::atomic<bool> sceneRendered{};
std::atomic<unsigned> frames{};
bool loggedDepth{};
// Reasons the atmosphere skipped a frame, each logged once: bit 0 to 5 for ViewStatus values, bit 6 for no scene depth.
unsigned loggedWaits{};
// When a frame that still waits logs its reason again, once a minute.
ULONGLONG nextWaitLog{};
bool loggedView{};
bool loggedJitter{};
// The 3D image size, for the TAA jitter.
std::atomic<UINT> renderWidth{}, renderHeight{};
// True while TAA resolved the last 3D frame. The projection only jitters then, since an unresolved jitter shakes the image.
std::atomic<bool> temporalResolving{};
bool loggedResolveStop{};
// The camera at the last 3D frame, for the shadow caster count's still-camera frames.
float lastOrigin[3]{}, lastBack[3]{};
bool wasSubmerged{};
// The game's depth pass count at the last 3D frame, and whether that frame had fresh depth.
unsigned lastDepthDraws{};
bool depthWasCurrent{true};
ULONGLONG nextSkyLog{};
ULONGLONG nextLookLog{};

using RenderFn = void(__thiscall*)(void* self);
RenderFn scenePasses{};

void Write(const char* message)
{
    if (log)
        log(message);
}

bool Fail(const char* message)
{
    if (!failed.exchange(true))
        Write(message);
    return false;
}

// Compiled filter shaders by source, entry, profile and macros. The startup job fills it for the chosen settings and
// later setting changes add to it.
std::map<std::string, ComPtr<ID3DBlob>> compiledShaders;
std::mutex compiledLock;
// True while the startup job compiles the filter shaders.
std::atomic<bool> compilingFilters{};

bool CompileCached(const char* name, const char* source, size_t size, const D3D_SHADER_MACRO* macros, const char* entry,
    const char* profile, ID3DBlob** output)
{
    std::string key = std::string(name) + '|' + entry + '|' + profile;
    for (auto* macro = macros; macro && macro->Name; ++macro)
    {
        // Each quality macro affects just one entry point. Reuse the rest across live changes.
        if ((!std::strcmp(macro->Name, "BOKEH_TAPS") && std::strcmp(entry, "BokehMain")) ||
            (!std::strcmp(macro->Name, "CLOUD_STEPS") && std::strcmp(entry, "CloudMain")) ||
            (!std::strcmp(macro->Name, "STRENGTH") && std::strcmp(entry, "SharpenMain")) ||
            (!std::strcmp(macro->Name, "FXAA_HIGH") && std::strcmp(entry, "FxaaMain")))
            continue;
        key = key + '|' + macro->Name + '=' + macro->Definition;
    }
    {
        std::lock_guard<std::mutex> lock(compiledLock);
        if (const auto found = compiledShaders.find(key); found != compiledShaders.end())
        {
            *output = found->second.Get();
            (*output)->AddRef();
            return true;
        }
    }
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(shadercache::Compile(source, size, name, macros, entry, profile, &code, &errors)))
    {
        if (errors)
            Write(static_cast<const char*>(errors->GetBufferPointer()));
        return false;
    }
    std::lock_guard<std::mutex> lock(compiledLock);
    compiledShaders[key] = code;
    *output = code.Detach();
    return true;
}

bool Compile(const char* entry, const char* profile, const D3D_SHADER_MACRO* macros, ID3DBlob** output)
{
    return CompileCached("Scene", kShaders, sizeof(kShaders) - 1, macros, entry, profile, output);
}

bool CreatePixel(ID3D10Device* device, const char* entry, const D3D_SHADER_MACRO* macros, ID3D10PixelShader** shader)
{
    ComPtr<ID3DBlob> code;
    return Compile(entry, "ps_4_0", macros, &code) &&
        SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), shader));
}

/// <summary>Creates an immutable single-mip texture and its view from tightly packed rows.</summary>
bool CreateLookup(ID3D10Device* device, UINT width, UINT height, DXGI_FORMAT format, UINT pixelBytes, const void* data,
                  ID3D10ShaderResourceView** view)
{
    D3D10_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D10_USAGE_IMMUTABLE;
    desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    const D3D10_SUBRESOURCE_DATA initial{data, width * pixelBytes, 0};
    ComPtr<ID3D10Texture2D> texture;
    return SUCCEEDED(device->CreateTexture2D(&desc, &initial, &texture)) &&
        SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, view));
}

bool CreateSmaa(Resources& next, ID3D10Device* device)
{
    std::string source = kSmaaPrefix;
    source.append(reinterpret_cast<const char*>(kSmaaSource), sizeof(kSmaaSource));
    source += kSmaaPasses;
    const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& code) {
        return CompileCached("SMAA", source.data(), source.size(), nullptr, entry, profile, code.ReleaseAndGetAddressOf());
    };
    const auto vertex = [&](const char* entry, ID3D10VertexShader** shader) {
        ComPtr<ID3DBlob> code;
        return compile(entry, "vs_4_0", code) &&
            SUCCEEDED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), shader));
    };
    const auto pixel = [&](const char* entry, ID3D10PixelShader** shader) {
        ComPtr<ID3DBlob> code;
        return compile(entry, "ps_4_0", code) &&
            SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), shader));
    };
    D3D10_SAMPLER_DESC point{};
    point.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT;
    point.AddressU = point.AddressV = point.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    point.ComparisonFunc = D3D10_COMPARISON_NEVER;
    point.MaxLOD = D3D10_FLOAT32_MAX;
    D3D10_BUFFER_DESC metrics{};
    metrics.ByteWidth = 16;
    metrics.Usage = D3D10_USAGE_DYNAMIC;
    metrics.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    metrics.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    return vertex("SmaaEdgeVertex", &next.smaaEdgeVertex) && vertex("SmaaWeightVertex", &next.smaaWeightVertex) &&
        vertex("SmaaBlendVertex", &next.smaaBlendVertex) && pixel("SmaaEdgePixel", &next.smaaEdge) &&
        pixel("SmaaWeightPixel", &next.smaaWeight) && pixel("SmaaBlendPixel", &next.smaaBlend) &&
        CreateLookup(device, kSmaaAreaWidth, kSmaaAreaHeight, DXGI_FORMAT_R8G8_UNORM, 2, kSmaaArea, &next.smaaArea) &&
        CreateLookup(device, kSmaaSearchWidth, kSmaaSearchHeight, DXGI_FORMAT_R8_UNORM, 1, kSmaaSearch, &next.smaaSearch) &&
        SUCCEEDED(device->CreateSamplerState(&point, &next.pointSampler)) &&
        SUCCEEDED(device->CreateBuffer(&metrics, nullptr, &next.smaaMetrics));
}

bool CreateTarget(ID3D10Device* device, UINT width, UINT height, DXGI_FORMAT format, bool mips, Target& target)
{
    D3D10_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = mips ? 0 : 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D10_USAGE_DEFAULT;
    desc.BindFlags = D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE;
    desc.MiscFlags = mips ? D3D10_RESOURCE_MISC_GENERATE_MIPS : 0;
    target = {};
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target.texture)) &&
        SUCCEEDED(device->CreateRenderTargetView(target.texture.Get(), nullptr, &target.target)) &&
        SUCCEEDED(device->CreateShaderResourceView(target.texture.Get(), nullptr, &target.view));
}

bool CreateBlend(ID3D10Device* device, D3D10_BLEND source, D3D10_BLEND destination, ID3D10BlendState** state)
{
    D3D10_BLEND_DESC desc{};
    desc.BlendEnable[0] = TRUE;
    desc.SrcBlend = source;
    desc.DestBlend = destination;
    desc.BlendOp = D3D10_BLEND_OP_ADD;
    desc.SrcBlendAlpha = D3D10_BLEND_ZERO;
    desc.DestBlendAlpha = D3D10_BLEND_ONE;
    desc.BlendOpAlpha = D3D10_BLEND_OP_ADD;
    desc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_RED | D3D10_COLOR_WRITE_ENABLE_GREEN |
        D3D10_COLOR_WRITE_ENABLE_BLUE;
    return SUCCEEDED(device->CreateBlendState(&desc, state));
}

// The rain cover map: 512 cells of 0.5 m across, recentred once the camera is 32 m off centre. Cover sinks 0.1 m a
// second, so a deck 6 m up shelters the ground under it for a minute after it was last seen.
constexpr UINT kCoverCells = 512;
constexpr float kCoverCell = 0.5f, kCoverRecentre = 32.0f, kCoverSink = 0.1f;

bool CreateCover(Resources& next, ID3D10Device* device, const D3D_SHADER_MACRO* macros)
{
    ComPtr<ID3DBlob> code;
    D3D10_BLEND_DESC desc{};
    desc.BlendEnable[0] = TRUE;
    desc.SrcBlend = desc.DestBlend = desc.SrcBlendAlpha = desc.DestBlendAlpha = D3D10_BLEND_ONE;
    desc.BlendOp = desc.BlendOpAlpha = D3D10_BLEND_OP_MAX;
    desc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
    D3D10_BLEND_DESC sink = desc;
    sink.BlendOp = sink.BlendOpAlpha = D3D10_BLEND_OP_REV_SUBTRACT;
    return Compile("CoverVertex", "vs_4_0", macros, &code) &&
        SUCCEEDED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), &next.coverVertex)) &&
        CreatePixel(device, "CoverPixel", macros, &next.coverPixel) && CreatePixel(device, "CoverSinkMain", macros, &next.coverSink) &&
        CreatePixel(device, "CoverShiftMain", macros, &next.coverShift) &&
        SUCCEEDED(device->CreateBlendState(&desc, &next.highest)) && SUCCEEDED(device->CreateBlendState(&sink, &next.sink)) &&
        CreateTarget(device, kCoverCells, kCoverCells, DXGI_FORMAT_R32_FLOAT, false, next.cover[0]) &&
        CreateTarget(device, kCoverCells, kCoverCells, DXGI_FORMAT_R32_FLOAT, false, next.cover[1]);
}

bool CreateGrass(Resources& next, ID3D10Device* device, const D3D_SHADER_MACRO* macros)
{
    ComPtr<ID3DBlob> vertexCode, geometryCode;
    D3D10_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(GrassConstants);
    constants.Usage = D3D10_USAGE_DYNAMIC;
    constants.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    if (!Compile("GrassVertex", "vs_4_0", macros, &vertexCode) ||
        FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &next.grassVertex)) ||
        !Compile("GrassGeometry", "gs_4_0", macros, &geometryCode) ||
        FAILED(device->CreateGeometryShader(geometryCode->GetBufferPointer(), geometryCode->GetBufferSize(),
            &next.grassGeometry)) ||
        !CreatePixel(device, "GrassPixel", macros, &next.grassPixel) ||
        FAILED(device->CreateBuffer(&constants, nullptr, &next.grassConstants)) ||
        (!next.blend && !CreateBlend(device, D3D10_BLEND_SRC_ALPHA, D3D10_BLEND_INV_SRC_ALPHA, &next.blend)))
        return false;
    for (auto& timing : next.grassTiming)
    {
        const D3D10_QUERY_DESC disjoint{D3D10_QUERY_TIMESTAMP_DISJOINT, 0}, stamp{D3D10_QUERY_TIMESTAMP, 0},
            statistics{D3D10_QUERY_PIPELINE_STATISTICS, 0};
        device->CreateQuery(&disjoint, &timing.disjoint);
        device->CreateQuery(&stamp, &timing.start);
        device->CreateQuery(&stamp, &timing.end);
        device->CreateQuery(&statistics, &timing.statistics);
    }
    return true;
}

bool CreateLights(Resources& next, ID3D10Device* device, const D3D_SHADER_MACRO* macros)
{
    ComPtr<ID3DBlob> vertexCode, geometryCode;
    D3D10_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(LightConstants);
    constants.Usage = D3D10_USAGE_DYNAMIC;
    constants.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    const D3D10_INPUT_ELEMENT_DESC layout[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0}};
    return Compile("LightVertex", "vs_4_0", macros, &vertexCode) &&
        SUCCEEDED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &next.lightVertex)) &&
        SUCCEEDED(device->CreateInputLayout(layout, 2, vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(),
            &next.lightLayout)) &&
        Compile("LightGeometry", "gs_4_0", macros, &geometryCode) &&
        SUCCEEDED(device->CreateGeometryShader(geometryCode->GetBufferPointer(), geometryCode->GetBufferSize(),
            &next.lightGeometry)) &&
        CreatePixel(device, "LightPixel", macros, &next.lightPixel) &&
        SUCCEEDED(device->CreateBuffer(&constants, nullptr, &next.lightConstants)) &&
        (next.add || CreateBlend(device, D3D10_BLEND_ONE, D3D10_BLEND_ONE, &next.add));
}

bool CreateTraffic(Resources& next, ID3D10Device* device, const D3D_SHADER_MACRO* macros)
{
    ComPtr<ID3DBlob> vertexCode, cardCode, lightCode;
    D3D10_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(TrafficConstants);
    constants.Usage = D3D10_USAGE_DYNAMIC;
    constants.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    const D3D10_INPUT_ELEMENT_DESC layout[]{
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_UINT, 0, 32, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UINT, 0, 40, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32_UINT, 0, 44, D3D10_INPUT_PER_VERTEX_DATA, 0}};
    static_assert(sizeof(LpFarVehicleV1) == 48, "far vehicle layout");
    return Compile("TrafficVertex", "vs_4_0", macros, &vertexCode) &&
        SUCCEEDED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &next.trafficVertex)) &&
        SUCCEEDED(device->CreateInputLayout(layout, static_cast<UINT>(std::size(layout)), vertexCode->GetBufferPointer(),
            vertexCode->GetBufferSize(), &next.trafficLayout)) &&
        Compile("TrafficCardGeometry", "gs_4_0", macros, &cardCode) &&
        SUCCEEDED(device->CreateGeometryShader(cardCode->GetBufferPointer(), cardCode->GetBufferSize(),
            &next.trafficCardGeometry)) &&
        Compile("TrafficLightGeometry", "gs_4_0", macros, &lightCode) &&
        SUCCEEDED(device->CreateGeometryShader(lightCode->GetBufferPointer(), lightCode->GetBufferSize(),
            &next.trafficLightGeometry)) &&
        CreatePixel(device, "TrafficCardPixel", macros, &next.trafficCardPixel) &&
        CreatePixel(device, "LightPixel", macros, &next.trafficLightPixel) &&
        SUCCEEDED(device->CreateBuffer(&constants, nullptr, &next.trafficConstants)) &&
        (next.add || CreateBlend(device, D3D10_BLEND_ONE, D3D10_BLEND_ONE, &next.add)) &&
        (next.blend || CreateBlend(device, D3D10_BLEND_SRC_ALPHA, D3D10_BLEND_INV_SRC_ALPHA, &next.blend));
}

/// <summary>The CAS strength to draw: the Sharpening setting, at least 0.35 under TAA to restore its softness.</summary>
float Sharpening(const SceneFilters& selection)
{
    return selection.antiAliasing == 4 ? std::max(selection.sharpening, 0.35f) : selection.sharpening;
}

bool Initialize(Resources& next, ID3D10Device* device, const SceneFilters& selection)
{
    char strength[16];
    std::snprintf(strength, sizeof(strength), "%.3f", Sharpening(selection));
    char lastMip[8];
    std::snprintf(lastMip, sizeof(lastMip), "%u", kSkyLastMip);
    // Cloud Quality 1 and 2 march 16 and 24 steps at quarter size, 3 marches 32 at half size.
    const char* const cloudSteps = selection.cloudQuality >= 3 ? "32" : selection.cloudQuality == 2 ? "24" : "16";
    const D3D_SHADER_MACRO macros[] = {{"STRENGTH", strength}, {"FXAA_HIGH", selection.antiAliasing > 1 ? "1" : "0"},
        {"SKY_LAST_MIP", lastMip}, {"CLOUD_STEPS", cloudSteps}, {"BOKEH_TAPS", selection.bokeh == 2 ? "24" : "12"},
        {nullptr, nullptr}};
    ComPtr<ID3DBlob> vertexCode;
    D3D10_RASTERIZER_DESC raster{};
    raster.FillMode = D3D10_FILL_SOLID;
    raster.CullMode = D3D10_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D10_SAMPLER_DESC sampler{};
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
    sampler.MaxLOD = D3D10_FLOAT32_MAX;
    D3D10_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(AtmosphereConstants);
    constants.Usage = D3D10_USAGE_DYNAMIC;
    constants.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
    D3D10_STATE_BLOCK_MASK mask{};
    const bool fog = selection.fog > 0 || selection.clouds > 0 || selection.precipitation > 0 || selection.cloudShadows ||
        selection.skyAmbient || selection.weatherGrade, shafts = selection.sunShafts > 0;
    ComPtr<ID3DBlob> particleCode;
    D3D10_BUFFER_DESC particleConstants = constants, levelConstants = constants, temporalConstants = constants;
    temporalConstants.ByteWidth = sizeof(TemporalConstants);
    levelConstants.ByteWidth = 16;
    particleConstants.ByteWidth = sizeof(PrecipitationConstants);
    if (!Compile("VertexMain", "vs_4_0", macros, &vertexCode) ||
        FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), &next.vertex)) ||
        ((selection.antiAliasing == 1 || selection.antiAliasing == 2) && !CreatePixel(device, "FxaaMain", macros, &next.fxaa)) ||
        (selection.antiAliasing == 3 && !CreateSmaa(next, device)) ||
        (Sharpening(selection) > 0.0f && !CreatePixel(device, "SharpenMain", macros, &next.sharpen)) ||
        (selection.bokeh && (!CreatePixel(device, "FocusMain", macros, &next.focus) ||
            !CreatePixel(device, "BokehMain", macros, &next.bokeh) ||
            !CreateTarget(device, 1, 1, DXGI_FORMAT_R32_FLOAT, false, next.focusHistory[0]) ||
            !CreateTarget(device, 1, 1, DXGI_FORMAT_R32_FLOAT, false, next.focusHistory[1]) ||
            FAILED(device->CreateBuffer(&levelConstants, nullptr, &next.lens)))) ||
        (selection.antiAliasing == 4 && (!CreatePixel(device, "TemporalMain", macros, &next.temporal) ||
            !CreatePixel(device, "TemporalCopyMain", macros, &next.temporalCopy) ||
            FAILED(device->CreateBuffer(&temporalConstants, nullptr, &next.temporalConstants)) ||
            FAILED(device->CreateBuffer(&constants, nullptr, &next.temporalAtmosphere)))) ||
        (selection.levels && (!CreatePixel(device, "LevelsMain", macros, &next.levels) ||
            FAILED(device->CreateBuffer(&levelConstants, nullptr, &next.levelConstants)))) ||
        (fog && (!CreatePixel(device, "SkyMain", macros, &next.sky) ||
                 !CreatePixel(device, "HistoryMain", macros, &next.history) ||
                 (selection.fog > 0 && !CreatePixel(device, "FogMain", macros, &next.fog)) ||
                 !CreateBlend(device, D3D10_BLEND_SRC_ALPHA, D3D10_BLEND_INV_SRC_ALPHA, &next.blend) ||
                 !CreateTarget(device, kSkyWidth, kSkyHeight, DXGI_FORMAT_R16G16B16A16_FLOAT, true, next.skyAverage) ||
                 !CreateTarget(device, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, false, next.horizon[0]) ||
                 !CreateTarget(device, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, false, next.horizon[1]))) ||
        (shafts && (!CreatePixel(device, "ShaftMaskMain", macros, &next.shaftMask) ||
                    !CreatePixel(device, "ShaftBlurMain", macros, &next.shaftBlur) ||
                    !CreatePixel(device, "ShaftCompositeMain", macros, &next.shaftComposite) ||
                    !CreateBlend(device, D3D10_BLEND_ONE, D3D10_BLEND_ONE, &next.add))) ||
        (selection.clouds > 0 && (!CreatePixel(device, "CloudMain", macros, &next.cloud) ||
                                !CreatePixel(device, "CloudCompositeMain", macros, &next.cloudComposite) ||
                                !CreateBlend(device, D3D10_BLEND_ONE, D3D10_BLEND_SRC_ALPHA, &next.over))) ||
        (selection.bounce > 0 && (!CreatePixel(device, "BounceGatherMain", macros, &next.bounceGather) ||
                                !CreatePixel(device, "BounceMain", macros, &next.bounce) ||
                                (!next.add && !CreateBlend(device, D3D10_BLEND_ONE, D3D10_BLEND_ONE, &next.add)))) ||
        ((selection.cloudShadows || selection.skyAmbient) && (!CreatePixel(device, "ShadeMain", macros, &next.shade) ||
            !CreateBlend(device, D3D10_BLEND_ZERO, D3D10_BLEND_SRC_COLOR, &next.multiply))) ||
        (selection.weatherGrade && (!CreatePixel(device, "GroundMain", macros, &next.groundGather) ||
            !CreatePixel(device, "GradeMain", macros, &next.grade) ||
            !CreateTarget(device, kSkyWidth, kSkyHeight, DXGI_FORMAT_R16G16B16A16_FLOAT, true, next.groundAverage) ||
            !CreateTarget(device, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, false, next.ground[0]) ||
            !CreateTarget(device, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, false, next.ground[1]))) ||
        (selection.precipitation > 0 &&
            (!Compile("ParticleVertex", "vs_4_0", macros, &particleCode) ||
             FAILED(device->CreateVertexShader(particleCode->GetBufferPointer(), particleCode->GetBufferSize(),
                 &next.particleVertex)) ||
             !CreatePixel(device, "ParticlePixel", macros, &next.particle) ||
             !CreatePixel(device, "SheetMain", macros, &next.sheet) ||
             !CreatePixel(device, "WetMain", macros, &next.wet) || !CreateCover(next, device, macros) ||
             FAILED(device->CreateBuffer(&particleConstants, nullptr, &next.precipitation)))) ||
        (selection.underwater && !CreatePixel(device, "UnderwaterMain", macros, &next.underwater)) ||
        (selection.distantGrass > 0 && !CreateGrass(next, device, macros)) ||
        (selection.distantLights > 0 && !CreateLights(next, device, macros)) ||
        (selection.farTraffic && !CreateTraffic(next, device, macros)) ||
        (selection.Atmosphere() && FAILED(device->CreateBuffer(&constants, nullptr, &next.constants))) ||
        FAILED(device->CreateRasterizerState(&raster, &next.raster)) ||
        FAILED(device->CreateSamplerState(&sampler, &next.sampler)) || FAILED(D3D10StateBlockMaskEnableAll(&mask)) ||
        FAILED(D3D10CreateStateBlock(device, &mask, &next.state)))
        return false;
    if (next.sky)
    {
        const float clear[4]{};
        device->ClearRenderTargetView(next.horizon[0].target.Get(), clear);
        device->ClearRenderTargetView(next.horizon[1].target.Get(), clear);
    }
    if (next.grade)
    {
        const float clear[4]{};
        device->ClearRenderTargetView(next.ground[0].target.Get(), clear);
        device->ClearRenderTargetView(next.ground[1].target.Get(), clear);
    }
    next.device = device;
    return true;
}

/// <summary>The volumetric clouds' size against the screen: a half for Cloud Quality 3, a quarter below.</summary>
UINT CloudDivisor()
{
    return filters.cloudQuality >= 3 ? 2u : 4u;
}

bool PrepareCopy(Resources& current, const D3D10_TEXTURE2D_DESC& back)
{
    auto& desc = current.copyDesc;
    if (current.copy && desc.Width == back.Width && desc.Height == back.Height && desc.Format == back.Format)
        return true;
    current.view.Reset();
    current.copy.Reset();
    for (auto& target : current.shafts)
        target = {};
    current.clouds = {};
    current.bounceLight = {};
    current.smaaEdges = current.smaaWeights = {};
    current.temporalHistory[0] = current.temporalHistory[1] = {};
    current.temporalValid = false;
    current.focusTime = {};
    desc = {};
    desc.Width = back.Width;
    desc.Height = back.Height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = back.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D10_USAGE_DEFAULT;
    desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    char line[128];
    std::snprintf(line, sizeof(line), "Filtering a %ux%u back buffer before the HUD, format %d, %u samples.", back.Width,
        back.Height, static_cast<int>(back.Format), back.SampleDesc.Count);
    Write(line);
    const UINT halfWidth = std::max(back.Width / 2, 1u), halfHeight = std::max(back.Height / 2, 1u);
    if (FAILED(current.device->CreateTexture2D(&desc, nullptr, &current.copy)) ||
        FAILED(current.device->CreateShaderResourceView(current.copy.Get(), nullptr, &current.view)) ||
        (current.shaftMask && (!CreateTarget(current.device.Get(), halfWidth, halfHeight, DXGI_FORMAT_R16_FLOAT, false,
                                   current.shafts[0]) ||
                               !CreateTarget(current.device.Get(), halfWidth, halfHeight, DXGI_FORMAT_R16_FLOAT, false,
                                   current.shafts[1]))) ||
        (current.cloud && !CreateTarget(current.device.Get(), std::max(back.Width / CloudDivisor(), 1u),
                              std::max(back.Height / CloudDivisor(), 1u),
                              DXGI_FORMAT_R16G16B16A16_FLOAT, false, current.clouds)) ||
        (current.bounce && !CreateTarget(current.device.Get(), std::max(back.Width / 4, 1u), std::max(back.Height / 4, 1u),
                               DXGI_FORMAT_R16G16B16A16_FLOAT, true, current.bounceLight)) ||
        (current.temporal && (!CreateTarget(current.device.Get(), back.Width, back.Height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  false, current.temporalHistory[0]) ||
                              !CreateTarget(current.device.Get(), back.Width, back.Height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  false, current.temporalHistory[1]))) ||
        (current.smaaEdge && (!CreateTarget(current.device.Get(), back.Width, back.Height, DXGI_FORMAT_R8G8_UNORM, false,
                                  current.smaaEdges) ||
                              !CreateTarget(current.device.Get(), back.Width, back.Height, DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                  current.smaaWeights))))
    {
        current.copy.Reset();
        current.view.Reset();
        return false;
    }
    return true;
}

void CopyBack(Resources& current, ID3D10Texture2D* back, const D3D10_TEXTURE2D_DESC& backDesc)
{
    if (backDesc.SampleDesc.Count > 1)
        current.device->ResolveSubresource(current.copy.Get(), 0, back, 0, backDesc.Format);
    else
        current.device->CopyResource(current.copy.Get(), back);
}

void Apply(Resources& current, ID3D10PixelShader* shader, ID3D10Texture2D* back, const D3D10_TEXTURE2D_DESC& backDesc)
{
    auto* device = current.device.Get();
    CopyBack(current, back, backDesc);
    const auto srv = current.view.Get();
    device->PSSetShader(shader);
    device->PSSetShaderResources(0, 1, &srv);
    device->Draw(3, 0);
    ID3D10ShaderResourceView* const noView{};
    device->PSSetShaderResources(0, 1, &noView);
}

void SetConstants(Resources& current, const AtmosphereConstants& constants)
{
    void* data{};
    if (SUCCEEDED(current.constants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, &constants, sizeof(constants));
        current.constants->Unmap();
    }
}

/// <summary>Draws one full-screen pass into a target with the given inputs bound from t0.</summary>
void Pass(ID3D10Device* device, ID3D10PixelShader* shader, ID3D10RenderTargetView* target, UINT width, UINT height,
          ID3D10BlendState* blend, std::initializer_list<ID3D10ShaderResourceView*> inputs)
{
    ID3D10ShaderResourceView* views[8]{};
    std::copy(inputs.begin(), inputs.end(), views);
    D3D10_VIEWPORT viewport{0, 0, width, height, 0.0f, 1.0f};
    device->OMSetRenderTargets(1, &target, nullptr);
    device->OMSetBlendState(blend, nullptr, ~0u);
    device->RSSetViewports(1, &viewport);
    device->PSSetShader(shader);
    device->PSSetShaderResources(0, static_cast<UINT>(std::size(views)), views);
    device->Draw(3, 0);
    ID3D10ShaderResourceView* const none[8]{};
    device->PSSetShaderResources(0, static_cast<UINT>(std::size(none)), none);
}

void LogDepth(ID3D10Device* device, const View& view, const AtmosphereConstants& constants)
{
    ComPtr<ID3D10Resource> resource;
    ComPtr<ID3D10Texture2D> texture, staging;
    view.depth->GetResource(&resource);
    if (!resource || FAILED(resource.As(&texture)))
    {
        Write("The scene depth is not a 2D texture.");
        return;
    }
    D3D10_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    D3D10_TEXTURE2D_DESC one{};
    one.Width = one.Height = one.MipLevels = one.ArraySize = 1;
    one.Format = desc.Format;
    one.SampleDesc.Count = 1;
    one.Usage = D3D10_USAGE_STAGING;
    one.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    float centre = -1.0f;
    const D3D10_BOX box{desc.Width / 2, desc.Height / 2, 0, desc.Width / 2 + 1, desc.Height / 2 + 1, 1};
    D3D10_MAPPED_TEXTURE2D mapped{};
    if (desc.Format == DXGI_FORMAT_R32_FLOAT && desc.SampleDesc.Count == 1 &&
        SUCCEEDED(device->CreateTexture2D(&one, nullptr, &staging)))
    {
        device->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
        if (SUCCEEDED(staging->Map(0, D3D10_MAP_READ, 0, &mapped)))
        {
            centre = *static_cast<const float*>(mapped.pData);
            staging->Unmap(0);
        }
    }
    char line[320];
    std::snprintf(line, sizeof(line),
        "Drawing the atmosphere. Scene depth %ux%u, format %d. Projection near %.2f m, far %.0f m, sky from %.0f m. "
        "%.1f m at the screen centre. Camera at %.1f, %.1f, %.1f.",
        desc.Width, desc.Height, static_cast<int>(desc.Format), std::fabs(ViewDepth(view.projection, 0.0f)),
        std::fabs(ViewDepth(view.projection, 1.0f)), constants.origin[3], centre, view.origin[0], view.origin[1],
        view.origin[2]);
    Write(line);
}

void LogSky(const View& view, const AtmosphereConstants& constants)
{
    char line[320];
    std::snprintf(line, sizeof(line),
        "Sun direction %.3f, %.3f, %.3f, colour %.2f, %.2f, %.2f, visibility %.2f, on screen at %.2f, %.2f weight %.2f. "
        "Precipitation %.3f, snow share %.2f.",
        view.sun[0], view.sun[1], view.sun[2], view.sunColor[0], view.sunColor[1], view.sunColor[2], constants.sun[3],
        constants.sunScreen[0], constants.sunScreen[1], constants.sunScreen[2], view.precipitation, view.precipitationMix);
    Write(line);
}

float cloudClock = -1.0f;

/// <summary>One kind of precipitation particle and the box of air around the camera it fills.</summary>
/// <remarks>
/// Sizes and the box are in metres, density in particles per cubic metre at full intensity, speeds in m/s and the
/// shutter in seconds. windShare is the share of the wind speed the particles drift with. lift raises the box centre
/// above the camera as a share of its height.
/// </remarks>
struct ParticleKind
{
    const char* name;
    float halfWidth, height, lift, density, fall, windShare, size, opacity, shutter, turbulence;
    float albedo[3];
};

// Rain, snow, dust motes, blowing dust streaks and splashes, in the order of the shader's kinds. Splashes use the
// density as candidate spots per frame per unit of rain and the shutter as their life.
constexpr ParticleKind kKinds[] = {
    {"rain drops", 18.0f, 22.0f, 0.25f, 0.5f, 9.0f, 0.6f, 0.004f, 0.5f, 0.05f, 0.0f, {1.0f, 1.0f, 1.0f}},
    {"snowflakes", 22.0f, 18.0f, 0.2f, 0.4f, 1.0f, 0.8f, 0.012f, 0.9f, 0.006f, 0.35f, {0.95f, 0.97f, 1.0f}},
    {"dust motes", 12.0f, 8.0f, 0.1f, 3.0f, 0.3f, 1.0f, 0.0015f, 0.7f, 0.03f, 0.15f, {0.80f, 0.63f, 0.43f}},
    {"dust streaks", 25.0f, 4.0f, -0.3f, 0.05f, 0.1f, 1.25f, 0.02f, 0.1f, 0.18f, 0.4f, {0.80f, 0.63f, 0.43f}},
    {"splashes", 0.0f, 0.0f, 0.0f, 2500.0f, 0.0f, 0.0f, 0.06f, 0.3f, 0.2f, 0.0f, {1.0f, 1.0f, 1.0f}},
};
constexpr float kSplash = 4.0f;
// Sheet fall offsets wrap at this many metres, a few minutes of fall.
constexpr double kSheetPeriod = 4096.0;

struct PrecipitationState
{
    double drift[std::size(kKinds)][3]{};
    double sheets[3]{};
    float wetness{};
    ULONGLONG tick{};
    float origin[3]{};
    ULONGLONG nextLog{};
    bool started{};
};
PrecipitationState precipitationState;
// Set by an instant atmosphere change: the ground takes its wet or dry state at once on the next frame.
std::atomic<bool> snapWetness{}, snapSea{};

double Wrapped(double value, double period)
{
    const double wrapped = std::fmod(value, period);
    return wrapped < 0.0 ? wrapped + period : wrapped;
}

/// <summary>Draws rain, snow and blowing dust over the scene, lit by the horizon sky and the sun.</summary>
/// <remarks>
/// Advances the particle drift by the time since the last frame. The camera's own motion streaks the particles.
/// </remarks>
/// <summary>Carries the rain cover map to a new centre once the camera is off it, sinks it by the frame's share, and
/// raises each cell to the highest surface the scene depth shows over it.</summary>
void UpdateCover(Resources& current, const View& view, float seconds)
{
    const auto set = [&](const PrecipitationConstants& constants) {
        void* data{};
        if (SUCCEEDED(current.precipitation->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
        {
            std::memcpy(data, &constants, sizeof(constants));
            current.precipitation->Unmap();
        }
    };
    auto* device = current.device.Get();
    const D3D10_VIEWPORT viewport{0, 0, kCoverCells, kCoverCells, 0.0f, 1.0f};
    device->RSSetViewports(1, &viewport);
    const float snapped[2]{std::round(view.origin[0] / kCoverRecentre) * kCoverRecentre,
        std::round(view.origin[2] / kCoverRecentre) * kCoverRecentre};
    PrecipitationConstants constants{};
    if (!current.coverStarted)
    {
        const float empty[4]{-10000.0f, -10000.0f, -10000.0f, -10000.0f};
        device->ClearRenderTargetView(current.cover[current.coverIndex].target.Get(), empty);
        current.coverCentre[0] = snapped[0], current.coverCentre[1] = snapped[1];
        current.coverStarted = true;
    }
    else if (snapped[0] != current.coverCentre[0] || snapped[1] != current.coverCentre[1])
    {
        constants = {{}, {}, {}, {snapped[0], snapped[1], kCoverCell, static_cast<float>(kCoverCells)},
            {0.0f, current.coverCentre[0], current.coverCentre[1], 0.0f}, {}};
        set(constants);
        const unsigned next = current.coverIndex ^ 1u;
        ID3D10ShaderResourceView* const previous = current.cover[current.coverIndex].view.Get();
        device->PSSetShaderResources(9, 1, &previous);
        ID3D10RenderTargetView* const target = current.cover[next].target.Get();
        device->OMSetRenderTargets(1, &target, nullptr);
        device->OMSetBlendState(nullptr, nullptr, ~0u);
        device->PSSetShader(current.coverShift.Get());
        device->Draw(3, 0);
        ID3D10ShaderResourceView* const none = nullptr;
        device->PSSetShaderResources(9, 1, &none);
        current.coverIndex = next;
        current.coverCentre[0] = snapped[0], current.coverCentre[1] = snapped[1];
    }
    constants = {{}, {}, {}, {current.coverCentre[0], current.coverCentre[1], kCoverCell, static_cast<float>(kCoverCells)},
        {seconds * kCoverSink, 0.0f, 0.0f, 0.0f}, {}};
    set(constants);
    ID3D10RenderTargetView* const target = current.cover[current.coverIndex].target.Get();
    device->OMSetRenderTargets(1, &target, nullptr);
    device->OMSetBlendState(current.sink.Get(), nullptr, ~0u);
    device->PSSetShader(current.coverSink.Get());
    device->Draw(3, 0);
    ID3D10Resource* resource{};
    view.depth->GetResource(&resource);
    D3D10_TEXTURE2D_DESC depthDesc{};
    if (resource)
    {
        static_cast<ID3D10Texture2D*>(resource)->GetDesc(&depthDesc);
        resource->Release();
    }
    device->OMSetBlendState(current.highest.Get(), nullptr, ~0u);
    device->VSSetShaderResources(1, 1, &view.depth);
    device->VSSetShader(current.coverVertex.Get());
    device->PSSetShader(current.coverPixel.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    device->Draw(((depthDesc.Width + 3) / 4) * ((depthDesc.Height + 3) / 4), 0);
    ID3D10ShaderResourceView* const none = nullptr;
    device->VSSetShaderResources(1, 1, &none);
    device->VSSetShader(current.vertex.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->OMSetBlendState(nullptr, nullptr, ~0u);
    // Unbound, so the map can be read next.
    device->OMSetRenderTargets(0, nullptr, nullptr);
}

void DrawPrecipitation(Resources& current, const View& view, ID3D10RenderTargetView* back, ID3D10Texture2D* backTexture, const D3D10_TEXTURE2D_DESC& backDesc,
    ID3D10ShaderResourceView* horizon)
{
    auto& state = precipitationState;
    const auto weather = CurrentWeather(gameImage);
    // The blended weather eases towards dry without reaching it.
    const float total = weather.precipitation < 0.002f ? 0.0f : std::min(weather.precipitation, 1.0f);
    const float snow = total * weather.snowShare, dust = total * weather.dustShare;
    const float rain = std::max(total - snow - dust, 0.0f);
    const float intensity[] = {rain, snow, dust, dust, rain};
    const ULONGLONG now = GetTickCount64();
    const float seconds = state.tick ? std::min(static_cast<float>(now - state.tick) / 1000.0f, 0.1f) : 0.0f;
    float camera[3]{};
    for (int i = 0; i < 3; ++i)
        camera[i] = seconds > 0.0f ? (view.origin[i] - state.origin[i]) / seconds : 0.0f;
    // A jump of more than 150 m/s is a teleport, not motion to streak.
    if (std::hypot(camera[0], camera[1], camera[2]) > 150.0f)
        camera[0] = camera[1] = camera[2] = 0.0f;
    state.tick = now;
    std::copy(view.origin, view.origin + 3, state.origin);
    const float wind[2]{weather.windDirection[0] * weather.windSpeed, weather.windDirection[1] * weather.windSpeed};
    const float clock = cloudClock >= 0.0f ? std::fmod(cloudClock, 256.0f) : static_cast<float>(now % 256000ull) / 1000.0f;
    for (size_t k = 0; k < std::size(kKinds); ++k)
    {
        const auto& kind = kKinds[k];
        const double velocity[3]{wind[0] * kind.windShare, -kind.fall, wind[1] * kind.windShare};
        const double extent[3]{2.0 * kind.halfWidth, kind.height, 2.0 * kind.halfWidth};
        for (int i = 0; i < 3; ++i)
            state.drift[k][i] = extent[i] > 0.0 ? Wrapped(state.drift[k][i] + velocity[i] * seconds, extent[i]) : 0.0;
    }
    // A sheet's pattern sits at height minus its offset, so a growing offset carries the streaks down.
    state.sheets[0] = Wrapped(state.sheets[0] + kKinds[0].fall * seconds, kSheetPeriod);
    state.sheets[1] = Wrapped(state.sheets[1] + kKinds[1].fall * seconds, kSheetPeriod);
    state.sheets[2] = Wrapped(state.sheets[2] + weather.windSpeed * seconds, kSheetPeriod);
    // Ground soaks through over about 45 s of heavy rain and dries over 3 minutes.
    state.wetness = snapWetness.exchange(false) ? (rain > 0.05f ? 1.0f : 0.0f) :
        std::clamp(state.wetness + seconds * (rain > 0.05f ? rain / 45.0f : -1.0f / 180.0f), 0.0f, 1.0f);
    if (total <= 0.0f)
        state.started = false;
    if (total <= 0.0f && state.wetness <= 0.0f)
        return;
    auto* device = current.device.Get();
    const float pixelsPerMetre = view.projection[5] * static_cast<float>(backDesc.Height) * 0.5f;
    UINT counts[std::size(kKinds)]{};
    for (size_t k = 0; k < std::size(kKinds); ++k)
    {
        const auto& kind = kKinds[k];
        const float volume = kind.halfWidth > 0.0f ? 4.0f * kind.halfWidth * kind.halfWidth * kind.height : 1.0f;
        counts[k] = static_cast<UINT>(std::ceil(intensity[k] * kind.density * volume));
    }
    if (total > 0.0f && (!state.started || now >= state.nextLog))
    {
        char line[288];
        std::snprintf(line, sizeof(line), "%s: rain %.2f, snow %.2f, dust %.2f, wind %.1f m/s, wet ground %.2f; %u rain drops, "
            "%u snowflakes, %u dust motes, %u dust streaks, %u splash spots.", state.started ? "Drawing precipitation" :
            "Started drawing the enhanced precipitation", rain, snow, dust, weather.windSpeed, state.wetness, counts[0],
            counts[1], counts[2], counts[3], counts[4]);
        Write(line);
        state.started = true;
        state.nextLog = now + kPrecipitationLogInterval;
    }
    CopyBack(current, backTexture, backDesc);
    const auto set = [&](const PrecipitationConstants& constants) {
        void* data{};
        if (SUCCEEDED(current.precipitation->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
        {
            std::memcpy(data, &constants, sizeof(constants));
            current.precipitation->Unmap();
        }
    };
    ID3D10Buffer* const buffers[] = {current.constants.Get(), current.precipitation.Get()};
    device->VSSetConstantBuffers(0, 2, buffers);
    device->PSSetConstantBuffers(0, 2, buffers);
    if (state.wetness > 0.0f)
        UpdateCover(current, view, seconds);
    PrecipitationConstants sheet{{rain, snow, dust, state.wetness}, {0.0f, 0.0f, 0.0f, clock},
        {wind[0], wind[1], kKinds[0].windShare / kKinds[0].fall, 0.0f},
        {current.coverCentre[0], current.coverCentre[1], kCoverCell, static_cast<float>(kCoverCells)},
        {kKinds[2].albedo[0], kKinds[2].albedo[1], kKinds[2].albedo[2], 0.0f},
        {0.0f, static_cast<float>(state.sheets[0]), static_cast<float>(state.sheets[1]), static_cast<float>(state.sheets[2])}};
    set(sheet);
    if (state.wetness > 0.0f)
    {
        ID3D10ShaderResourceView* const cover = current.cover[current.coverIndex].view.Get();
        device->PSSetShaderResources(9, 1, &cover);
        Pass(device, current.wet.Get(), back, backDesc.Width, backDesc.Height, nullptr,
            {current.view.Get(), view.depth, horizon});
        ID3D10ShaderResourceView* const none = nullptr;
        device->PSSetShaderResources(9, 1, &none);
        if (total <= 0.0f)
            return;
    }
    Pass(device, current.sheet.Get(), back, backDesc.Width, backDesc.Height, current.blend.Get(),
        {nullptr, view.depth, horizon});
    ID3D10ShaderResourceView* const inputs[] = {current.view.Get(), view.depth, horizon};
    device->VSSetShaderResources(0, 3, inputs);
    device->PSSetShaderResources(0, 3, inputs);
    device->VSSetShader(current.particleVertex.Get());
    device->PSSetShader(current.particle.Get());
    device->OMSetBlendState(current.blend.Get(), nullptr, ~0u);
    for (size_t k = 0; k < std::size(kKinds); ++k)
    {
        if (!counts[k])
            continue;
        const auto& kind = kKinds[k];
        const float velocity[3]{wind[0] * kind.windShare - camera[0], -kind.fall - camera[1],
            wind[1] * kind.windShare - camera[2]};
        PrecipitationConstants constants{
            {kind.halfWidth, kind.height, intensity[k] * kind.density *
                 (kind.halfWidth > 0.0f ? 4.0f * kind.halfWidth * kind.halfWidth * kind.height : 1.0f), static_cast<float>(k)},
            {static_cast<float>(state.drift[k][0]), static_cast<float>(state.drift[k][1]),
             static_cast<float>(state.drift[k][2]), clock},
            {velocity[0], velocity[1], velocity[2], kind.shutter},
            {kind.size, kind.opacity, kind.shutter, pixelsPerMetre},
            {kind.albedo[0], kind.albedo[1], kind.albedo[2], kind.turbulence},
            {kind.lift, 0.0f, 0.0f, 0.0f}};
        set(constants);
        device->Draw(counts[k] * 6, 0);
    }
    ID3D10ShaderResourceView* const none[3]{};
    device->VSSetShaderResources(0, 3, none);
    device->PSSetShaderResources(0, 3, none);
    device->VSSetShader(current.vertex.Get());
    device->PSSetConstantBuffers(0, 1, buffers);
}

/// <summary>GPU time and tufts of the distant grass, summed between log lines.</summary>
struct GrassStats
{
    double milliseconds{};
    unsigned long long tufts{};
    unsigned frames{};
    ULONGLONG nextLog{};
};
GrassStats grassStats;

/// <summary>Adds a finished frame's grass timing to the stats and logs them every 30 s.</summary>
void CollectGrassTiming(Resources::GrassTiming& timing)
{
    D3D10_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
    UINT64 start{}, end{};
    D3D10_QUERY_DATA_PIPELINE_STATISTICS statistics{};
    const UINT flags = D3D10_ASYNC_GETDATA_DONOTFLUSH;
    if (timing.disjoint->GetData(&disjoint, sizeof(disjoint), flags) != S_OK ||
        timing.start->GetData(&start, sizeof(start), flags) != S_OK || timing.end->GetData(&end, sizeof(end), flags) != S_OK ||
        timing.statistics->GetData(&statistics, sizeof(statistics), flags) != S_OK)
        return;
    timing.pending = false;
    if (disjoint.Disjoint || !disjoint.Frequency)
        return;
    auto& stats = grassStats;
    stats.milliseconds += static_cast<double>(end - start) * 1000.0 / static_cast<double>(disjoint.Frequency);
    // Each tuft is a strip of two triangles.
    stats.tufts += statistics.GSPrimitives / 2;
    ++stats.frames;
    const ULONGLONG now = GetTickCount64();
    if (now < stats.nextLog)
        return;
    char line[192];
    std::snprintf(line, sizeof(line), "Distant grass: %.3f ms GPU and %llu tufts a frame, averaged over %u frames.",
        stats.milliseconds / stats.frames, stats.tufts / stats.frames, stats.frames);
    Write(line);
    stats = {};
    stats.nextLog = now + kGrassLogInterval;
}

/// <summary>Draws the distant grass bands over the scene, before the fog.</summary>
/// <remarks>Needs the scene copy, the scene depth and the atmosphere constants for this frame, and the world map for the
/// terrain under each tuft.</remarks>
void DrawGrass(Resources& current, const View& view, ID3D10RenderTargetView* back)
{
    auto* device = current.device.Get();
    const int bands = kGrassBands[std::clamp(filters.distantGrass, 0, 3)];
    if (!bands)
        return;
    auto& timing = current.grassTiming[current.grassTimingIndex];
    current.grassTimingIndex = (current.grassTimingIndex + 1) % std::size(current.grassTiming);
    if (timing.pending)
        CollectGrassTiming(timing);
    const bool timed = !timing.pending && timing.disjoint && timing.start && timing.end && timing.statistics;
    if (timed)
    {
        timing.disjoint->Begin();
        timing.statistics->Begin();
        timing.start->End();
    }
    watermap::Bind(device);
    const auto set = [&](const GrassConstants& constants) {
        void* data{};
        if (SUCCEEDED(current.grassConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
        {
            std::memcpy(data, &constants, sizeof(constants));
            current.grassConstants->Unmap();
        }
    };
    ID3D10Buffer* const buffers[] = {current.constants.Get(), current.grassConstants.Get()};
    device->VSSetConstantBuffers(0, 2, buffers);
    device->GSSetConstantBuffers(0, 2, buffers);
    device->PSSetConstantBuffers(0, 2, buffers);
    ID3D10ShaderResourceView* const inputs[] = {current.view.Get(), view.depth};
    device->VSSetShaderResources(0, 2, inputs);
    device->PSSetShaderResources(0, 2, inputs);
    const auto sampler = current.sampler.Get();
    device->VSSetSamplers(0, 1, &sampler);
    device->VSSetShader(current.grassVertex.Get());
    device->GSSetShader(current.grassGeometry.Get());
    device->PSSetShader(current.grassPixel.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    device->OMSetRenderTargets(1, &back, nullptr);
    device->OMSetBlendState(current.blend.Get(), nullptr, ~0u);
    const float clock = cloudClock >= 0.0f ? std::fmod(cloudClock, 256.0f) :
        static_cast<float>(GetTickCount64() % 256000ull) / 1000.0f;
    const int last = bands - 1;
    // Tufts of the coarsest level scatter up to 0.4 of its spacing, so each band's square reaches that far past its edge.
    const float scatter = 0.4f * kGrassSpacing * static_cast<float>(1 << last);
    for (int band = 0; band < bands; ++band)
    {
        const float spacing = kGrassSpacing * static_cast<float>(1 << band);
        const float outer = kGrassFirstBand * static_cast<float>(1 << band), inner = band ? outer * 0.5f : 0.0f;
        const float reach = outer + scatter + spacing;
        const float firstX = std::floor((view.origin[0] - reach) / spacing), firstZ = std::floor((view.origin[2] - reach) / spacing);
        const float side = std::ceil(2.0f * reach / spacing) + 1.0f;
        const GrassConstants constants{{spacing, firstX, firstZ, side}, {inner, outer, static_cast<float>(band),
            static_cast<float>(last)}, {kGrassHeight, kGrassFadeIn[0], kGrassFadeIn[1], clock},
            {kGrassSpacing, kGrassFirstBand, 0.0f, 0.0f}};
        set(constants);
        device->Draw(static_cast<UINT>(side * side), 0);
    }
    if (timed)
    {
        timing.end->End();
        timing.statistics->End();
        timing.disjoint->End();
        timing.pending = true;
    }
    ID3D10ShaderResourceView* const none[2]{};
    device->VSSetShaderResources(0, 2, none);
    device->PSSetShaderResources(0, 2, none);
    device->GSSetShader(nullptr);
    device->VSSetShader(current.vertex.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->PSSetConstantBuffers(0, 1, buffers);
    if (!grassStats.nextLog)
    {
        char line[160];
        std::snprintf(line, sizeof(line), "Started drawing distant grass in %d bands to %.0f m.", bands,
            kGrassFirstBand * static_cast<float>(1 << last));
        Write(line);
        grassStats.nextLog = GetTickCount64() + kGrassLogInterval;
    }
}

/// <summary>Draws the world's lights as distant glowing points over the scene, before the fog.</summary>
/// <remarks>Needs the scene depth and the atmosphere constants for this frame. Draws nothing until the light bake is
/// ready.</remarks>
void DrawLights(Resources& current, const View& view, ID3D10RenderTargetView* back, float night)
{
    auto* device = current.device.Get();
    if (!current.lightPoints)
    {
        const auto* set = lights::Ready();
        if (!set || set->lights.empty())
            return;
        const D3D10_BUFFER_DESC desc{static_cast<UINT>(set->lights.size() * sizeof(lights::Light)), D3D10_USAGE_IMMUTABLE,
            D3D10_BIND_VERTEX_BUFFER, 0, 0};
        const D3D10_SUBRESOURCE_DATA data{set->lights.data(), 0, 0};
        if (FAILED(device->CreateBuffer(&desc, &data, &current.lightPoints)))
            return;
        current.lightCount = static_cast<UINT>(set->lights.size());
        char line[128];
        std::snprintf(line, sizeof(line), "Started drawing %u distant lights.", current.lightCount);
        Write(line);
    }
    const LightConstants constants{{kLightFadeIn[0], kLightFadeIn[1],
        kLightStrength[std::clamp(filters.distantLights, 0, 2)], night}};
    void* data{};
    if (SUCCEEDED(current.lightConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, &constants, sizeof(constants));
        current.lightConstants->Unmap();
    }
    ID3D10Buffer* const buffers[] = {current.constants.Get(), current.lightConstants.Get()};
    device->VSSetConstantBuffers(0, 2, buffers);
    device->GSSetConstantBuffers(0, 2, buffers);
    device->PSSetConstantBuffers(0, 2, buffers);
    ID3D10ShaderResourceView* const inputs[] = {nullptr, view.depth};
    device->VSSetShaderResources(0, 2, inputs);
    const UINT stride = sizeof(lights::Light), offset = 0;
    ID3D10Buffer* const points = current.lightPoints.Get();
    device->IASetVertexBuffers(0, 1, &points, &stride, &offset);
    device->IASetInputLayout(current.lightLayout.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    device->VSSetShader(current.lightVertex.Get());
    device->GSSetShader(current.lightGeometry.Get());
    device->PSSetShader(current.lightPixel.Get());
    device->OMSetRenderTargets(1, &back, nullptr);
    device->OMSetBlendState(current.add.Get(), nullptr, ~0u);
    device->Draw(current.lightCount, 0);
    ID3D10ShaderResourceView* const none[2]{};
    device->VSSetShaderResources(0, 2, none);
    ID3D10Buffer* const noBuffer{};
    device->IASetVertexBuffers(0, 1, &noBuffer, &stride, &offset);
    device->IASetInputLayout(nullptr);
    device->GSSetShader(nullptr);
    device->VSSetShader(current.vertex.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->PSSetConstantBuffers(0, 1, buffers);
}

LivingPanauFarTrafficV1Function trafficSource{};
ULONGLONG nextTrafficLookup{}, nextTrafficLog{};
bool loggedTrafficMissing{};
std::vector<LpFarVehicleV1> trafficCopy;

/// <summary>Returns Living Panau's far traffic list, looking for its export every 5 s until found, or null.</summary>
const LpFarTrafficV1* FarTrafficList()
{
    const ULONGLONG now = GetTickCount64();
    if (!trafficSource && now >= nextTrafficLookup)
    {
        nextTrafficLookup = now + 5000;
        if (const HMODULE module = GetModuleHandleW(L"LivingPanau.asi"))
            trafficSource = reinterpret_cast<LivingPanauFarTrafficV1Function>(GetProcAddress(module, "LivingPanauFarTrafficV1"));
        if (trafficSource)
            Write("Found Living Panau's far traffic.");
        else if (!loggedTrafficMissing)
        {
            loggedTrafficMissing = true;
            Write("Far traffic waits for LivingPanau.asi 0.4.6 or later with Far Traffic on.");
        }
    }
    const LpFarTrafficV1* list = trafficSource ? trafficSource() : nullptr;
    return list && list->version == 1 && list->vehicleSize == sizeof(LpFarVehicleV1) && list->vehicles ? list : nullptr;
}

/// <summary>Copies the far traffic while Living Panau is not writing it. Keeps the last copy when every try overlaps a
/// write.</summary>
void CopyTraffic(const LpFarTrafficV1& list)
{
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const std::uint32_t before = list.sequence;
        if (before & 1)
        {
            YieldProcessor();
            continue;
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const std::uint32_t count = std::min(list.count, list.capacity);
        trafficCopy.assign(list.vehicles, list.vehicles + count);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (list.sequence == before)
            return;
    }
}

/// <summary>Draws Living Panau's far traffic over the scene, before the fog: paint cards, then lights at night.</summary>
/// <remarks>Needs the scene copy, the scene depth and the atmosphere constants for this frame.</remarks>
void DrawTraffic(Resources& current, const View& view, ID3D10RenderTargetView* back, float night)
{
    const auto* list = FarTrafficList();
    if (!list)
        return;
    CopyTraffic(*list);
    const ULONGLONG now = GetTickCount64();
    if (now >= nextTrafficLog)
    {
        nextTrafficLog = now + kGrassLogInterval;
        unsigned lit = 0;
        for (const auto& vehicle : trafficCopy)
            lit += vehicle.lights & LP_FAR_LIGHTS_ON;
        char line[160];
        std::snprintf(line, sizeof(line), "Far traffic: %zu vehicles, %u with lights on, range %.0f m, night %.2f.",
            trafficCopy.size(), lit, list->range, night);
        Write(line);
    }
    if (trafficCopy.empty())
        return;
    auto* device = current.device.Get();
    const UINT count = static_cast<UINT>(trafficCopy.size());
    if (!current.trafficPoints || current.trafficCapacity < count)
    {
        current.trafficPoints.Reset();
        current.trafficCapacity = std::max<UINT>(count, list->capacity);
        const D3D10_BUFFER_DESC desc{current.trafficCapacity * static_cast<UINT>(sizeof(LpFarVehicleV1)),
            D3D10_USAGE_DYNAMIC, D3D10_BIND_VERTEX_BUFFER, D3D10_CPU_ACCESS_WRITE, 0};
        if (FAILED(device->CreateBuffer(&desc, nullptr, &current.trafficPoints)))
        {
            current.trafficCapacity = 0;
            return;
        }
    }
    void* data{};
    if (FAILED(current.trafficPoints->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
        return;
    std::memcpy(data, trafficCopy.data(), count * sizeof(LpFarVehicleV1));
    current.trafficPoints->Unmap();
    const TrafficConstants constants{{night, 1.0f, 0.0f, 0.0f}};
    if (SUCCEEDED(current.trafficConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, &constants, sizeof(constants));
        current.trafficConstants->Unmap();
    }
    ID3D10Buffer* const buffers[] = {current.constants.Get(), current.trafficConstants.Get()};
    device->GSSetConstantBuffers(0, 2, buffers);
    device->PSSetConstantBuffers(0, 2, buffers);
    ID3D10ShaderResourceView* const inputs[] = {current.view.Get(), view.depth};
    device->GSSetShaderResources(0, 2, inputs);
    device->PSSetShaderResources(0, 2, inputs);
    const UINT stride = sizeof(LpFarVehicleV1), offset = 0;
    ID3D10Buffer* const points = current.trafficPoints.Get();
    device->IASetVertexBuffers(0, 1, &points, &stride, &offset);
    device->IASetInputLayout(current.trafficLayout.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    device->VSSetShader(current.trafficVertex.Get());
    device->OMSetRenderTargets(1, &back, nullptr);
    device->GSSetShader(current.trafficCardGeometry.Get());
    device->PSSetShader(current.trafficCardPixel.Get());
    device->OMSetBlendState(current.blend.Get(), nullptr, ~0u);
    device->Draw(count, 0);
    if (night > 0.0f)
    {
        device->GSSetShader(current.trafficLightGeometry.Get());
        device->PSSetShader(current.trafficLightPixel.Get());
        device->OMSetBlendState(current.add.Get(), nullptr, ~0u);
        device->Draw(count, 0);
    }
    ID3D10ShaderResourceView* const none[2]{};
    device->GSSetShaderResources(0, 2, none);
    device->PSSetShaderResources(0, 2, none);
    ID3D10Buffer* const noBuffer{};
    device->IASetVertexBuffers(0, 1, &noBuffer, &stride, &offset);
    device->IASetInputLayout(nullptr);
    device->GSSetShader(nullptr);
    device->VSSetShader(current.vertex.Get());
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->PSSetConstantBuffers(0, 1, buffers);
}

void DrawAtmosphere(Resources& current, const View& view, ID3D10RenderTargetView* back, ID3D10Texture2D* backTexture,
                    const D3D10_TEXTURE2D_DESC& backDesc)
{
    auto* device = current.device.Get();
    ComPtr<ID3D10Resource> depthResource;
    ComPtr<ID3D10Texture2D> depthTexture;
    view.depth->GetResource(&depthResource);
    D3D10_TEXTURE2D_DESC depthDesc{};
    if (depthResource && SUCCEEDED(depthResource.As(&depthTexture)))
        depthTexture->GetDesc(&depthDesc);
    const float width = static_cast<float>(backDesc.Width), height = static_cast<float>(backDesc.Height);
    auto constants = MakeAtmosphere(view, filters, width, height, static_cast<float>(depthDesc.Width),
        static_cast<float>(depthDesc.Height),
        cloudClock >= 0.0f ? cloudClock : static_cast<float>(GetTickCount64() % 100000000ull) / 1000.0f,
        BlendedAtmosphere(gameImage));
    fogAtCamera = constants.fog[0] * std::exp(-std::max(view.origin[1] - constants.fog[2], 0.0f) * constants.fog[1]);
    if (!loggedDepth)
    {
        loggedDepth = true;
        LogDepth(device, view, constants);
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= nextSkyLog)
    {
        nextSkyLog = now + kSkyLogInterval;
        LogSky(view, constants);
    }
    const auto buffer = current.constants.Get();
    device->PSSetConstantBuffers(0, 1, &buffer);
    const auto image = current.view.Get();
    if (current.grassVertex && view.origin[1] > kSeaLevel)
    {
        SetConstants(current, constants);
        gpu::Begin(device, gpu::kGrass);
        DrawGrass(current, view, back);
        CopyBack(current, backTexture, backDesc);
        gpu::End(device, gpu::kGrass);
    }
    // Lights show from dusk to dawn.
    const float dusk = std::clamp((view.sun[1] - kLightDusk[0]) / (kLightDusk[1] - kLightDusk[0]), 0.0f, 1.0f);
    const float night = view.hasSun ? dusk * dusk * (3.0f - 2.0f * dusk) : 1.0f;
    if (current.lightVertex && view.origin[1] > kSeaLevel && night > 0.0f)
    {
        SetConstants(current, constants);
        gpu::Begin(device, gpu::kLights);
        DrawLights(current, view, back, night);
        CopyBack(current, backTexture, backDesc);
        gpu::End(device, gpu::kLights);
    }
    if (current.trafficVertex && view.origin[1] > kSeaLevel)
    {
        SetConstants(current, constants);
        gpu::Begin(device, gpu::kTraffic);
        DrawTraffic(current, view, back, night);
        CopyBack(current, backTexture, backDesc);
        gpu::End(device, gpu::kTraffic);
    }
    if (current.bounce && view.depthCurrent)
    {
        // Bounce strength per setting.
        constexpr float kBounce[] = {0.0f, 0.25f, 0.45f};
        D3D10_TEXTURE2D_DESC bounceDesc{};
        current.bounceLight.texture->GetDesc(&bounceDesc);
        constants.pass[0] = static_cast<float>(bounceDesc.MipLevels - 1);
        constants.pass[1] = kBounce[std::clamp(filters.bounce, 0, 2)];
        constants.pass[2] = static_cast<float>(bounceDesc.Width);
        constants.pass[3] = static_cast<float>(bounceDesc.Height);
        SetConstants(current, constants);
        gpu::Begin(device, gpu::kBounce);
        Pass(device, current.bounceGather.Get(), current.bounceLight.target.Get(), bounceDesc.Width, bounceDesc.Height,
            nullptr, {image, view.depth});
        device->GenerateMips(current.bounceLight.view.Get());
        Pass(device, current.bounce.Get(), back, backDesc.Width, backDesc.Height, current.add.Get(),
            {image, view.depth, nullptr, nullptr, nullptr, nullptr, current.bounceLight.view.Get()});
        gpu::End(device, gpu::kBounce);
    }
    if (current.sky && view.origin[1] > kSeaLevel)
    {
        constants.pass[1] = 0.05f;
        constants.pass[2] = static_cast<float>(kSkyWidth);
        constants.pass[3] = static_cast<float>(kSkyHeight);
        SetConstants(current, constants);
        gpu::Begin(device, gpu::kSky);
        Pass(device, current.sky.Get(), current.skyAverage.target.Get(), kSkyWidth, kSkyHeight, nullptr,
            {image, view.depth});
        device->GenerateMips(current.skyAverage.view.Get());
        const auto& previous = current.horizon[current.historyIndex];
        current.historyIndex ^= 1u;
        const auto& next = current.horizon[current.historyIndex];
        Pass(device, current.history.Get(), next.target.Get(), 1, 1, nullptr,
            {nullptr, nullptr, previous.view.Get(), current.skyAverage.view.Get()});
        if (current.grade)
        {
            Pass(device, current.groundGather.Get(), current.groundAverage.target.Get(), kSkyWidth, kSkyHeight, nullptr,
                {image, view.depth});
            device->GenerateMips(current.groundAverage.view.Get());
            const auto& before = current.ground[current.groundIndex];
            current.groundIndex ^= 1u;
            Pass(device, current.history.Get(), current.ground[current.groundIndex].target.Get(), 1, 1, nullptr,
                {nullptr, nullptr, before.view.Get(), current.groundAverage.view.Get()});
        }
        gpu::End(device, gpu::kSky);
        if (current.shade)
        {
            gpu::Begin(device, gpu::kShade);
            Pass(device, current.shade.Get(), back, backDesc.Width, backDesc.Height, current.multiply.Get(),
                {image, view.depth, next.view.Get()});
            gpu::End(device, gpu::kShade);
        }
        if (current.cloud)
        {
            gpu::Begin(device, gpu::kClouds);
            const UINT cloudWidth = std::max(backDesc.Width / CloudDivisor(), 1u),
                cloudHeight = std::max(backDesc.Height / CloudDivisor(), 1u);
            constants.pass[2] = static_cast<float>(cloudWidth);
            constants.pass[3] = static_cast<float>(cloudHeight);
            SetConstants(current, constants);
            Pass(device, current.cloud.Get(), current.clouds.target.Get(), cloudWidth, cloudHeight, nullptr,
                {nullptr, view.depth, next.view.Get()});
            Pass(device, current.cloudComposite.Get(), back, backDesc.Width, backDesc.Height, current.over.Get(),
                {nullptr, view.depth, nullptr, nullptr, nullptr, current.clouds.view.Get()});
            gpu::End(device, gpu::kClouds);
        }
        if (current.fog)
        {
            gpu::Begin(device, gpu::kFog);
            Pass(device, current.fog.Get(), back, backDesc.Width, backDesc.Height, current.blend.Get(),
                {image, view.depth, next.view.Get()});
            gpu::End(device, gpu::kFog);
        }
    }
    if (current.shaftMask && view.hasSun && view.origin[1] > kSeaLevel && constants.sun[3] > 0.0f &&
        constants.sunScreen[2] > 0.0f)
    {
        gpu::Begin(device, gpu::kShafts);
        // Clouds drawn above block the sun like the game's own clouds.
        if (current.cloud && view.origin[1] > kSeaLevel)
            CopyBack(current, backTexture, backDesc);
        const UINT halfWidth = std::max(backDesc.Width / 2, 1u), halfHeight = std::max(backDesc.Height / 2, 1u);
        constants.pass[2] = static_cast<float>(halfWidth);
        constants.pass[3] = static_cast<float>(halfHeight);
        SetConstants(current, constants);
        Pass(device, current.shaftMask.Get(), current.shafts[0].target.Get(), halfWidth, halfHeight, nullptr,
            {image, view.depth});
        constants.pass[0] = 1.0f / 32.0f;
        constants.pass[1] = 1.0f;
        SetConstants(current, constants);
        Pass(device, current.shaftBlur.Get(), current.shafts[1].target.Get(), halfWidth, halfHeight, nullptr,
            {nullptr, nullptr, nullptr, nullptr, current.shafts[0].view.Get()});
        constants.pass[0] = 1.0f;
        constants.pass[1] = 0.97f;
        SetConstants(current, constants);
        Pass(device, current.shaftBlur.Get(), current.shafts[0].target.Get(), halfWidth, halfHeight, nullptr,
            {nullptr, nullptr, nullptr, nullptr, current.shafts[1].view.Get()});
        Pass(device, current.shaftComposite.Get(), back, backDesc.Width, backDesc.Height, current.add.Get(),
            {nullptr, nullptr, nullptr, nullptr, current.shafts[0].view.Get()});
        gpu::End(device, gpu::kShafts);
    }
    if ((current.shade || current.grade) && view.origin[1] > kSeaLevel && now >= nextLookLog)
    {
        char line[200];
        std::snprintf(line, sizeof(line), "%s cloud shadows %d, sky ambient %d, weather grade %d; rain %.2f, snow %.2f, "
            "dust %.2f, cloud coverage %.2f.", nextLookLog ? "Drawing" : "Started drawing", filters.cloudShadows ? 1 : 0,
            filters.skyAmbient ? 1 : 0, filters.weatherGrade ? 1 : 0, constants.weather[0], constants.weather[1],
            constants.weather[2], constants.weather[3]);
        Write(line);
        nextLookLog = now + kPrecipitationLogInterval;
    }
    if (current.grade && view.origin[1] > kSeaLevel)
    {
        gpu::Begin(device, gpu::kGrade);
        CopyBack(current, backTexture, backDesc);
        Pass(device, current.grade.Get(), back, backDesc.Width, backDesc.Height, nullptr,
            {image, view.depth, nullptr, nullptr, nullptr, nullptr, nullptr,
                current.ground[current.groundIndex].view.Get()});
        gpu::End(device, gpu::kGrade);
    }
    if (current.particle && view.origin[1] > kSeaLevel)
    {
        gpu::Begin(device, gpu::kPrecipitation);
        DrawPrecipitation(current, view, back, backTexture, backDesc,
            current.horizon[current.historyIndex].view.Get());
        gpu::End(device, gpu::kPrecipitation);
    }
    const bool submerged = current.underwater && view.origin[1] < kSeaLevel;
    if (submerged)
    {
        gpu::Begin(device, gpu::kUnderwater);
        CopyBack(current, backTexture, backDesc);
        const auto hardware = view.depthCurrent ? nullptr : view.submergedDepth;
        constants.pass[0] = view.depthCurrent ? 1.0f : hardware ? 2.0f : 0.0f;
        SetConstants(current, constants);
        watermap::Bind(device);
        Pass(device, current.underwater.Get(), back, backDesc.Width, backDesc.Height, nullptr,
            {image, hardware ? hardware : view.depth, current.horizon[current.historyIndex].view.Get()});
        gpu::End(device, gpu::kUnderwater);
    }
    if (submerged != wasSubmerged)
    {
        char line[128];
        std::snprintf(line, sizeof(line), submerged ? "Drawing the enhanced underwater view from %.1f m below the sea." :
            "Stopped drawing the enhanced underwater view at %.1f m above the sea.", std::fabs(kSeaLevel - view.origin[1]));
        Write(line);
        wasSubmerged = submerged;
    }
    D3D10_VIEWPORT viewport{0, 0, backDesc.Width, backDesc.Height, 0.0f, 1.0f};
    device->OMSetRenderTargets(1, &back, nullptr);
    device->OMSetBlendState(nullptr, nullptr, ~0u);
    device->RSSetViewports(1, &viewport);
}
}

float ViewDepth(const float (&projection)[16], float depth)
{
    return (projection[14] - depth * projection[15]) / (depth * projection[11] - projection[10]);
}

void SetLevels(float brightness, float gamma)
{
    scene::levelBrightness.store(brightness, std::memory_order_relaxed);
    scene::levelGamma.store(gamma, std::memory_order_relaxed);
}

void SetFarTrafficSource(LivingPanauFarTrafficV1Function source)
{
    scene::trafficSource = source;
}

void SetFrameCallback(void (*callback)(ID3D10Device*))
{
    scene::frameCallback = callback;
}

void SetCloudClock(float seconds)
{
    scene::cloudClock = seconds;
}

namespace
{
SRWLOCK overrideLock = SRWLOCK_INIT;
AtmosphereOverride currentOverride;
// Stock coverage of the volumetric cloud layer: broken when dry, overcast in the heaviest rain.
constexpr float kDryCoverage = 0.5f, kRainCoverage = 0.9f;
// The blended atmosphere covers about 95% of a change in this time.
constexpr float kTransitionSeconds = 20.0f;

/// <summary>The atmosphere the frame draws with, easing towards the override. Guarded by overrideLock.</summary>
struct Transition
{
    AtmosphereOverride value;
    ULONGLONG tick{};
    bool started{};
    bool snap{};
};
Transition transition;

// Every blended field but the wind direction, which is blended as a vector.
float AtmosphereOverride::* const kBlended[] = {&AtmosphereOverride::fogDensity, &AtmosphereOverride::fogHeight,
    &AtmosphereOverride::fogColorWeight, &AtmosphereOverride::cloudCoverage, &AtmosphereOverride::haze,
    &AtmosphereOverride::precipitation, &AtmosphereOverride::snowShare, &AtmosphereOverride::dustShare,
    &AtmosphereOverride::windSpeed};

// The override with values left to the game replaced by the game's own.
AtmosphereOverride Resolved(AtmosphereOverride value, const BYTE* image)
{
    float intensity = 0.0f, mix = 0.0f;
    ReadPrecipitation(image, intensity, mix);
    if (value.cloudCoverage < 0.0f)
        value.cloudCoverage = kDryCoverage + (kRainCoverage - kDryCoverage) * intensity;
    if (value.precipitation < 0.0f)
    {
        value.precipitation = intensity;
        value.snowShare = mix;
        value.dustShare = 0.0f;
    }
    if (value.windSpeed < 0.0f)
    {
        const float rain = value.precipitation * (1.0f - value.snowShare - value.dustShare);
        value.windSpeed = 4.5f + 10.0f * rain + 6.0f * value.precipitation * value.dustShare;
    }
    return value;
}

float Clamped(float value, float low, float high, float fallback)
{
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}
}

void SetAtmosphereOverride(const AtmosphereOverride* value, bool instant)
{
    AtmosphereOverride next;
    if (value)
    {
        next.fogDensity = Clamped(value->fogDensity, 0.0f, 50.0f, 1.0f);
        next.fogHeight = Clamped(value->fogHeight, 0.05f, 10.0f, 1.0f);
        for (int i = 0; i < 3; ++i)
            next.fogColor[i] = Clamped(value->fogColor[i], 0.0f, 1.0f, 0.0f);
        next.fogColorWeight = Clamped(value->fogColorWeight, 0.0f, 1.0f, 0.0f);
        next.cloudCoverage = Clamped(value->cloudCoverage, -1.0f, 1.0f, -1.0f);
        next.haze = Clamped(value->haze, 0.0f, 10.0f, 1.0f);
        next.precipitation = Clamped(value->precipitation, -1.0f, 1.0f, -1.0f);
        next.snowShare = Clamped(value->snowShare, 0.0f, 1.0f, 0.0f);
        next.dustShare = Clamped(value->dustShare, 0.0f, 1.0f - next.snowShare, 0.0f);
        next.windSpeed = Clamped(value->windSpeed, -1.0f, 40.0f, -1.0f);
        const float x = Clamped(value->windDirection[0], -1e6f, 1e6f, 0.0f), z = Clamped(value->windDirection[1], -1e6f, 1e6f, 0.0f);
        const float length = std::sqrt(x * x + z * z);
        if (length > 1e-6f)
        {
            next.windDirection[0] = x / length;
            next.windDirection[1] = z / length;
        }
    }
    AcquireSRWLockExclusive(&overrideLock);
    currentOverride = next;
    transition.snap |= instant;
    if (instant)
        scene::snapSea = true;
    ReleaseSRWLockExclusive(&overrideLock);
    if (instant)
        scene::snapWetness = true;
}

AtmosphereOverride CurrentAtmosphereOverride()
{
    AcquireSRWLockShared(&overrideLock);
    const auto value = currentOverride;
    ReleaseSRWLockShared(&overrideLock);
    return value;
}

AtmosphereOverride BlendedAtmosphere(const BYTE* image)
{
    const auto target = Resolved(CurrentAtmosphereOverride(), image);
    const ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&overrideLock);
    auto& blended = transition.value;
    if (!transition.started || transition.snap)
        blended = target;
    else
    {
        const float seconds = std::min(static_cast<float>(now - transition.tick) / 1000.0f, 1.0f);
        const float step = 1.0f - std::exp(-3.0f * seconds / kTransitionSeconds);
        for (const auto field : kBlended)
            blended.*field += (target.*field - blended.*field) * step;
        for (int i = 0; i < 3; ++i)
            blended.fogColor[i] += (target.fogColor[i] - blended.fogColor[i]) * step;
        const float x = blended.windDirection[0] + (target.windDirection[0] - blended.windDirection[0]) * step;
        const float z = blended.windDirection[1] + (target.windDirection[1] - blended.windDirection[1]) * step;
        const float length = std::sqrt(x * x + z * z);
        blended.windDirection[0] = length > 1e-3f ? x / length : target.windDirection[0];
        blended.windDirection[1] = length > 1e-3f ? z / length : target.windDirection[1];
    }
    transition.started = true;
    transition.snap = false;
    transition.tick = now;
    const auto value = blended;
    ReleaseSRWLockExclusive(&overrideLock);
    return value;
}

bool ConsumeSeaReset()
{
    return scene::snapSea.exchange(false);
}

Weather CurrentWeather(const BYTE* image)
{
    const auto value = BlendedAtmosphere(image);
    Weather weather;
    weather.precipitation = value.precipitation;
    weather.snowShare = value.snowShare;
    weather.dustShare = value.dustShare;
    weather.windSpeed = value.windSpeed;
    weather.windDirection[0] = value.windDirection[0];
    weather.windDirection[1] = value.windDirection[1];
    return weather;
}

float FogAtCamera()
{
    return scene::fogAtCamera.load();
}

AtmosphereConstants MakeAtmosphere(const View& view, const SceneFilters& filters, float width, float height,
                                   float depthWidth, float depthHeight, float seconds, const AtmosphereOverride& weather)
{
    // Fog presets: density at sea level per metre and scale height in metres. Medium hides a sixth of a lowland view
    // 5 km away and a third at 12 km. Shaft presets scale the blurred sky light added over the scene.
    constexpr float kFogDensity[] = {0.0f, 0.000015f, 0.000035f, 0.0001f};
    constexpr float kFogHeight[] = {1.0f, 500.0f, 400.0f, 300.0f};
    constexpr float kShaftStrength[] = {0.0f, 0.25f, 0.4f, 0.6f};
    // Coverage of the layer between 1,500 and 2,700 m above the sea follows the weather: broken in dry weather and
    // overcast in heavy rain. The setting scales it.
    constexpr float kCloudAmount[] = {0.0f, 0.75f, 1.0f, 1.25f};
    constexpr float kCloudBase = 1500.0f, kCloudTop = 2700.0f, kWind = 6.0f;
    AtmosphereConstants constants{};
    const auto& p = view.projection;
    for (int i = 0; i < 3; ++i)
    {
        constants.right[i] = view.right[i];
        constants.up[i] = view.up[i];
        constants.back[i] = view.back[i];
        constants.origin[i] = view.origin[i];
        constants.sun[i] = view.sun[i];
        constants.sunColor[i] = view.sunColor[i];
    }
    constants.projection[0] = p[0];
    constants.projection[1] = p[5];
    constants.projection[2] = p[8];
    constants.projection[3] = p[9];
    constants.depth[0] = p[10];
    constants.depth[1] = p[11];
    constants.depth[2] = p[14];
    constants.depth[3] = p[15];
    const int fog = std::clamp(filters.fog, 0, 3), shafts = std::clamp(filters.sunShafts, 0, 3),
              clouds = std::clamp(filters.clouds, 0, 3);
    const float rain = std::clamp(view.precipitation, 0.0f, 1.0f);
    constants.fog[0] = kFogDensity[fog] * (1.0f + 2.0f * rain) * weather.fogDensity;
    constants.fog[1] = 1.0f / (kFogHeight[fog] * weather.fogHeight);
    constants.fog[2] = kSeaLevel;
    constants.fog[3] = 0.5f;
    constants.sunColor[3] = kShaftStrength[shafts];
    // Linear depth at the far plane marks the sky. An infinite far plane writes infinity there.
    const float farPlane = std::fabs(ViewDepth(p, 1.0f));
    constants.origin[3] = std::isfinite(farPlane) ? std::min(0.95f * farPlane, 1e6f) : 1e6f;
    constants.clouds[0] = kSeaLevel + kCloudBase;
    constants.clouds[1] = kSeaLevel + kCloudTop;
    const float coverage = weather.cloudCoverage >= 0.0f ? weather.cloudCoverage :
        kDryCoverage + (kRainCoverage - kDryCoverage) * rain;
    constants.clouds[2] = std::min(0.95f, coverage * kCloudAmount[clouds]);
    for (int i = 0; i < 3; ++i)
        constants.tint[i] = weather.fogColor[i];
    constants.tint[3] = weather.fogColorWeight;
    constants.clouds[3] = std::fmod(seconds * kWind, 100000.0f);
    const float falling = weather.precipitation >= 0.0f ? weather.precipitation : rain;
    const float snow = std::clamp(weather.snowShare, 0.0f, 1.0f), dust = std::clamp(weather.dustShare, 0.0f, 1.0f);
    constants.weather[0] = std::clamp(falling * (1.0f - snow - dust), 0.0f, 1.0f);
    constants.weather[1] = std::clamp(falling * snow, 0.0f, 1.0f);
    constants.weather[2] = std::clamp(falling * dust, 0.0f, 1.0f);
    constants.weather[3] = std::clamp(coverage, 0.0f, 1.0f);
    constants.look[0] = filters.cloudShadows ? 1.0f : 0.0f;
    constants.look[1] = filters.skyAmbient ? 1.0f : 0.0f;
    constants.look[2] = filters.weatherGrade ? 1.0f : 0.0f;
    constants.size[0] = width;
    constants.size[1] = height;
    constants.size[2] = depthWidth;
    constants.size[3] = depthHeight;
    constants.sunScreen[3] = height > 0.0f ? width / height : 1.0f;
    if (!view.hasSun)
        return constants;
    const auto smooth = [](float low, float high, float x) {
        const float t = std::clamp((x - low) / (high - low), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    constants.sun[3] = smooth(-0.02f, 0.12f, view.sun[1]);
    const auto dot = [&](const float (&axis)[3]) {
        return view.sun[0] * axis[0] + view.sun[1] * axis[1] + view.sun[2] * axis[2];
    };
    const float x = dot(view.right), y = dot(view.up), z = dot(view.back);
    const float w = z * p[11];
    if (w <= 1e-4f)
        return constants;
    const float u = ((x * p[0] + z * p[8]) / w) * 0.5f + 0.5f;
    const float v = 0.5f - ((y * p[5] + z * p[9]) / w) * 0.5f;
    const float outside = std::hypot(std::max(std::fabs(u - 0.5f) - 0.5f, 0.0f), std::max(std::fabs(v - 0.5f) - 0.5f, 0.0f));
    constants.sunScreen[0] = u;
    constants.sunScreen[1] = v;
    constants.sunScreen[2] = std::clamp(1.0f - outside * 2.0f, 0.0f, 1.0f);
    return constants;
}

namespace scene
{
/// <summary>Draws TAA over the back buffer: resolves this frame against the history into the next history target,
/// then copies that into target.</summary>
/// <remarks>The history restarts after a frame without a view, a new back buffer size or a camera jump of over 100 m.
/// </remarks>
void DrawTemporal(Resources& current, const View& view, ID3D10RenderTargetView* target, ID3D10Texture2D* back,
                  const D3D10_TEXTURE2D_DESC& backDesc)
{
    auto* device = current.device.Get();
    ComPtr<ID3D10Resource> depthResource;
    ComPtr<ID3D10Texture2D> depthTexture;
    view.depth->GetResource(&depthResource);
    D3D10_TEXTURE2D_DESC depthDesc{};
    if (depthResource && SUCCEEDED(depthResource.As(&depthTexture)))
        depthTexture->GetDesc(&depthDesc);
    const float width = static_cast<float>(backDesc.Width), height = static_cast<float>(backDesc.Height);
    const auto atmosphere = MakeAtmosphere(view, filters, width, height, static_cast<float>(depthDesc.Width),
        static_cast<float>(depthDesc.Height));
    const auto& before = current.previousView;
    TemporalConstants constants{};
    float move = 0.0f;
    for (int i = 0; i < 3; ++i)
    {
        constants.right[i] = before.right[i];
        constants.up[i] = before.up[i];
        constants.back[i] = before.back[i];
        constants.move[i] = view.origin[i] - before.origin[i];
        move += constants.move[i] * constants.move[i];
    }
    constants.move[3] = current.temporalValid && move < 100.0f * 100.0f ? 1.0f : 0.0f;
    constants.lens[0] = before.projection[0];
    constants.lens[1] = before.projection[5];
    auto* motion = SceneMotion(backDesc.Width, backDesc.Height);
    constants.lens[2] = motion ? 1.0f : 0.0f;
    if (current.motionMode != (motion ? 1 : 0))
    {
        current.motionMode = motion ? 1 : 0;
        Write(motion ? "TAA reads the game's object motion vectors and uses camera motion elsewhere." :
            "TAA uses camera motion only. No matching motion blur buffer was drawn this frame.");
    }
    constants.jitter[0] = view.jitter[0] * 0.5f;
    constants.jitter[1] = -view.jitter[1] * 0.5f;
    constants.jitter[2] = before.jitter[0] * 0.5f;
    constants.jitter[3] = -before.jitter[1] * 0.5f;
    const auto upload = [](ID3D10Buffer* buffer, const void* data, size_t size) {
        void* mapped{};
        if (SUCCEEDED(buffer->Map(D3D10_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            std::memcpy(mapped, data, size);
            buffer->Unmap();
        }
    };
    upload(current.temporalAtmosphere.Get(), &atmosphere, sizeof(atmosphere));
    upload(current.temporalConstants.Get(), &constants, sizeof(constants));
    ID3D10Buffer* const atmosphereBuffer = current.temporalAtmosphere.Get();
    ID3D10Buffer* const temporalBuffer = current.temporalConstants.Get();
    device->PSSetConstantBuffers(0, 1, &atmosphereBuffer);
    device->PSSetConstantBuffers(4, 1, &temporalBuffer);
    CopyBack(current, back, backDesc);
    const auto& past = current.temporalHistory[current.temporalIndex];
    const auto& next = current.temporalHistory[current.temporalIndex ^ 1];
    ID3D10ShaderResourceView* const pastView = past.view.Get();
    device->PSSetShaderResources(12, 1, &pastView);
    Pass(device, current.temporal.Get(), next.target.Get(), backDesc.Width, backDesc.Height, nullptr,
        {current.view.Get(), view.depth, motion});
    // The next history leaves the output before it is read.
    device->OMSetRenderTargets(1, &target, nullptr);
    ID3D10ShaderResourceView* const nextView = next.view.Get();
    device->PSSetShaderResources(12, 1, &nextView);
    Pass(device, current.temporalCopy.Get(), target, backDesc.Width, backDesc.Height, nullptr, {});
    ID3D10ShaderResourceView* const none{};
    device->PSSetShaderResources(12, 1, &none);
    current.temporalIndex ^= 1;
    current.temporalValid = true;
    current.previousView = view;
}

void DrawBokeh(Resources& current, const View& view, ID3D10RenderTargetView* target, ID3D10Texture2D* back,
               const D3D10_TEXTURE2D_DESC& desc)
{
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    const float elapsed = std::chrono::duration<float>(now - current.focusTime).count();
    const bool reset = current.focusTime == Clock::time_point{} || elapsed > 0.5f;
    const float lens[4]{1.0f / desc.Width, 1.0f / desc.Height, reset ? 1.0f : 1.0f - std::exp(-elapsed * 7.0f),
        (filters.bokeh == 2 ? 7.0f : 3.0f) * desc.Height / 1080.0f};
    void* data{};
    if (FAILED(current.lens->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
        return;
    std::memcpy(data, lens, sizeof(lens));
    current.lens->Unmap();
    auto* device = current.device.Get();
    ID3D10Buffer* const buffer = current.lens.Get();
    device->PSSetConstantBuffers(5, 1, &buffer);
    const auto& past = current.focusHistory[current.focusIndex];
    const auto& next = current.focusHistory[current.focusIndex ^ 1];
    Pass(device, current.focus.Get(), next.target.Get(), 1, 1, nullptr,
        {nullptr, view.depth, reset ? nullptr : past.view.Get()});
    CopyBack(current, back, desc);
    Pass(device, current.bokeh.Get(), target, desc.Width, desc.Height, nullptr,
        {current.view.Get(), view.depth, next.view.Get()});
    current.focusIndex ^= 1;
    current.focusTime = now;
    if (!current.loggedBokeh)
    {
        current.loggedBokeh = true;
        Write("Drew the first Bokeh Filter frame with scene depth before the HUD.");
    }
}

/// <summary>Draws SMAA 1x over the back buffer: edges and blending weights into their targets, then the blend into
/// target.</summary>
void DrawSmaa(Resources& current, ID3D10RenderTargetView* target, ID3D10Texture2D* back, const D3D10_TEXTURE2D_DESC& backDesc)
{
    auto* device = current.device.Get();
    CopyBack(current, back, backDesc);
    const float width = static_cast<float>(backDesc.Width), height = static_cast<float>(backDesc.Height);
    const float metrics[4]{1.0f / width, 1.0f / height, width, height};
    void* data{};
    if (SUCCEEDED(current.smaaMetrics->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
    {
        std::memcpy(data, metrics, sizeof(metrics));
        current.smaaMetrics->Unmap();
    }
    ID3D10Buffer* const buffer = current.smaaMetrics.Get();
    device->VSSetConstantBuffers(3, 1, &buffer);
    device->PSSetConstantBuffers(3, 1, &buffer);
    ID3D10SamplerState* const linearAndPoint[2]{current.sampler.Get(), current.pointSampler.Get()};
    device->PSSetSamplers(0, 2, linearAndPoint);
    const float clear[4]{};
    device->ClearRenderTargetView(current.smaaEdges.target.Get(), clear);
    device->VSSetShader(current.smaaEdgeVertex.Get());
    Pass(device, current.smaaEdge.Get(), current.smaaEdges.target.Get(), backDesc.Width, backDesc.Height, nullptr,
        {current.view.Get()});
    device->VSSetShader(current.smaaWeightVertex.Get());
    Pass(device, current.smaaWeight.Get(), current.smaaWeights.target.Get(), backDesc.Width, backDesc.Height, nullptr,
        {nullptr, current.smaaEdges.view.Get(), nullptr, current.smaaArea.Get(), current.smaaSearch.Get()});
    device->VSSetShader(current.smaaBlendVertex.Get());
    Pass(device, current.smaaBlend.Get(), target, backDesc.Width, backDesc.Height, nullptr,
        {current.view.Get(), nullptr, current.smaaWeights.view.Get()});
    device->VSSetShader(current.vertex.Get());
}
}

namespace scene
{
/// <summary>Compiles the filter shaders for the chosen settings by building them once on a WARP device.</summary>
bool CompileFilters()
{
    jc2::SetLoadingProgress(-1, "Loading Scene Filters");
    shadercache::counts = {};
    const ULONGLONG started = GetTickCount64();
    ComPtr<ID3D10Device> device;
    bool compiled = SUCCEEDED(D3D10CreateDevice(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION, &device));
    if (compiled)
    {
        Resources scratch;
        compiled = Initialize(scratch, device.Get(), filters);
    }
    char line[96];
    std::snprintf(line, sizeof(line), compiled ? "Compiled the scene filter shaders in %.1f s."
                                               : "Could not compile the scene filter shaders ahead (%.1f s).",
        (GetTickCount64() - started) / 1000.0);
    Write(line);
    shadercache::Report("Scene filter", &Write);
    compilingFilters = false;
    return compiled;
}
}

namespace scene
{
auto FilterKey(const SceneFilters& f)
{
    return std::tie(f.antiAliasing, f.sharpening, f.fog, f.sunShafts, f.clouds, f.bounce, f.precipitation,
        f.cloudShadows, f.skyAmbient, f.weatherGrade, f.underwater, f.distantGrass, f.levels, f.cloudQuality,
        f.distantLights, f.farTraffic, f.bokeh);
}

enum class CompileState { Idle, Working, Ready };
std::atomic<CompileState> compileState{};
SceneFilters queued{};

void CALLBACK WarmFilters(PTP_CALLBACK_INSTANCE, void*)
{
    ComPtr<ID3D10Device> device;
    if (SUCCEEDED(D3D10CreateDevice(nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, 0, D3D10_SDK_VERSION, &device)))
    {
        Resources scratch;
        Initialize(scratch, device.Get(), queued);
    }
    compileState = CompileState::Ready;
}
}

FilterUpdate UpdateSceneFilters(ID3D10Device* device, const SceneFilters& selection)
{
    using namespace scene;
    if (compilingFilters || compileState == CompileState::Working)
        return FilterUpdate::Pending;
    if (FilterKey(selection) == FilterKey(filters))
        return FilterUpdate::Applied;
    // A second save can supersede an in-flight compile. Only install the latest selection.
    if (compileState == CompileState::Idle || FilterKey(selection) != FilterKey(queued))
    {
        queued = selection;
        compileState = CompileState::Working;
        if (TrySubmitThreadpoolCallback(WarmFilters, nullptr, nullptr))
            return FilterUpdate::Pending;
    }
    compileState = CompileState::Idle;
    auto* next = new (std::nothrow) Resources;
    if (!next || !Initialize(*next, device, selection))
    {
        delete next;
        scene::Write("Could not create the requested scene filters. Keeping the current filters.");
        return FilterUpdate::Failed;
    }
    delete resources;
    resources = next;
    filters = selection;
    failed = false;
    return FilterUpdate::Applied;
}

bool scene::Draw(ID3D10Device* device, ID3D10Texture2D* back, const View* view)
{
    if (failed || compilingFilters)
        return false;
    if (!resources || resources->device.Get() != device)
    {
        auto* next = new (std::nothrow) Resources;
        if (!next || !Initialize(*next, device, filters))
        {
            delete next;
            return Fail("Could not create the scene filter shaders. Scene filters are off.");
        }
        delete resources;
        resources = next;
        Write("Scene filter shaders ready.");
    }
    auto& current = *resources;

    D3D10_TEXTURE2D_DESC backDesc{};
    back->GetDesc(&backDesc);
    if (!PrepareCopy(current, backDesc))
        return Fail("Could not copy the back buffer. Scene filters are off.");
    ComPtr<ID3D10RenderTargetView> target;
    if (FAILED(device->CreateRenderTargetView(back, nullptr, &target)) || FAILED(current.state->Capture()))
        return Fail("Could not draw to the back buffer. Scene filters are off.");

    D3D10_VIEWPORT viewport{0, 0, backDesc.Width, backDesc.Height, 0.0f, 1.0f};
    const auto rtv = target.Get();
    const auto sampler = current.sampler.Get();
    ID3D10Buffer* const noBuffer{};
    const UINT noOffset{};
    device->OMSetRenderTargets(1, &rtv, nullptr);
    device->OMSetBlendState(nullptr, nullptr, ~0u);
    device->OMSetDepthStencilState(nullptr, 0);
    device->RSSetState(current.raster.Get());
    device->RSSetViewports(1, &viewport);
    device->SetPredication(nullptr, FALSE);
    device->SOSetTargets(1, &noBuffer, &noOffset);
    device->IASetInputLayout(nullptr);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(current.vertex.Get());
    device->GSSetShader(nullptr);
    device->PSSetSamplers(0, 1, &sampler);
    if (current.constants && view)
    {
        CopyBack(current, back, backDesc);
        DrawAtmosphere(current, *view, rtv, back, backDesc);
    }
    if (current.temporal)
    {
        gpu::Begin(device, gpu::kAntiAliasing);
        const bool resolving = view && view->depth && view->depthCurrent;
        if (resolving)
            DrawTemporal(current, *view, rtv, back, backDesc);
        else
            current.temporalValid = false;
        if (!resolving && temporalResolving.load(std::memory_order_relaxed) && !loggedResolveStop)
        {
            loggedResolveStop = true;
            Write("TAA has no camera or fresh scene depth. Projection jitter pauses until both return.");
        }
        temporalResolving.store(resolving, std::memory_order_relaxed);
        gpu::End(device, gpu::kAntiAliasing);
    }
    const float brightness = levelBrightness.load(std::memory_order_relaxed), gamma = levelGamma.load(std::memory_order_relaxed);
    if (current.levels && (brightness != 1.0f || gamma != 1.0f))
    {
        const float terms[4]{std::sqrt(brightness), 1.0f / gamma, 0.0f, 0.0f};
        void* data{};
        if (SUCCEEDED(current.levelConstants->Map(D3D10_MAP_WRITE_DISCARD, 0, &data)))
        {
            std::memcpy(data, terms, sizeof(terms));
            current.levelConstants->Unmap();
        }
        ID3D10Buffer* const buffer = current.levelConstants.Get();
        device->PSSetConstantBuffers(2, 1, &buffer);
        gpu::Begin(device, gpu::kLevels);
        Apply(current, current.levels.Get(), back, backDesc);
        gpu::End(device, gpu::kLevels);
    }
    if (current.fxaa)
    {
        gpu::Begin(device, gpu::kAntiAliasing);
        Apply(current, current.fxaa.Get(), back, backDesc);
        gpu::End(device, gpu::kAntiAliasing);
    }
    if (current.smaaEdge)
    {
        gpu::Begin(device, gpu::kAntiAliasing);
        DrawSmaa(current, rtv, back, backDesc);
        gpu::End(device, gpu::kAntiAliasing);
    }
    if (current.sharpen)
    {
        gpu::Begin(device, gpu::kSharpen);
        Apply(current, current.sharpen.Get(), back, backDesc);
        gpu::End(device, gpu::kSharpen);
    }
    if (current.bokeh)
    {
        if (view && view->depth && view->depthCurrent)
            DrawBokeh(current, *view, rtv, back, backDesc);
        else
            current.focusTime = {};
    }
    gpu::Frame(device, log);
    const auto restored = current.state->Apply();
    current.state->ReleaseAllDeviceObjects();
    if (FAILED(restored))
        return Fail("Could not restore the game's device state. Scene filters are off.");
    if (frames.fetch_add(1) == 0)
        Write("Filtered the first 3D frame before the HUD.");
    return true;
}

namespace scene
{
void __fastcall ScenePasses(void* renderEngine, void*)
{
    BeginSubmergedDepth(filters.underwater && !depthWasCurrent);
    BeginMotionFrame(filters.antiAliasing == 4);
    BeginShadowCasterFrame();
    auto* device = resources ? resources->device.Get() : nullptr;
    if (device)
        gpu::Begin(device, gpu::kScene);
    scenePasses(renderEngine);
    if (device)
        gpu::End(device, gpu::kScene);
    sceneRendered.store(true, std::memory_order_relaxed);
}

void __cdecl BeforeHud(ID3D10Device* device, ID3D10Texture2D* sceneImage)
{
    if (frameCallback && !compilingFilters)
        frameCallback(device);
    if (!sceneRendered.exchange(false, std::memory_order_relaxed))
        return;
    if (!filters.antiAliasing && !filters.sharpening && !filters.bokeh && !filters.Atmosphere() &&
        levelBrightness == 1.0f && levelGamma == 1.0f)
        return;
    View view;
    bool hasView = false;
    if (filters.Atmosphere() || filters.antiAliasing == 4 || filters.bokeh > 0)
    {
        D3D10_TEXTURE2D_DESC desc{};
        sceneImage->GetDesc(&desc);
        const auto status = ReadView(gameImage, desc.Height ? static_cast<float>(desc.Width) / desc.Height : 0.0f, view);
        view.depth = SceneDepth();
        const unsigned depthDraws = SceneDepthDraws();
        view.depthCurrent = depthDraws != lastDepthDraws;
        lastDepthDraws = depthDraws;
        view.submergedDepth = SubmergedDepth();
        static bool usingHardware{};
        const bool recovered = !view.depthCurrent && view.submergedDepth && view.origin[1] < kSeaLevel;
        if (usingHardware != recovered)
        {
            usingHardware = recovered;
            Write(recovered ? "Underwater geometry uses recovered hardware depth." :
                "Stopped using recovered underwater depth.");
        }
        if (view.depth && view.depthCurrent != depthWasCurrent)
        {
            depthWasCurrent = view.depthCurrent;
            char line[200];
            std::snprintf(line, sizeof(line), view.depthCurrent ? "The game drew its scene depth again, at %.1f m above "
                "the sea." : "The game skipped its scene depth pass at %.1f m above the sea; the underwater view uses "
                "hardware depth when available.", view.origin[1] - kSeaLevel);
            Write(line);
        }
        hasView = status == ViewStatus::Ready && view.depth;
        static const char* const kWaits[] = {"", "The atmosphere waits for the camera manager.",
            "The atmosphere waits for a current camera.", "The atmosphere skips a camera with a broken transform.",
            "The atmosphere skips a camera with a field of view outside 3 to 172 degrees.",
            "The atmosphere could not read the camera.", "The atmosphere waits for the game's scene depth."};
        const unsigned wait = status != ViewStatus::Ready ? static_cast<unsigned>(status) : view.depth ? 0u : 6u;
        if (wait && !(loggedWaits & (1u << wait)))
        {
            loggedWaits |= 1u << wait;
            Write(kWaits[wait]);
        }
        const ULONGLONG now = GetTickCount64();
        if (wait && now >= nextWaitLog)
        {
            if (nextWaitLog)
            {
                char line[200];
                std::snprintf(line, sizeof(line), "The atmosphere and TAA are still not drawing: %s", kWaits[wait]);
                Write(line);
            }
            nextWaitLog = now + 60000;
        }
        if (hasView && !loggedView)
        {
            loggedView = true;
            char line[160];
            std::snprintf(line, sizeof(line), "The atmosphere reads the camera at %.1f, %.1f, %.1f with a %.1f degree "
                "field of view.", view.origin[0], view.origin[1], view.origin[2], view.fieldOfView * 57.29578f);
            Write(line);
        }
    }
    if (filters.antiAliasing == 4)
    {
        D3D10_TEXTURE2D_DESC desc{};
        sceneImage->GetDesc(&desc);
        renderWidth.store(desc.Width, std::memory_order_relaxed);
        renderHeight.store(desc.Height, std::memory_order_relaxed);
        if (hasView && !loggedJitter && (view.jitter[0] != 0.0f || view.jitter[1] != 0.0f))
        {
            loggedJitter = true;
            char line[128];
            std::snprintf(line, sizeof(line), "TAA reads a jittered camera: %.6f, %.6f in NDC.", view.jitter[0], view.jitter[1]);
            Write(line);
        }
    }
    bool still = false;
    if (hasView)
    {
        float moved = 0.0f, turned = 0.0f;
        for (int i = 0; i < 3; ++i)
        {
            moved += (view.origin[i] - lastOrigin[i]) * (view.origin[i] - lastOrigin[i]);
            turned += (view.back[i] - lastBack[i]) * (view.back[i] - lastBack[i]);
            lastOrigin[i] = view.origin[i];
            lastBack[i] = view.back[i];
        }
        still = moved < 0.01f * 0.01f && turned < 1e-8f;
    }
    CountShadowCasterFrame(still);
    Draw(device, sceneImage, hasView ? &view : nullptr);
}

using ProjectionFn = void(__thiscall*)(float* matrix, float fieldOfView, float aspect, float nearPlane, float farPlane);
ProjectionFn buildProjection{};
std::atomic<unsigned> jitterIndex{};
using MatrixMultiplyFn = void(__cdecl*)(const float*, const float*, float*);
MatrixMultiplyFn multiplyShadowMatrix{};

float Halton(unsigned index, unsigned base)
{
    float result = 0.0f, fraction = 1.0f;
    for (; index; index /= base)
    {
        fraction /= static_cast<float>(base);
        result += fraction * static_cast<float>(index % base);
    }
    return result;
}

// Builds the projection, then offsets it by up to half a pixel in a Halton (2, 3) cycle of 8 while TAA resolves.
void __fastcall JitteredProjection(float* matrix, void*, float fieldOfView, float aspect, float nearPlane, float farPlane)
{
    buildProjection(matrix, fieldOfView, aspect, nearPlane, farPlane);
    if (!temporalResolving.load(std::memory_order_relaxed))
        return;
    const UINT width = renderWidth.load(std::memory_order_relaxed), height = renderHeight.load(std::memory_order_relaxed);
    if (!width || !height)
        return;
    const unsigned index = jitterIndex.fetch_add(1, std::memory_order_relaxed) % 8 + 1;
    // Row-vector clip x gains z * P[8] over w = -z, so the image moves by -P[8] in NDC; NDC y runs up.
    matrix[8] = -2.0f * (Halton(index, 2) - 0.5f) / static_cast<float>(width);
    matrix[9] = 2.0f * (Halton(index, 3) - 0.5f) / static_cast<float>(height);
}

void JitterShadowSnap(float* snap, unsigned index, unsigned resolution)
{
    const float scale = 2.0f / resolution;
    snap[12] += (Halton(index, 2) - 0.5f) * scale;
    snap[13] += (Halton(index, 3) - 0.5f) * scale;
}

// The same snapped matrix feeds both the shadow draw and its projection into the atlas. TAA averages different
// subtexel samples of thin casters across frames, so edges need not live on the very same texel boundary every frame.
void __cdecl JitteredShadowProjection(const float* viewProjection, const float* snapTranslation, float* result)
{
    const auto resolution = ShadowMapResolution();
    const auto phase = jitterIndex.load(std::memory_order_relaxed);
    if (!temporalResolving.load(std::memory_order_relaxed) || !resolution || !phase)
        return multiplyShadowMatrix(viewProjection, snapTranslation, result);
    float snap[16];
    std::memcpy(snap, snapTranslation, sizeof(snap));
    JitterShadowSnap(snap, (phase - 1) % 8 + 1, resolution);
    multiplyShadowMatrix(viewProjection, snap, result);
    static std::atomic<bool> logged{};
    if (!logged.load(std::memory_order_relaxed) && !logged.exchange(true, std::memory_order_relaxed))
    {
        char line[120];
        std::snprintf(line, sizeof(line), "Jittering the sun shadow cascades at %u texels per side for TAA.", resolution);
        Write(line);
    }
}

bool HookShadowProjection()
{
    auto* call = gameImage + kShadowSnapCall;
    LONG relative{};
    std::memcpy(&relative, call + 1, sizeof(relative));
    if (*call != 0xE8 || call + 5 + relative != gameImage + kShadowMatrixMultiply)
        return false;
    multiplyShadowMatrix = reinterpret_cast<MatrixMultiplyFn>(gameImage + kShadowMatrixMultiply);
    DWORD previous{};
    if (!VirtualProtect(call, 5, PAGE_EXECUTE_READWRITE, &previous))
        return false;
    relative = static_cast<LONG>(reinterpret_cast<BYTE*>(&JitteredShadowProjection) - (call + 5));
    std::memcpy(call + 1, &relative, sizeof(relative));
    DWORD unused{};
    VirtualProtect(call, 5, previous, &unused);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    Write("Hooked the shadow projection for TAA jitter.");
    return true;
}

bool HookProjection()
{
    auto* call = gameImage + kProjectionCall;
    buildProjection = reinterpret_cast<ProjectionFn>(gameImage + kProjectionBuilder);
    DWORD previous{};
    if (!VirtualProtect(call, 5, PAGE_EXECUTE_READWRITE, &previous))
        return false;
    const auto relative = static_cast<LONG>(reinterpret_cast<BYTE*>(&JitteredProjection) - (call + 5));
    std::memcpy(call + 1, &relative, sizeof(relative));
    DWORD unused{};
    VirtualProtect(call, 5, previous, &unused);
    FlushInstructionCache(GetCurrentProcess(), call, 5);
    Write("Hooked the camera projection for TAA jitter.");
    return true;
}

template<class Function>
bool HookSlot(DWORD rva, void* hook, Function& original, const char* name)
{
    auto** slot = reinterpret_cast<void**>(gameImage + rva);
    DWORD previous{};
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous))
        return false;
    // Publish the original before the slot points at the hook. Another plugin's hook in the slot is chained.
    original = reinterpret_cast<Function>(*slot);
    InterlockedExchangePointer(slot, hook);
    DWORD unused{};
    VirtualProtect(slot, sizeof(*slot), previous, &unused);
    char line[128];
    std::snprintf(line, sizeof(line), "Hooked %s, previously 0x%p.", name, reinterpret_cast<void*>(original));
    Write(line);
    return true;
}
}

bool InstallSceneFilters(BYTE* image, const SceneFilters& options, LogLine logLine)
{
    scene::filters = options;
    scene::log = logLine;
    scene::gameImage = image;
    scene::compilingFilters = true;
    if (!jc2::QueueLoadingJob(jc2::LoadingPhase::Startup, "GraphicsOptions::CompileSceneFilters", &scene::CompileFilters))
    {
        scene::compilingFilters = false;
        scene::Write("Could not queue the scene filter compile. The filters compile on the first frame.");
    }
    if (!jc2::SubscribeBeforeHud("GraphicsOptions::SceneFilters", &scene::BeforeHud))
        return false;
    scene::Write("Subscribed to the HUD pass.");
    if (options.antiAliasing == 4 && !scene::HookProjection())
        return false;
    if (options.antiAliasing == 4 && !scene::HookShadowProjection())
        scene::Write("Could not hook the shadow projection for TAA jitter.");
    return scene::HookSlot(kEngineScenePasses, reinterpret_cast<void*>(&scene::ScenePasses), scene::scenePasses,
        "the scene passes");
}
}
