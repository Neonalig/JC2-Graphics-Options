#pragma once

#include "Ocean.h"
#include "WaterMap.h"

namespace graphics
{
namespace sources
{
// Light glow quads, the stock "halo" shader pair. The vertex shader builds the stock quad and fog, then pulls the quad
// towards the camera by its radius without changing its screen size, so geometry within the radius in front of the
// light fades it instead of cutting it. SOFT 1 adds the fade, EDGE is its width as a fraction of the radius. Without
// SOFT the stock pair compiles.
constexpr char kGlow[] = R"(
cbuffer Globals : register(b0) { float4 globals[14]; };
cbuffer Instance : register(b1) { float4 world[5]; };
cbuffer Billboard : register(b2) { float4 axes[2]; };
Texture2D image : register(t0);
SamplerState imageSampler : register(s0);
Texture2D<float> sceneDepth : register(t15);

struct Glow
{
    float4 position : SV_Position;
    float3 texcoord : TEXCOORD0;
    float4 color : COLOR0;
#if SOFT
    float radius : TEXCOORD1;
#endif
};

Glow VertexMain(float3 position : POSITION, float4 texcoord : TEXCOORD0, float4 color : COLOR0)
{
    float scale = length(world[0].xyz);
    float3 across = scale * axes[0].xyz * texcoord.z * 32.0;
    float3 up = scale * axes[1].xyz * texcoord.z * 32.0;
    float2 corner = texcoord.xy - 0.5;
    float3 offset = -across * corner.x - up * corner.y;
    float3 p = position.y * world[1].xyz + position.x * world[0].xyz + position.z * world[2].xyz + world[3].xyz + offset;
    float4 clip = p.y * globals[1] + p.x * globals[0] + p.z * globals[2] + globals[3];
    float height = 1.0 - min(p.y * globals[13].z - globals[13].x, globals[13].y);
    float range = clip.w - clip.z;
    Glow glow;
    glow.texcoord = float3(texcoord.xy, range * globals[12].z + (saturate(range * globals[13].w) * height - globals[12].x));
    glow.color = color * world[4];
    glow.position = clip;
#if SOFT
    glow.radius = 0.5 * scale * texcoord.z * 32.0;
    // Clip z is a * w + b for a perspective projection. Scaling x, y and w keeps the screen position.
    float3 zColumn = float3(globals[0].z, globals[1].z, globals[2].z);
    float3 wColumn = float3(globals[0].w, globals[1].w, globals[2].w);
    float a = dot(zColumn, wColumn) / max(dot(wColumn, wColumn), 1e-12);
    float b = globals[3].z - a * globals[3].w;
    float pull = (clip.w - min(glow.radius, 0.5 * clip.w)) / clip.w;
    glow.position = float4(clip.xy * pull, (clip.z - b) * pull + b, clip.w * pull);
#endif
    return glow;
}

float4 PixelMain(Glow glow) : SV_Target
{
    float3 fog = (1.0 - globals[13].xyz) * min(exp2(-glow.texcoord.z), 1.0) + globals[13].xyz;
    float4 texel = image.Sample(imageSampler, glow.texcoord.xy);
    float4 result = float4(fog * glow.color.xyz, texel.x * glow.color.w) * float4(1.0, 1.0, 1.0, texel.w);
    result *= float4(texel.xyz, 0.25);
    result.xyz *= glow.color.w;
#if SOFT
    // Depth 0 means no scene depth is bound: keep the stock look.
    float scene = sceneDepth.Load(int3(glow.position.xy, 0));
    float edge = max(glow.radius * EDGE, 0.05);
    result *= scene > 0.0 ? smoothstep(0.0, 1.0, saturate((scene - glow.position.w) / edge)) : 1.0;
#endif
    return result;
}
)";

#define JC2_STRING(x) #x
#define JC2_STRINGIFY(x) JC2_STRING(x)

// The sea shared by the enhanced water vertex and pixel shaders: a sum of Gerstner waves from ocean::Constants at b6,
// which shrink in shallow water and fade where they are too short for the grid or the pixel.
#define JC2_WATER_OCEAN "\n#define OCEAN_WAVES " JC2_STRINGIFY(GRAPHICS_OCEAN_WAVES) "\n" R"(
#define OCEAN_TOTAL (OCEAN_WAVES * 2)
cbuffer Ocean : register(b6)
{
    float4 oceanWind;
    float4 oceanWeather;
    float4 oceanWaves[OCEAN_TOTAL];
    float4 oceanPhases[OCEAN_TOTAL / 4];
};

struct Sea
{
    float3 offset;   // Displacement in metres, x and y across, z up.
    float2 gradient; // Height slope at the rest position.
    float lift;      // Normal z before normalising: below 1 where crests sharpen.
    float fold;      // 1 minus the surface Jacobian: above 0 where crests bunch up.
    float amplitude; // Sum of the wave heights.
    float lost;      // Slope variance of the waves faded out.
};

// Share of a wave's height kept over water depth metres deep. Waves shrink where they feel the bed.
float Shoal(float k, float depth)
{
    return 1.0 - exp(-1.2 * k * depth);
}

// The sea at a rest position over water depth metres deep. still is the share of the swell held back, 1 on lakes. size
// is the grid spacing or pixel footprint in metres; waves shorter than about four of it fade.
Sea Ocean(float2 position, float depth, float still, float size)
{
    Sea sea;
    sea.offset = 0;
    sea.gradient = 0;
    sea.lift = 1;
    sea.amplitude = 0;
    sea.lost = 0;
    float3 squeeze = 0;
    // Waves steepen as they reach the shore.
    float chop = oceanWeather.w * (1.0 + 1.5 * exp(-0.15 * depth));
    [unroll]
    for (int i = 0; i < OCEAN_TOTAL; ++i)
    {
        float4 wave = oceanWaves[i];
        float height = wave.w * Shoal(wave.z, depth) * (1.0 - still);
        float reach = saturate(2.0 - 1.3 * wave.z * size);
        float a = height * reach;
        sea.lost += wave.z * wave.z * height * height * 0.5 * (1.0 - reach * reach);
        float across = min(chop * a, 1.0 / (wave.z * OCEAN_WAVES));
        float phase = wave.z * dot(wave.xy, position) - oceanPhases[i / 4][i % 4];
        float s, c;
        sincos(phase, s, c);
        sea.offset.xy -= wave.xy * (across * s);
        sea.offset.z += a * c;
        sea.gradient -= wave.xy * (a * wave.z * s);
        sea.lift -= across * wave.z * c;
        squeeze += float3(wave.x * wave.x, wave.y * wave.y, wave.x * wave.y) * (across * wave.z * c);
        sea.amplitude += a;
    }
    sea.fold = 1.0 - ((1.0 - squeeze.x) * (1.0 - squeeze.y) - squeeze.z * squeeze.z);
    return sea;
}
)"

// Water surface, pixel shader by default and vertex shader with VERTEX 1. STANDARD_GRID uses the game's tiled water
// instead of the NVIDIA displacement grid. WATER 0 compiles the stock NVIDIA pair. 1 moves the grid by the sea in
// ocean::Constants at b6, shrinking
// the waves over the water depth from the world water map at t24, and holds the swell back away from open sea and on
// lakes. The pixel shader lights it with GGX sun specular, Schlick fresnel and roughness from the weather and the waves
// lost to distance, colours it by the map's depth in the game's light, absorbs and scatters light through the water
// seen behind it, lights thin crests from behind, rings rain drops, drifts slow ripples on fixed world axes, and draws
// whitecaps, surf that runs in to the shore, and the wake in the Wake constants at b5. 2 also traces screen-space
// reflections through the scene copy. Textures: t1 planar sky reflection, t2 caustics in alpha, t5 scene copy, t6
// foam, t7 hardware depth copy, t9 and t10 wave normals, t11 ripple normals, t24 world water map.
constexpr char kWater[] = R"(
#if WATER >= 1
static const float kSeaLevel = 200.0;
// The sea clock in oceanWeather.z wraps every kClockPeriod seconds.
static const float kClockPeriod = )" JC2_STRINGIFY(GRAPHICS_CLOCK_PERIOD) R"(;
)" JC2_WATER_OCEAN R"(
// The world water map baked from the game's terrain: per texel the terrain height, the distance to land and the
// distance through water to open sea, in metres. Until the map is ready the water reads as deep open sea everywhere.
Texture2D worldWater : register(t)" JC2_STRINGIFY(GRAPHICS_WATER_MAP_SLOT) R"();
static const float kMapSize = )" JC2_STRINGIFY(GRAPHICS_WATER_MAP_SIZE) R"(.0;
static const float kMapTexel = )" JC2_STRINGIFY(GRAPHICS_WATER_MAP_TEXEL) R"(.0;

// The water map at a world x and z, filtered between texels.
float4 WorldWater(float2 position)
{
    uint width, height;
    worldWater.GetDimensions(width, height);
    if (width == 0)
        return float4(-1000.0, 10000.0, 0.0, 10000.0);
    float2 texel = (position + kMapSize * kMapTexel * 0.5) / kMapTexel - 0.5;
    float2 base = floor(texel), along = texel - base;
    int2 i = int2(clamp(base, 0.0, kMapSize - 2.0));
    float4 a = worldWater.Load(int3(i, 0)), b = worldWater.Load(int3(i + int2(1, 0), 0));
    float4 c = worldWater.Load(int3(i + int2(0, 1), 0)), d = worldWater.Load(int3(i + int2(1, 1), 0));
    return lerp(lerp(a, b, along.x), lerp(c, d, along.x), along.y);
}

// Share of the sea's swell that reaches water this far through water from open sea, in metres.
float OpenSea(float seaDistance)
{
    return exp(-seaDistance / 1500.0);
}

// Metres from the coast, positive seaward. Whole cycles keep the 256 second clock seamless.
float ShorePhase(float2 p, float shore)
{
    float turn = oceanWeather.z * (6.283185 / kClockPeriod);
    float bend = sin(dot(p, float2(0.063, 0.041)) - turn * 9) * 0.086 +
        sin(dot(p, float2(-0.095, 0.146)) + turn * 13) * 0.036;
    return shore * 0.043 + max(0, shore) * (0.014 - 0.011 * oceanWind.w) + turn * (47.0 / 6.283185) + bend;
}

float Surf(float4 map, float lake)
{
    return (1 - lake) * OpenSea(map.z) * (1 - smoothstep(18, 58, abs(map.w))) *
        (1 - smoothstep(1.5, 5, kSeaLevel - map.x)) * smoothstep(0, 3, oceanWind.z);
}

float ShoreHeight(float2 p, float4 map, float lake)
{
    float roller = cos(6.283185 * ShorePhase(p, map.w));
    float set = 0.81 + 0.19 * sin(oceanWeather.z * (16 * 6.283185 / kClockPeriod) + dot(p, float2(0.03, -0.045)));
    float amplitude = set * (0.29 + 0.14 * oceanWind.w);
    float crest = (roller + 0.21 * (2 * roller * roller - 1)) * amplitude;
    // Let the sheet thin uphill instead of leaving isolated pools behind a retreating wave.
    float angle = 6.283185 * (ShorePhase(p, 0) - 0.16);
    float reach = amplitude * (0.31 + 0.95 * cos(angle) - 0.11 * sin(2 * angle));
    float sheet = min(0.46, reach + map.w * 0.024);
    return Surf(map, lake) * lerp(sheet, max(crest, min(0, map.x - kSeaLevel) * 0.42), smoothstep(0, 6, map.w));
}
#endif
#if STANDARD_GRID
// Keep the first five interpolators compatible with the stock stereo pass.
struct TileSurface
{
    float4 position : SV_Position;
    float4 tileUv : TEXCOORD0;
    float4 reflectionFog : TEXCOORD1;
    float4 blend : TEXCOORD2;
    float3 halfway : TEXCOORD3;
    float4 eyeDepth : TEXCOORD4;
    float3 view : TEXCOORD5;
    float4 water : TEXCOORD6;
    float4 rest : TEXCOORD7;
};
#endif
#if VERTEX
cbuffer Globals : register(b0) { float4 globals[14]; };
cbuffer Reflection : register(b1) { float4 mirror[5]; };
#if STANDARD_GRID
cbuffer Tile : register(b2) { float4 tile; };
#else
cbuffer Waves : register(b2) { float4 waves[4]; };
cbuffer World : register(b3) { float4 world[3]; };
Texture2D displacement : register(t0);
Texture2D detailDisplacement : register(t1);
Texture2D rippleHeights : register(t2);
SamplerState displacementSampler : register(s0);
SamplerState detailSampler : register(s1);
SamplerState rippleSampler : register(s2);
#endif

struct Surface
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float3 view : TEXCOORD1;
    float4 foamUv : TEXCOORD2;
    float4 blend : TEXCOORD3;
    float4 halfway : TEXCOORD4;
    float3 projected : TEXCOORD5;
#if WATER >= 1
    float4 water : TEXCOORD6; // Lake share, distance to land in metres, swell-free share, water depth in metres.
    float4 rest : TEXCOORD7;  // Rest position, crest height from -1 to 1, crest folding.
#endif
};

#if STANDARD_GRID
TileSurface VertexMain(float2 vertex : TEXCOORD0)
#else
Surface VertexMain(float4 vertex : POSITION)
#endif
{
    Surface output;
#if STANDARD_GRID
    // The stock tiles overlap by 0.5% to hide cracks between different grid densities.
    float2 plane = vertex * tile.w * 1.005 + tile.xz - tile.w * 0.0025;
    float3 p = float3(plane, tile.y);
    float3 offset = 0;
    float3 camera = globals[4].xzy;
#else
    float3 p;
    p.x = dot(vertex, world[0]);
    p.y = dot(vertex, world[1]);
    float2 fromCamera = p.xy - waves[0].xy;
    float weight = saturate(waves[2].x * sqrt(dot(fromCamera, fromCamera)) + waves[2].y);
    float2 uv = p.xy * waves[0].w + waves[1].x;
    float2 waveUv = uv * (0.0 < weight ? 1.0 : 0.0);
    float3 lift = displacement.SampleLevel(displacementSampler, waveUv, 0).xyz;
    lift = detailDisplacement.SampleLevel(detailSampler, waveUv * waves[2].w + waves[3].x, 0).xyz + lift;
    float2 rippleUv = uv * waves[1].y;
    output.uv = uv;
    float ripple = rippleHeights.SampleLevel(rippleSampler, rippleUv * 0.59 + waves[1].zw, 0).x * 11.085;
    ripple = rippleHeights.SampleLevel(rippleSampler, rippleUv * 1.12 + waves[1].zw, 0).x * 9.2371 + ripple;
    ripple = rippleHeights.SampleLevel(rippleSampler, rippleUv * 0.23 + waves[1].zw, 0).x * 15.043 + ripple;
    ripple *= waves[2].z;
    float3 offset = weight * (lift - float3(0.0, 0.0, ripple)) + float3(0.0, 0.0, ripple);
    p.z = dot(vertex, world[2]);
    float3 camera = waves[0].xyz;
#endif
#if WATER >= 1
    float3 rest = p;
    float far = length(camera.xy - p.xy);
    float4 map = WorldWater(rest.xy);
    float depth = max(rest.z - map.x, 0.0);
    float lake = saturate((rest.z - kSeaLevel - 2.0) / 3.0);
    // Swell comes in from open sea: it fades up estuaries and into sheltered bays, and lakes above the sea carry none.
    float still = 1.0 - OpenSea(map.z) * (1.0 - lake);
    // The grid coarsens with distance; past 2 km the waves ease to half height so the horizon stays calm.
    Sea sea = Ocean(rest.xy, depth, still, max(1.5, far * 0.01));
    float easing = lerp(1.0, 0.5, saturate((far - 2000.0) / 4000.0));
    offset += sea.offset * easing;
    offset.z += ShoreHeight(rest.xy, map, lake);
    output.water = float4(lake, map.y, still, depth);
    output.rest = float4(rest.xy, sea.offset.z / max(sea.amplitude, 0.05), sea.fold * easing);
#endif
    p += offset;
    output.blend.y = offset.z;
    float4 clip = p.z * globals[1];
    clip = p.x * globals[0] + clip;
    clip = p.y * globals[2] + clip;
    clip += globals[3];
    output.position = clip;
    float depthAlong = clip.w - clip.z;
    output.view = camera - p;
    float height = 1.0 - min(p.z * globals[13].z - globals[13].x, globals[13].y);
    float fade = saturate(depthAlong * globals[13].w);
    output.foamUv.w = depthAlong * globals[12].z + (fade * height - globals[12].x);
    output.halfway.w = depthAlong;
    output.foamUv.xy = p.xy;
    float3 toEye = globals[4].xzy - p;
    float squared = dot(toEye, toEye);
    float inverse = rsqrt(squared);
    float distance = squared * inverse;
    float3 halfway = toEye * inverse + mirror[0].xzy;
    float near = 1.0 / (distance * 0.045 + 1.0);
    output.blend.x = near * near;
    output.foamUv.z = saturate((distance - 30.0) * 0.012);
    output.blend.zw = 0;
#if WATER >= 1
    output.blend.z = sea.offset.z * easing;
#endif
    output.halfway.xyz = normalize(halfway);
    output.projected = p.z * mirror[2].xyw;
    output.projected = p.x * mirror[1].xyw + output.projected;
    output.projected = p.y * mirror[3].xyw + output.projected;
    output.projected += mirror[4].xyw;
#if STANDARD_GRID
    TileSurface surface;
    surface.position = clip;
    float fadeDetail = 1.0 / (distance * 0.02 + 1.0);
    surface.tileUv = float4(p.xy, saturate((distance - 30.0) * 0.002), min(3.0 * fadeDetail, 1.0));
    surface.reflectionFog = float4(output.projected, output.foamUv.w);
    surface.blend = float4(fadeDetail * fadeDetail, offset.z * 4.0, 0, 0);
    surface.halfway = output.halfway.xyz;
    surface.eyeDepth = float4(toEye.xzy * inverse, depthAlong);
    surface.view = output.view;
    surface.water = output.water;
    surface.rest = output.rest;
    return surface;
#else
    return output;
#endif
}
#else
cbuffer Globals : register(b0) { float4 globals[15]; };
#if DISTANT_WATER
cbuffer Material : register(b1) { float4 material[3]; };
#else
cbuffer Material : register(b1) { float4 material[7]; };
#endif
cbuffer Waves : register(b2) { float4 waves[3]; };
Texture2D reflection : register(t1);
Texture2D caustics : register(t2);
Texture2D scene : register(t5);
Texture2D foam : register(t6);
Texture2D depth : register(t7);
Texture2D waveNormals : register(t9);
Texture2D detailNormals : register(t10);
Texture2D rippleNormals : register(t11);
SamplerState reflectionSampler : register(s1);
SamplerState causticSampler : register(s2);
SamplerState sceneSampler : register(s5);
SamplerState foamSampler : register(s6);
SamplerState depthSampler : register(s7);
SamplerState waveSampler : register(s9);
SamplerState detailSampler : register(s10);
SamplerState rippleSampler : register(s11);
#if WATER >= 1
// The water texture pack, tiled in world metres.
Texture2D packDetailA : register(t12);
Texture2D packDetailB : register(t13);
Texture2D packFoam : register(t14);
Texture2D packShore : register(t15);
Texture2D packCaustics : register(t16);
Texture2D packNoise : register(t17);
Texture2D packRipples : register(t18);
Texture2D packFoamBody : register(t19);
Texture2D packShoreWave : register(t20);
Texture2D packFoamDetail : register(t21);
Texture2D packRays : register(t22);
SamplerState packSampler : register(s15);
#endif

static const float3 kLuma = float3(0.2125, 0.7154, 0.0721);

struct Surface
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float3 view : TEXCOORD1;
    float4 foamUv : TEXCOORD2;
    float4 blend : TEXCOORD3;
    float4 halfway : TEXCOORD4;
    float3 projected : TEXCOORD5;
#if WATER >= 1
    float4 water : TEXCOORD6;
    float4 rest : TEXCOORD7;
#endif
};

struct Output
{
    float4 color : SV_Target0;
    float4 copy : SV_Target1;
};

float LinearDepth(float raw)
{
    return 1.0 / (raw * material[1].x + material[1].y);
}

#if WATER >= 1
// Wake trails, one per source, each 16 samples newest first: world x and z, age in seconds, speed in m/s. Then its
// terms: sample count, hull half-width, reach from the newest sample, lifetime in seconds.
static const int kWakeSources = 4;
cbuffer Wake : register(b5) { float4 wakeData[kWakeSources * 17]; };
#define wakeTrail(i) wakeData[base + (i)]
#define wakeTerms wakeData[base + 16]

float Square(float value)
{
    return value * value;
}

// Returns the wake's foam at a point on the water and adds its ripple slope. Behind the source a turbulent stripe as
// wide as the hull and two Kelvin arms spread at about 19.5 degrees, fading with age; ahead of it a bow wave that grows
// with speed.
float WakeOf(int base, float2 position, inout float2 slope)
{
    float count = wakeTerms.x;
    [branch]
    if (count < 2.0 || distance(position, wakeTrail(0).xy) > wakeTerms.z)
        return 0.0;
    float width = wakeTerms.y;
    // The trail segment closest to the point.
    float best = 1e9;
    float2 closest = 0, along = 0;
    float age = 0, speed = 0;
    [loop]
    for (int i = 0; i < 15; ++i)
    {
        if (i + 1 >= count)
            break;
        float4 a = wakeTrail(i), b = wakeTrail(i + 1);
        float2 step = b.xy - a.xy;
        float length2 = dot(step, step);
        float t = length2 > 1e-4 ? saturate(dot(position - a.xy, step) / length2) : 0.0;
        float2 c = a.xy + step * t;
        float d = distance(position, c);
        if (d < best)
        {
            best = d;
            closest = c;
            along = length2 > 1e-4 ? step * rsqrt(length2) : 0;
            age = lerp(a.z, b.z, t);
            speed = lerp(a.w, b.w, t);
        }
    }
    float moving = saturate((speed - 0.5) / 4.0);
    float life = Square(saturate(1.0 - age / wakeTerms.w));
    float spread = width + age * speed * 0.35;
    float lateral = best;
    float centre = exp(-Square(lateral / (width * (1.0 + age * 0.6))));
    float armWidth = 0.35 + age * 0.35;
    float arm = exp(-Square((lateral - spread) / armWidth));
    // Ahead of the newest sample the trail fades out over a hull width, so its end is rounded rather than cut; the bow
    // wave covers the water there.
    float2 heading = -normalize(wakeTrail(1).xy - wakeTrail(0).xy + float2(1e-5, 0));
    float2 fromHead = position - wakeTrail(0).xy;
    float ahead = max(dot(fromHead, heading), 0.0);
    float trail = (centre * 0.9 + arm * 0.7) * moving * life * exp(-Square(ahead / max(width, 0.1)));
    // Ripples running out across the arms.
    float2 side = lateral > 1e-3 ? (position - closest) / lateral : 0;
    float rippleEnvelope = exp(-Square((lateral - spread) / (armWidth * 3.0))) * moving * life;
    float phase = (lateral - spread) * 5.0;
    slope -= side * (0.06 * 5.0 * cos(phase) * rippleEnvelope);
    // Bow wave: a ring around the front of the hull, stronger with speed.
    float headSpeed = wakeTrail(0).w;
    float ring = exp(-Square((length(fromHead) - width * 1.2) / (width * 0.5)));
    float front = saturate(dot(fromHead, heading) / max(width, 0.1) + 0.6);
    float bow = ring * front * saturate((headSpeed - 1.0) / 8.0);
    slope -= normalize(fromHead + 1e-5) * (0.4 * bow * cos(length(fromHead) * 4.0));
    return saturate(max(trail, bow));
}
#undef wakeTrail
#undef wakeTerms

// The foam of every wake source at a point, adding their ripple slopes.
float Wake(float2 position, inout float2 slope)
{
    float foam = 0.0;
    [loop]
    for (int s = 0; s < kWakeSources; ++s)
        foam = max(foam, WakeOf(s * 17, position, slope));
    return foam;
}

float Hash(float2 p)
{
    p = frac(p * float2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return frac((p.x + p.y) * p.x);
}

// Slope of a pack normal map texel: XY stored as n * 0.5 + 0.5, X along +U and Y along +V. Steeper than about 70
// degrees is held there, so a texel off the unit sphere stays finite.
float2 PackSlope(float2 texel)
{
    float2 n = saturate(texel) * 2.0 - 1.0;
    return n / max(sqrt(saturate(1.0 - dot(n, n))), 0.35);
}

// One detail layer: a pack normal map at a scale in tiles per metre, turned by angle and carried along its turned U
// axis at speed in metres per second. The drift is rounded to whole tiles per clock period, so the clock wrapping
// never jumps the texture. Returns the world slope.
float2 DetailLayer(Texture2D map, float2 position, float scale, float angle, float speed, float clock)
{
    float2 axisU = float2(cos(angle), sin(angle)), axisV = float2(-axisU.y, axisU.x);
    float rate = max(round(speed * scale * kClockPeriod), 1.0) / kClockPeriod;
    float2 uv = float2(dot(position, axisU) * scale - rate * clock, dot(position, axisV) * scale);
    float2 slope = PackSlope(map.Sample(packSampler, uv).xy);
    return slope.x * axisU + slope.y * axisV;
}

// A noise map's value scaled by its own average, so packs with dark or bright noise give the same spread around 0.5.
float PackNoise(float2 uv)
{
    float average = packNoise.SampleLevel(packSampler, 0.5, 16.0).x;
    return saturate(packNoise.Sample(packSampler, uv).x * 0.5 / max(average, 0.02));
}

// Rain drops from the pack's drop atlas: RG ring direction from the drop centre, B time offset, A falloff. Two layers
// of drops at unrelated scales, sampled at mip 0.
float2 RainDrops(float2 position, float rain, float clock)
{
    float2 slope = 0;
    [unroll]
    for (int layer = 0; layer < 2; ++layer)
    {
        float4 drop = packRipples.SampleLevel(packSampler, position * (layer ? 1.37 : 2.1) + layer * 0.37, 0.0);
        float age = frac(drop.b + clock * (layer ? 0.83 : 1.0));
        float lifetime = age - 1.0 + drop.a;
        float fade = saturate(0.2 + rain * 0.8 - age);
        float wave = drop.a * fade * sin(clamp(lifetime * 9.0, 0.0, 3.0) * 3.14159);
        slope += (drop.rg * 2.0 - 1.0) * wave * 0.8;
    }
    return slope;
}

// The game's wave and ripple normal textures at a wave and ripple coordinate, blended as the stock shader does.
float2 Detail(float2 waveUv, float2 rippleUv, float waveWeight)
{
    float2 wave = waves[1].w * detailNormals.Sample(detailSampler, waveUv * waves[1].z + waves[2].x).xy +
        waveNormals.Sample(waveSampler, waveUv).xy;
    float2 ripple = rippleNormals.Sample(rippleSampler, rippleUv * 0.59 + waves[0].zw).xy * 0.42227;
    ripple = rippleNormals.Sample(rippleSampler, rippleUv * 1.12 + waves[0].zw).xy * 0.36948 + ripple;
    ripple = rippleNormals.Sample(rippleSampler, rippleUv * 0.23 + waves[0].zw).xy * 0.58062 + ripple;
    return waveWeight * (wave - ripple * waves[2].y) + ripple * waves[2].y;
}
#endif

#if WATER >= 2 && !DISTANT_WATER
float4x4 Inverse(float4x4 m)
{
    float4 c0 = m[0], c1 = m[1], c2 = m[2], c3 = m[3];
    float s0 = c0.x * c1.y - c1.x * c0.y, s1 = c0.x * c1.z - c1.x * c0.z, s2 = c0.x * c1.w - c1.x * c0.w;
    float s3 = c0.y * c1.z - c1.y * c0.z, s4 = c0.y * c1.w - c1.y * c0.w, s5 = c0.z * c1.w - c1.z * c0.w;
    float t5 = c2.z * c3.w - c3.z * c2.w, t4 = c2.y * c3.w - c3.y * c2.w, t3 = c2.y * c3.z - c3.y * c2.z;
    float t2 = c2.x * c3.w - c3.x * c2.w, t1 = c2.x * c3.z - c3.x * c2.z, t0 = c2.x * c3.y - c3.x * c2.y;
    float det = s0 * t5 - s1 * t4 + s2 * t3 + s3 * t2 - s4 * t1 + s5 * t0;
    float4x4 r;
    r[0] = float4(c1.y * t5 - c1.z * t4 + c1.w * t3, -c0.y * t5 + c0.z * t4 - c0.w * t3,
                  c3.y * s5 - c3.z * s4 + c3.w * s3, -c2.y * s5 + c2.z * s4 - c2.w * s3);
    r[1] = float4(-c1.x * t5 + c1.z * t2 - c1.w * t1, c0.x * t5 - c0.z * t2 + c0.w * t1,
                  -c3.x * s5 + c3.z * s2 - c3.w * s1, c2.x * s5 - c2.z * s2 + c2.w * s1);
    r[2] = float4(c1.x * t4 - c1.y * t2 + c1.w * t0, -c0.x * t4 + c0.y * t2 - c0.w * t0,
                  c3.x * s4 - c3.y * s2 + c3.w * s0, -c2.x * s4 + c2.y * s2 - c2.w * s0);
    r[3] = float4(-c1.x * t3 + c1.y * t1 - c1.z * t0, c0.x * t3 - c0.y * t1 + c0.z * t0,
                  -c3.x * s3 + c3.y * s1 - c3.z * s0, c2.x * s3 - c2.y * s1 + c2.z * s0);
    return r / det;
}

Texture2D<float> linearScene : register(t23);

// Distance along the camera axis of the opaque scene at uv: the full-size linear depth when one is bound, else the
// hardware depth copy.
float SceneDistance(float2 uv)
{
    uint width, height;
    linearScene.GetDimensions(width, height);
    [branch]
    if (width > 0)
        return linearScene.SampleLevel(depthSampler, uv, 0);
    return LinearDepth(depth.SampleLevel(depthSampler, uv, 0).x);
}

// Marches the reflected ray through the scene depth and returns the scene colour it hits, with the hit's confidence
// in alpha. material[3] to [6] map (ndc x, ndc y, hardware depth, 1) to homogeneous world space. Steps grow with
// distance from a per-pixel offset, and a hit is refined by bisection, so hit edges are smooth rather than banded.
// Hits near the screen edges, far along the ray or facing back to the camera fade out. The sky is never hit.
float4 TraceReflection(float2 screen, float2 pixel, float waterDepth, float3 normal)
{
    float4x4 toWorld = float4x4(material[3], material[4], material[5], material[6]);
    float4x4 toScreen = Inverse(toWorld);
    float raw = (1.0 / waterDepth - material[1].y) / material[1].x;
    float4 start = mul(float4(screen.x * 2.0 - 1.0, 1.0 - screen.y * 2.0, raw, 1.0), toWorld);
    float3 origin = start.xyz / start.w;
    float3 view = normalize(origin - globals[5].xyz);
    float3 ray = reflect(view, normalize(lerp(float3(0, 1, 0), normal, 0.6)));
    if (ray.y <= 0.0)
        return 0;
    float jitter = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
    float stride = 0.3, travel = stride * jitter, previous = 0.0;
    [loop]
    for (int i = 0; i < 24; ++i)
    {
        previous = travel;
        stride *= 1.28;
        travel += stride;
        float4 clip = mul(float4(origin + ray * travel, 1.0), toScreen);
        if (clip.w <= 0.0)
            break;
        float3 ndc = clip.xyz / clip.w;
        float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        if (any(uv < 0.0) || any(uv > 1.0))
            break;
        float behind = LinearDepth(ndc.z) - SceneDistance(uv);
        if (behind <= 0.0)
            continue;
        // Passed behind something: thin enough to be the surface the ray met, or the ray runs on behind it.
        if (behind > max(stride * 1.5, 0.5))
            continue;
        float low = previous, high = travel;
        [unroll]
        for (int k = 0; k < 5; ++k)
        {
            float middle = 0.5 * (low + high);
            float4 m = mul(float4(origin + ray * middle, 1.0), toScreen);
            float3 mn = m.xyz / m.w;
            float2 mu = float2(mn.x * 0.5 + 0.5, 0.5 - mn.y * 0.5);
            if (LinearDepth(mn.z) > SceneDistance(mu))
                high = middle;
            else
                low = middle;
        }
        float4 hit = mul(float4(origin + ray * high, 1.0), toScreen);
        float2 hitUv = float2(hit.x / hit.w * 0.5 + 0.5, 0.5 - hit.y / hit.w * 0.5);
        float2 border = saturate(min(hitUv, 1.0 - hitUv) * 10.0);
        float fade = border.x * border.y * (1.0 - smoothstep(0.6, 1.0, i / 24.0)) * saturate(ray.y * 8.0) *
            saturate(1.0 - 4.0 * dot(ray, -view));
        return float4(scene.SampleLevel(sceneSampler, hitUv, 0).rgb, fade);
    }
    return 0;
}
#endif

#if WATER >= 1
#if STANDARD_GRID
Output main(TileSurface tile)
{
    Surface input = (Surface)0;
    input.position = tile.position;
    input.view = tile.view;
    input.foamUv = float4(tile.tileUv.xy, saturate((length(tile.view) - 30.0) * 0.012), tile.reflectionFog.w);
    input.blend = tile.blend;
    input.halfway.w = tile.eyeDepth.w;
    input.projected = tile.reflectionFog.xyz;
    input.water = tile.water;
    input.rest = tile.rest;
#else
Output main(Surface input)
{
#endif
    // Vectors in the water frame: x and y are world x and z, z is up.
    float3 toEye = input.view;
    float distance = length(toEye);
    float3 eye = toEye / max(distance, 1e-3);
    float3 sun = normalize(material[2].xzy);
    float footprint = max(length(fwidth(input.foamUv.xy)), 1e-3);
    float storm = oceanWind.w, rain = oceanWeather.x, clock = oceanWeather.z;
    float lake = input.water.x, still = input.water.z, waterDepth = input.water.w;
    float4 map = WorldWater(input.rest.xy);
    // Different tile densities interpolate different depths at the same edge. Use one bed for both.
    if (map.x > -1000 && lake == 0)
    {
        waterDepth = max(kSeaLevel - map.x, 0);
        still = 1 - OpenSea(map.z);
    }
    float2 slope = float2(WorldWater(input.rest.xy + float2(8, 0)).w - WorldWater(input.rest.xy - float2(8, 0)).w,
        WorldWater(input.rest.xy + float2(0, 8)).w - WorldWater(input.rest.xy - float2(0, 8)).w) / 16;
    float2 seaward = dot(slope, slope) > 1e-6 ? normalize(slope) : float2(0, 1);
    float surf = Surf(map, lake);
    float phase = ShorePhase(input.rest.xy, map.w);

    // Swell and wind waves, per pixel at the rest position.
    Sea sea = Ocean(input.rest.xy, waterDepth, still, footprint * 2.0);
    float2 gradient = sea.gradient;
    float theta = 6.283185 * phase;
    gradient -= slope * (0.29 + storm * 0.14) * surf * smoothstep(0, 6, map.w) *
        (0.36 - 0.07 * storm) * (sin(theta) + 0.42 * sin(2 * theta));

#if !STANDARD_GRID
    // Only NVIDIA supplies the extra normal textures and the slope scale in b2.
    float reach = waves[1].x * length(input.view.xy) + waves[1].y;
    float waveWeight = min(max(reach * (reach * reach), 0.0), 0.8);
    float2 waveUv = (waveWeight > 0.0 ? 1.0 : 0.0) * input.uv;
    // A second layer, turned and rescaled by irrational amounts, blends in by a slow world-space mask so the texture
    // tiling never lines up into a pattern.
    static const float2x2 kTurn = float2x2(0.8253, -0.5646, 0.5646, 0.8253);
    float2 turnedUv = mul(kTurn, input.uv) * 1.37 + 0.31;
    float2 turned = mul(Detail(turnedUv * (waveWeight > 0.0 ? 1.0 : 0.0), turnedUv * waves[0].y, waveWeight), kTurn);
    float mask = PackNoise(input.foamUv.xy * 0.0071 + 0.17);
    float2 detail = lerp(Detail(waveUv, input.uv * waves[0].y, waveWeight), turned, smoothstep(0.25, 0.75, mask));
    detail *= lerp(0.7, 1.4, storm) * 0.4;
    gradient -= detail / waves[0].x;
#endif
    // Pack detail at four unrelated scales, each on fixed axes and drifting slowly along its own, so ripples cross
    // each other without the surface sliding any one way. Fixed axes and speeds keep each layer's texture coordinates
    // the same at every world point and only moving with the clock. A slow noise swells and calms patches of it.
    float patchy = lerp(0.55, 1.35, PackNoise(input.foamUv.xy * 0.013 + 0.51));
    float2 packDetail = DetailLayer(packDetailA, input.foamUv.xy, 1.0, 0.3, 0.12, clock) * 0.10 +
        DetailLayer(packDetailA, input.foamUv.xy, 0.37, 2.4, 0.16, clock) * 0.12 +
        DetailLayer(packDetailB, input.foamUv.xy, 0.137, 4.1, 0.2, clock) * 0.14 +
        DetailLayer(packDetailB, input.foamUv.xy, 0.051, 5.6, 0.25, clock) * 0.12;
    // Past a few hundred metres the ripples are finer than a pixel: they only speckle the reflection, so they fade out.
    packDetail *= patchy * lerp(0.6, 1.5, storm) * lerp(1.0, 0.7, still) * (1.0 - smoothstep(200.0, 1200.0, distance));
    float2 wakeSlope = 0;
    float wakeFoam = Wake(input.foamUv.xy, wakeSlope);
    gradient -= wakeSlope;
    gradient -= packDetail;
    gradient += RainDrops(input.foamUv.xy, rain, clock) * step(0.01, rain) * saturate(1.5 - footprint * 10.0);
    // min and max return the other operand for a NaN, so the clamp also keeps a NaN off the screen.
    gradient = clamp(gradient, -4.0, 4.0);
    float3 normal = normalize(float3(-gradient, max(sea.lift, 0.2)));

    // Roughness from the wind, the rain and the slopes too fine for the pixel: the waves the pixel lost and the spread
    // of normals across it, so distant glints widen into a soft path instead of streaking.
    float3 normalSpread = fwidth(normal);
    float variance = dot(normalSpread, normalSpread);
    float roughness = saturate(0.05 + 0.07 * storm + 0.2 * rain + sqrt(sea.lost) * 0.8 + saturate(distance / 4000.0) * 0.12);
    roughness = sqrt(saturate(roughness * roughness + min(variance * 0.5, 0.1)));

    // Water body: refracted bed, absorbed and scattered along the path through the water.
    float2 screen = input.position.xy * globals[8].zw;
    float surfaceDepth = input.halfway.w;
    float sceneHere = LinearDepth(depth.Sample(depthSampler, screen).x);
    float thickness = sceneHere - surfaceDepth;
    float2 refractUv = screen + normal.xy * material[1].w * input.blend.x * saturate(thickness * 0.5);
    float rawBed = depth.Sample(depthSampler, refractUv).x;
    float bedDistance = LinearDepth(rawBed);
    if (bedDistance < surfaceDepth)
    {
        refractUv = screen;
        rawBed = depth.Sample(depthSampler, screen).x;
        bedDistance = sceneHere;
    }
    float3 bedColor = scene.Sample(sceneSampler, refractUv).rgb * float3(0.8, 0.97, 0.98);
#if !DISTANT_WATER
    // Only the full material supplies the inverse projection for caustics and traced reflections.
    float2 ndc = float2(refractUv.x, 1.0 - refractUv.y) * 2.0 - 1.0;
    float4 bed = rawBed * material[5] + (ndc.y * material[4] + ndc.x * material[3]) + material[6];
    bed.xyz /= bed.w;
    float2 causticUv = -bed.y * 0.25 + bed.xz;
    float caustic = packCaustics.Sample(packSampler, causticUv * 0.3).x * 0.5 +
        packCaustics.Sample(packSampler, causticUv * 0.11 + 0.37).x;
    caustic += caustic;
    float bedBelow = max(thickness, 0.0) * max(toEye.z, 0.5) / max(surfaceDepth, 1e-3);
    // Caustics focus a little below the surface and fade out by 5 to 8 m.
    float clearShallows = saturate(bedBelow * 3.0) * (1.0 - smoothstep(5.0, 8.0, bedBelow)) * 0.5 * (1.0 - 0.85 * lake);
    bedColor *= saturate(saturate(200.0 - bed.y) * (1.0 - input.foamUv.z)) * (caustic * caustic * caustic) * 0.35 * clearShallows + 1.0;
#endif
    float toSurface = max(surfaceDepth, 1e-3);
    float path = max(bedDistance - surfaceDepth, 0.0) * distance / toSurface;
    float below = max(thickness, 0.0) * max(toEye.z, 0.5) / toSurface;
    // Lakes above the sea and river channels far up from open sea carry silt: they absorb faster and scatter green-brown.
    float river = smoothstep(600.0, 2000.0, map.z) * (1.0 - smoothstep(150.0, 400.0, map.y));
    float inland = max(lake, river);
    float turbidity = lerp(1.6, 2.2, inland);
    // Sea water is clear: sand shows through 10 m of it, losing red first, which is the turquoise over sand. Silt takes
    // the blue first, so the bed of a river or lake shows green-brown.
    float3 transmit = exp2(-path * globals[14].w * turbidity * lerp(float3(0.8, 0.17, 0.13), float3(1.3, 1.1, 1.7), inland));
    // The game's water colour sets the brightness and the sun and ambient light set the hue. The share of the light that
    // is direct sun sets how vivid the water is, so it greys and dims at night, under cloud and in storms.
    float3 sunLit = globals[3].xyz * saturate(-globals[4].y);
    float3 light = sunLit + globals[10].xyz;
    float lightLuma = max(dot(light, kLuma), 1e-4);
    float sunShare = saturate(dot(sunLit, kLuma) / lightLuma) * (1.0 - 0.6 * storm);
    float3 tint = lerp(1.0, light / lightLuma, 0.6) * dot(globals[14].xyz, kLuma);
    // The bed depth from the world map grades the colour: turquoise over sand, teal by 15 m, navy past 50 m.
    float3 shallow = lerp(float3(0.22, 0.85, 0.82), float3(0.42, 0.5, 0.3), inland) * lerp(1.0, 2.0, sunShare) * tint;
    float3 middle = lerp(float3(0.04, 0.42, 0.6), float3(0.22, 0.26, 0.15), inland) * lerp(1.0, 1.4, sunShare) * tint;
    float3 deep = lerp(float3(0.03, 0.14, 0.28), float3(0.1, 0.12, 0.08), inland) * tint;
    float3 scatter = lerp(lerp(shallow, middle, smoothstep(2.0, lerp(15.0, 5.0, inland), waterDepth)), deep,
        smoothstep(lerp(12.0, 5.0, inland), 50.0, waterDepth));
    scatter = lerp(dot(scatter, kLuma).xxx, scatter, lerp(0.35, 1.0, sunShare));
    // Storms stir the water grey-green.
    scatter = lerp(scatter, dot(scatter, kLuma) * float3(0.85, 1.0, 1.0), 0.4 * storm);
    float3 under = bedColor * transmit + scatter * (1.0 - transmit);
    // Shafts of sunlight in the water body, drifting slowly.
    float rays = packRays.Sample(packSampler, (input.foamUv.xy - sun.xy * min(below, 10.0)) * 0.04 + clock * (3.0 / kClockPeriod)).x;
    under += scatter * (1.0 - transmit) * rays * 0.35 * saturate(sun.z * 4.0) * (1.0 - inland);
    // Sun through the thin tops of crests, strongest looking towards the sun.
    float3 sunLight = material[0].xyz * 0.25;
    float crest = saturate(input.rest.z * 0.5 + 0.5);
    float through = pow(saturate(dot(eye, -normalize(sun + normal * 0.6))), 4.0) * crest * crest + 0.1 * crest;
    under += shallow * sunLight * through * saturate(sun.z * 4.0) * 0.6;
    // Wave faces turned to the sun take more light into the body than the backs, which shows the relief from above.
    float2 toSun = sun.xy / max(length(sun.xy), 1e-3);
    under *= 1.0 + clamp(dot(-gradient, toSun) * 0.8, -0.3, 0.3) * saturate(sun.z * 4.0);

    // Reflection: the game's planar sky reflection, blurred by roughness, and traced scene reflections.
    float2 reflectUv = normal.xy * material[1].z * 1.5 / (1.0 + distance / 300.0) +
        (input.projected.xy / input.projected.z + float2(0.0, -0.01));
    float4 sky = reflection.SampleBias(reflectionSampler, reflectUv, roughness * 6.0);
    sky.rgb *= 0.9;
#if WATER >= 2 && !DISTANT_WATER
    // Traced only where the reflection shows: Schlick's term over the game's reflection.
    float shows = (1.0 - roughness) * pow(1.0 - saturate(dot(normal, eye)), 5.0) * (1.0 - sky.w);
    if (shows > 0.02)
    {
        float4 traced = TraceReflection(screen, input.position.xy, input.halfway.w, normal.xzy);
        sky.rgb = lerp(sky.rgb, traced.rgb * 0.85, traced.a);
    }
#endif
    float clear = 1.0 - sky.w;
    // Fresnel takes the waves the pixel resolves: far off, a slope tipped towards the eye would show the dark deep body
    // in specks through the sky reflection.
    float facing = saturate(dot(normalize(lerp(normal, float3(0.0, 0.0, 1.0), saturate(distance / 1500.0) * 0.6)), eye));
    // Shallow sea over sand glows through the reflection the way it does in the sun: its reflection gives way to the
    // body until the bed falls past 20 m.
    float fresnel = (0.02 + (max(1.0 - roughness, 0.02) - 0.02) * pow(1.0 - facing, 5.0)) *
        lerp(0.6, 1.0, max(smoothstep(3.0, 20.0, waterDepth), inland));
    float3 color = lerp(under, sky.rgb, fresnel);

    // Sun specular: GGX with Smith visibility.
    float3 halfway = normalize(eye + sun);
    float nl = saturate(dot(normal, sun)), nh = saturate(dot(normal, halfway));
    float alpha = max(roughness * roughness, 0.002);
    float a2 = alpha * alpha;
    float spread = nh * nh * (a2 - 1.0) + 1.0;
    float k = alpha * 0.5;
    float visibility = 0.25 / ((nl * (1.0 - k) + k) * (facing * (1.0 - k) + k));
    float sunFresnel = 0.02 + 0.98 * pow(1.0 - saturate(dot(eye, halfway)), 5.0);
    float3 glint = material[0].xyz * min(a2 / (3.14159 * spread * spread) * visibility * sunFresnel * nl, 8.0) * clear *
        smoothstep(-0.02, 0.05, sun.z);

    // Foam: clumped whitecaps, lace that washes in to the waterline and wakes.
    float breakup = packFoam.Sample(packSampler, input.foamUv.xy * 0.21).x * 0.6 +
        packFoam.Sample(packSampler, input.foamUv.xy * 0.067 + 0.3).x * 0.6;
    // Whitecaps: clumps that cover more of the sea offshore and as the wind rises, on the upper half of the waves, with
    // a ragged texture that thins out where the cover is light. The clumps sit on fixed world axes: turning them with
    // the wind would swing distant foam across the sea whenever the wind veers.
    float2 foamAxes = input.foamUv.xy;
    float clumps = packFoamBody.Sample(packSampler, foamAxes * float2(0.006, 0.016) + 0.61).x *
        (PackNoise(foamAxes * float2(0.004, 0.009) + 0.29) * 0.6 + 0.4) * 1.1;
    float offshore = saturate(waterDepth / 12.0) * (1.0 - still);
    float cover = saturate(storm * 1.2 - 0.1) * offshore * 0.9;
    float crestZone = smoothstep(0.45, 0.8, sea.offset.z / max(0.05, sea.amplitude) * 0.5 + 0.5) *
        (0.6 + 0.4 * saturate(sea.fold * 2.0));
    float whitecap = smoothstep(1.0 - cover, 1.0 - cover + 0.25, clumps * crestZone);
    whitecap *= smoothstep(1.1 - whitecap, 1.5 - whitecap, breakup);
    // Filter the front before wrapping. The texture is not periodic across a breaking wave.
    float2 p = input.rest.xy;
    float2 weight = seaward.yx * seaward.yx;
    float width = fwidth(phase);
    float lod = log2(max(1, max(width * 512, footprint * 112)));
    float drift = PackNoise(p * 0.029 - clock * (2.0 / kClockPeriod));
    float across = 1 - frac(phase + 0.14 + (drift - 0.5) * 0.04);
    float front = dot(weight, float2(packShore.SampleLevel(packSampler, float2(p.x * 0.11, across), lod).r,
        packShore.SampleLevel(packSampler, float2(p.y * 0.11, across), lod).r));
    float breaker = dot(weight, float2(packShoreWave.SampleLevel(packSampler, float2(p.x * 0.06, across), max(0, lod - 2)).r,
        packShoreWave.SampleLevel(packSampler, float2(p.y * 0.06, across), max(0, lod - 2)).r));
    float age = frac(phase + 0.05);
    float trail = smoothstep(0, 0.085, age) * (1 - smoothstep(0.13, 0.53, age));
    // The froth behind the rim drifts in world metres, independent of the shoreline's curvature.
    float2 washUv = p + seaward * (1.25 * sin(theta));
    float body = packFoamBody.Sample(packSampler, washUv * 0.135 + clock * (3.0 / kClockPeriod)).r;
    float holes = packFoam.Sample(packSampler, washUv * 0.37 - clock * (6.0 / kClockPeriod)).r;
    float pattern = holes * 0.49 + body * 0.18 + breakup * 0.4 + drift * 0.12;
    float strip = (front * 0.66 + breaker * 0.23) * smoothstep(0, 0.12, across) * smoothstep(0, 0.14, 1 - across);
    float density = surf * (strip + trail * (0.28 + 0.45 * body)) * (0.24 + drift * 0.64);
    float band = min(0.38, fwidth(below) * 0.3) * smoothstep(10, 70, distance);
    float wash = exp2(-below / (0.16 + band)) * (1 - smoothstep(3, 15, path));
    density += wash * (0.25 + drift * 0.28);
    float froth = smoothstep(0.94, 1.43, min(0.74, density) + pattern + (drift - 0.5) * 0.42) * saturate(density * 3);
    float rim = exp2(-(0.5 - 0.5 * cos(theta)) / (0.084 + 1.7 * min(width * width, 0.1))) *
        (1 - smoothstep(0.22, 0.88, width));
    float incoming = rim * surf * smoothstep(0.4, 3, map.w) * (1 - smoothstep(5, 17, map.w)) * (0.42 + 0.52 * pattern);
    float cycle = frac(ShorePhase(p, 0) + 0.34);
    float life = smoothstep(0.04, 0.24, cycle) * (1 - smoothstep(0.54, 0.90, cycle));
    float sheet = (1 - smoothstep(0.11, 0.47, below)) * (1 - smoothstep(2, 8, map.w)) * surf;
    float trailing = sheet * smoothstep(0.28, 0.93, pattern) * life;
    float edgeFoam = (1 - smoothstep(0.014, 0.064 + band, below)) * (1 - smoothstep(3, 15, path)) *
        (0.67 + 0.33 * saturate(pattern + life)) * (1 - 0.65 * inland);
    float shoreFoam = max(max(incoming, trailing), max(froth, edgeFoam)) * (1 - smoothstep(120, 800, distance));
    float foamAmount = saturate(max(whitecap, shoreFoam));
    foamAmount = max(foamAmount, wakeFoam * smoothstep(0.1, 0.7, wakeFoam * (0.6 + breakup * 0.5)));
    // Bubbles thin the foam from inside.
    foamAmount *= lerp(0.7, 1.0, packFoamDetail.Sample(packSampler, input.foamUv.xy * 0.9).x);
    // Foam is a rough white surface lit by the sun and the scene's ambient light: dark at night. The night ambient is
    // deep blue; foam takes only a trace of its hue, so it greys rather than glowing cyan.
    float3 ambient = globals[10].xyz;
    float3 foamColor = 0.8 * (globals[3].xyz * saturate(-globals[4].y) * (0.3 + 0.4 * nl) +
        lerp(dot(ambient, kLuma).xxx, ambient, 0.3));

    float3 result = lerp(color + glint, foamColor, foamAmount);
    result = (result - globals[13].xyz) * min(exp2(-input.foamUv.w), 1.0) + globals[13].xyz;
    result = clamp(result, 0.0, 65504.0);
    float edge = saturate(input.halfway.w * 0.0005 + saturate((thickness - 0.5) * 4.0));
    Output output;
    output.color = float4(result, exp2(log2(nh) * (material[0].w * 8.0)) * clear * material[0].x * 4.5 * (1.0 - foamAmount));
    output.copy = float4(result, edge);
    return output;
}
#else
Output main(Surface input)
{
    float reach = waves[1].x * length(input.view.xy) + waves[1].y;
    float waveWeight = min(max(reach * (reach * reach), 0.0), 0.8);
    float2 waveUv = (waveWeight > 0.0 ? 1.0 : 0.0) * input.uv;
    float2 wave = waves[1].w * detailNormals.Sample(detailSampler, waveUv * waves[1].z + waves[2].x).xy +
        waveNormals.Sample(waveSampler, waveUv).xy;
    float2 rippleUv = input.uv * waves[0].y;
    float2 ripple = rippleNormals.Sample(rippleSampler, rippleUv * 0.59 + waves[0].zw).xy * 0.42227;
    ripple = rippleNormals.Sample(rippleSampler, rippleUv * 1.12 + waves[0].zw).xy * 0.36948 + ripple;
    ripple = rippleNormals.Sample(rippleSampler, rippleUv * 0.23 + waves[0].zw).xy * 0.58062 + ripple;
    float2 slope = waveWeight * (wave - ripple * waves[2].y) + ripple * waves[2].y;
    float3 normal = normalize(float3(slope, waves[0].x));
    float2 near = saturate(input.blend.x * float2(256.0, 8.0));
    normal = normalize(near.x * (normal - float3(0, 0, 1)) + float3(0, 0, 1));

    float2 screen = input.position.xy * globals[8].zw;
    float2 refractUv = normal.xy * material[1].w * input.blend.x + screen;
    float surfaceDepth = LinearDepth(depth.Sample(depthSampler, screen).x);
    float2 lift = float2(0.0, input.blend.y * input.blend.x * 0.6);
    float2 sampleUv = refractUv + lift;
    float2 ndc = float2(sampleUv.x, 1.0 - sampleUv.y) * 2.0 - 1.0;
    float rawDepth = depth.Sample(depthSampler, sampleUv).x;
    float3 refracted = scene.Sample(sceneSampler, sampleUv).xyz * float3(0.8, 0.97, 0.98);
    float4 bed = rawDepth * material[5] + (ndc.y * material[4] + ndc.x * material[3]);
    bed += material[6];
    bed.xyz /= bed.w;
    float refractDepth = LinearDepth(rawDepth);
    float2 causticUv = -bed.y * 0.25 + bed.xz;
    float underSea = saturate(200.0 - bed.y);
    float pattern = caustics.Sample(causticSampler, causticUv * 0.3).w * 0.5 +
        caustics.Sample(causticSampler, causticUv * 0.08).w;
    pattern += pattern;
    float caustic = saturate(underSea * (1.0 - input.foamUv.z)) * (pattern * (pattern * pattern)) + 1.0;
    float3 lit = refracted * caustic;
    refractDepth = refractDepth < input.halfway.w ? surfaceDepth : refractDepth;
    float belowSurface = surfaceDepth - input.halfway.w;
    float thickness = refractDepth - input.halfway.w;
    float foamFloor = (thickness - 0.3) * 0.18;
    float murk = max(1.0 - exp2(-(thickness * globals[14].w)), 0.0);
    float3 under = murk * (globals[14].xyz - lit) + lit;
    float underLuma = dot(under, kLuma);
    float2 reflectUv = normal.xy * material[1].z + (input.projected.xy / input.projected.z + float2(0.0, -0.01));
    float4 sky = reflection.Sample(reflectionSampler, reflectUv - lift);
    sky.xyz *= 0.6;
    float clear = 1.0 - sky.w;
    float skyLuma = dot(sky.xyz, kLuma);
    float3 mixed = (underLuma * under + sky.xyz * skyLuma) / (skyLuma + underLuma);
    float facing = saturate(dot(normalize(input.view).yxz, normal));
    float fresnel = (1.0 - facing) * (1.0 - facing);
    float3 color = fresnel * (mixed - under) + under;
    float sunUp = dot(normal.xzy, material[2].xyz);
    float light = near.y * (input.blend.y * 1.6 + (saturate(sunUp * sunUp * sunUp) + 0.6) - 1.0) + 1.0;
    float nh = saturate(dot(normalize(input.halfway.xyz), normal));
    float4 foamTexel = foam.Sample(foamSampler, (normal.xy * 0.05 + input.foamUv.xy * 0.2) * 1.8);
    float logNh = log2(nh);
    float glint = exp2(logNh * material[0].w);
    color = color * light + glint * clear * material[0].xyz;
    float3 foamColor = light * globals[3].xyz * saturate(-globals[4].y) * 0.5 + globals[10].xyz;
    float threshold = max(saturate(saturate(-input.halfway.w * 0.12 + 1.2) * 0.4 + foamFloor), 0.08);
    float crestBase = max(-threshold * 0.7 + 0.5, 0.0);
    float shore = saturate(input.halfway.w * 0.0005 + saturate(belowSurface));
    float edge = saturate(input.halfway.w * 0.0005 + saturate((belowSurface - 0.5) * 4.0));
    float edge2 = edge * edge;
    float shoreFoam = saturate((edge2 * foamTexel.y - threshold) / threshold);
    float crest = saturate(input.blend.y * 9.2 + (edge2 * foamTexel.y - 1.2));
    float foamMix = input.foamUv.z * (crestBase - shoreFoam) + shoreFoam;
    float rim = saturate((0.2 - input.blend.x) * 10.0);
    float foamAmount = saturate(foamMix * shore + max(crest - rim, 0.0));
    float3 result = foamAmount * (foamColor - color) + color;
    result = (result - globals[13].xyz) * min(exp2(-input.foamUv.w), 1.0) + globals[13].xyz;
    Output output;
    output.color = float4(result, exp2(logNh * (material[0].w * 8.0)) * clear * material[0].x * 4.5);
    output.copy = float4(result, edge);
    return output;
}
#endif
#endif
)";

// Sky dome, the stock "skygradientshader" pair. The gradient texture holds two time-of-day columns that cb1[0].x
// blends. SKY 0 compiles the stock pair. 1 scales the gradient by single-scattering Rayleigh and Mie light, relative to
// the same elevation away from the sun, which adds the glow and warmth towards the sun. 2 shows the scattered colour at
// the gradient's brightness. Both keep the stock colour at the horizon. The vertex shader adds the world direction of each dome vertex. Sky constants at b5 hold
// the sun direction with w 1 when set, the haze multiplier in x of the second row, and the fog colour with its weight in the
// third row.
constexpr char kSky[] = R"(
#if VERTEX
cbuffer Globals : register(b0) { float4 viewProjection[4]; };
cbuffer Dome : register(b1) { float4 dome[5]; };
#else
cbuffer Blend : register(b1) { float4 timeBlend; };
cbuffer Sky : register(b5) { float4 skySun; float4 skyTerms; float4 skyTint; };
#endif
Texture2D gradient : register(t0);
SamplerState gradientSampler : register(s0);

struct Sky
{
    float4 position : SV_Position;
    float4 texcoord : TEXCOORD0;
#if SKY > 0
    float3 direction : TEXCOORD1;
#endif
};

#if VERTEX
float3x3 Inverse(float3x3 m)
{
    float3 a = cross(m[1], m[2]), b = cross(m[2], m[0]), c = cross(m[0], m[1]);
    return transpose(float3x3(a, b, c)) / dot(m[0], a);
}

Sky VertexMain(float4 position : POSITION, float2 texcoord : TEXCOORD0)
{
    float3 clip = position.y * dome[1].xyw;
    clip = position.x * dome[0].xyw + clip;
    clip = position.z * dome[2].xyw + clip;
    Sky sky;
    sky.position = float4(position.w * dome[3].xy + clip.xy, 0.0, position.w * dome[3].w + clip.z);
    sky.texcoord = float4(texcoord.x + dome[4].x, texcoord.y, texcoord.x + dome[4].y, texcoord.y);
#if SKY > 0
    // The dome turns with the sun; undo the camera's rotation and projection to get the world direction.
    float3x3 camera = float3x3(viewProjection[0].xyw, viewProjection[1].xyw, viewProjection[2].xyw);
    sky.direction = mul(clip, Inverse(camera));
#endif
    return sky;
}
#else
#if SKY > 0
static const float kGround = 6371e3, kTop = 6471e3;
static const float3 kRayleigh = float3(5.8e-6, 13.5e-6, 33.1e-6);
static const float kMie = 21e-6;
static const float kBright = 0.85;

float Exit(float3 origin, float3 ray, float radius)
{
    float b = dot(origin, ray);
    float c = dot(origin, origin) - radius * radius;
    return -b + sqrt(max(b * b - c, 0.0));
}

float3 Scatter(float3 ray, float3 sun, float haze)
{
    float3 origin = float3(0.0, kGround + 300.0, 0.0);
    ray.y = max(ray.y, 0.002);
    ray = normalize(ray);
    float span = Exit(origin, ray, kTop) / 12.0;
    float2 depth = 0;
    float3 rayleigh = 0, mie = 0;
    [loop]
    for (int i = 0; i < 12; ++i)
    {
        float3 p = origin + ray * (span * (i + 0.5));
        float height = sqrt(dot(p, p)) - kGround;
        float2 density = exp(-height / float2(8000.0, 1200.0)) * span;
        depth += density;
        float sunLength = Exit(p, sun, kTop) / 4.0;
        float2 sunDepth = 0;
        [unroll]
        for (int j = 0; j < 4; ++j)
        {
            float3 q = p + sun * (sunLength * (j + 0.5));
            sunDepth += exp(-(sqrt(dot(q, q)) - kGround) / float2(8000.0, 1200.0)) * sunLength;
        }
        float3 tau = kRayleigh * (depth.x + sunDepth.x) + kMie * 1.1 * haze * (depth.y + sunDepth.y);
        float3 travel = exp(-tau);
        rayleigh += density.x * travel;
        mie += density.y * travel;
    }
    float mu = dot(ray, sun), g = 0.76;
    float phaseR = 3.0 / (16.0 * 3.14159265) * (1.0 + mu * mu);
    float phaseM = 3.0 / (8.0 * 3.14159265) * ((1.0 - g * g) * (1.0 + mu * mu)) /
        ((2.0 + g * g) * pow(abs(1.0 + g * g - 2.0 * g * mu), 1.5));
    return 20.0 * (rayleigh * kRayleigh * phaseR + mie * kMie * haze * phaseM);
}
#endif

float4 PixelMain(Sky sky) : SV_Target
{
    float2 rows = min(max(sky.texcoord.yw, 0.01), 0.99);
    float3 early = gradient.Sample(gradientSampler, float2(sky.texcoord.x, rows.x)).xyz;
    float3 late = gradient.Sample(gradientSampler, float2(sky.texcoord.z, rows.y)).xyz;
    float3 color = late * timeBlend.x + (1.0 - timeBlend.x) * early;
#if SKY > 0
    float3 sun = normalize(skySun.xyz + float3(0.0, 1e-6, 0.0));
    float3 ray = normalize(sky.direction);
    float flat = length(ray.xz);
    float2 side = normalize(float2(-sun.z, sun.x) + 1e-6);
    float3 reference = float3(side.x * flat, ray.y, side.y * flat);
    float haze = max(skyTerms.x, 0.05);
    float3 scattered = Scatter(ray, sun, haze), away = Scatter(reference, sun, haze);
    // The stock colour holds at and below the horizon, where it meets the game's distance fog, and the scattering
    // fades in above it. Brightening stops at kBright so the haze stays below HDR highlights.
    float weight = skySun.w * smoothstep(-0.12, 0.02, sun.y) * smoothstep(0.0, 0.12, ray.y);
    float3 stock = color;
#if SKY == 1
    float3 ratio = clamp(scattered / max(away, 1e-6), 0.5, 2.0);
    color *= lerp(1.0, ratio, weight);
#else
    float level = dot(color, float3(0.2126, 0.7152, 0.0722)) / max(dot(away, float3(0.2126, 0.7152, 0.0722)), 1e-6);
    color = lerp(color, min(scattered * level, color * 2.0), weight);
#endif
    color = min(color, max(stock, kBright));
    // The fog colour takes over the dome at the sky's own brightness, fully at the horizon and mostly overhead.
    float3 kLuma = float3(0.2126, 0.7152, 0.0721);
    float3 dusty = skyTint.rgb * dot(color, kLuma) / max(dot(skyTint.rgb, kLuma), 1e-3);
    color = lerp(color, min(dusty, max(color, kBright)), skyTint.w * lerp(1.0, 0.8, saturate(ray.y)));
#endif
    return float4(color, 0.0);
}
#endif
)";

// Night stars, the stock "starsshader" pair. Each star is six vertices of a quad around POSITION.xyz, sized by
// POSITION.w times the screen-fixed cb1[4].xy and textured with a round sprite. STARS 0 compiles the stock pair. 1 draws
// each star as a point of light a pixel or two across at 1080p, scaled with the image height: brightness, a slight
// colour temperature and a twinkle phase come from a hash of the star's position, a few bright stars get a soft glow,
// and stars low over the horizon twinkle more. Star constants at VS b5 hold the size of a pixel in NDC in xy, the clock
// in seconds in z and the image height over 1080 in w. The stock fade in cb1[0].w still sets the alpha.
constexpr char kStars[] = R"(
cbuffer Star : register(b1) { float4 star[5]; };
#if STARS > 0
cbuffer Stars : register(b5) { float4 starScreen; };
#endif
Texture2D sprite : register(t0);
SamplerState spriteSampler : register(s0);

struct Star
{
    float4 position : SV_Position;
    float2 texcoord : TEXCOORD0;
#if STARS > 0
    float4 light : TEXCOORD1;  // rgb: colour times brightness, a: glow weight
    float2 shape : TEXCOORD2;  // x: quad radius, y: core width, both in pixels
#endif
};

#if VERTEX
// A 0 to 1 hash of a star's position bits and a salt, the same every frame.
float Hash(float3 p, uint salt)
{
    uint3 v = asuint(p);
    uint h = v.x * 747796405u + v.y * 2891336453u + v.z * 277803737u + salt * 3266489917u;
    h ^= h >> 16;
    h *= 2246822519u;
    h ^= h >> 13;
    h *= 3266489917u;
    h ^= h >> 16;
    return (h & 0xFFFFFFu) / 16777216.0;
}

Star VertexMain(float4 position : POSITION, uint id : SV_VertexID)
{
    float2 corner = float2((id & 1) ? 1.0 : -1.0, (id + 1) % 6 < 3 ? 1.0 : -1.0);
    float3 clip = position.y * star[1].xyw;
    clip = position.x * star[0].xyw + clip;
    clip = position.z * star[2].xyw + clip;
    clip += star[3].xyw;
    Star output;
    output.texcoord = corner * 0.5 + 0.5;
#if STARS == 0
    output.position = float4(corner * star[4].xy * (clip.z * position.w) + clip.xy, 0.0, clip.z);
#else
    float level = Hash(position.xyz, 1u), warmth = Hash(position.xyz, 2u), phase = Hash(position.xyz, 3u) * 6.2832;
    // Many faint stars and a few bright ones.
    float bright = pow(level, 7.0);
    float scale = max(starScreen.w, 0.5);
    float core = 0.6 * scale;
    float glow = smoothstep(0.45, 1.0, bright);
    float radius = lerp(2.2, 6.0, glow) * scale;
    output.position = float4(corner * starScreen.xy * (radius * clip.z) + clip.xy, 0.0, clip.z);
    // Cooler red-orange through white to pale blue.
    float3 colour = warmth < 0.5 ? lerp(float3(1.0, 0.76, 0.55), 1.0, warmth * 2.0) :
        lerp(1.0, float3(0.75, 0.85, 1.0), warmth * 2.0 - 1.0);
    // Air near the horizon makes stars twinkle more.
    float low = 1.0 - saturate(normalize(position.xyz).y * 3.0);
    float clock = starScreen.z;
    float twinkle = sin(clock * (2.0 + 3.0 * warmth) + phase) * 0.6 + sin(clock * (5.3 - 2.0 * level) + phase * 2.3) * 0.4;
    twinkle = 1.0 + twinkle * lerp(0.08, 0.45, low);
    output.light = float4(colour * (0.3 + 2.7 * bright) * twinkle, glow);
    output.shape = float2(radius, core);
#endif
    return output;
}
#else
float4 PixelMain(Star input) : SV_Target
{
#if STARS == 0
    return float4(sprite.Sample(spriteSampler, input.texcoord).xyz, star[0].w);
#else
    float2 offset = (input.texcoord * 2.0 - 1.0) * input.shape.x;
    float d2 = dot(offset, offset);
    float core = exp(-0.5 * d2 / (input.shape.y * input.shape.y));
    float halo = exp(-0.5 * d2 / (9.0 * input.shape.y * input.shape.y)) * 0.12 * input.light.a;
    return float4(input.light.rgb * (core + halo), star[0].w);
#endif
}
#endif
)";

// Rain and snow particles, the stock "weather" vertex shader. Each particle is a quad stretched along its motion
// relative to the camera. TEXCOORD1.z packs the quad corner, the kind (rain below 0.5) and the opacity. PRECIPITATION 0
// compiles the stock shader; 1 clips every particle, for the scene filters' own precipitation to replace.
constexpr char kPrecipitation[] = R"(
cbuffer Globals : register(b0) { float4 globals[9]; };
cbuffer Weather : register(b1) { float4 weather[2]; };

struct Particle
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
};

Particle VertexMain(float4 position : POSITION, float4 previous : TEXCOORD0, float3 data : TEXCOORD1)
{
    float4 bits = frac(data.z * float4(1.0, 0.015625, 0.000244140625, 3.814697265625e-6));
    bool rain = bits.z < 0.5;
    // Sway, half width and length per unit of stretch.
    float3 kind = rain ? float3(0.0, 0.1, 0.07) : float3(1.0, 0.01, 0.01);
    float3 sway = float3(sin(previous.w * 0.6), sin(previous.w), cos(previous.w * 0.5)) * kind.x;
    float3 before = sway * float3(1.5, 0.5, 1.5) + previous.xyz - weather[0].xyz;
    float3 now = float3(sin(position.w * 0.6) * 1.5, sin(position.w) * 0.5, cos(position.w * 0.5) * 1.5) * kind.x +
        position.xyz;
    float3 toParticle = now - globals[4].xyz;
    float3 motion = toParticle - before;
    float travel = length(motion);
    motion = motion * rsqrt(dot(motion, motion));
    float distance = length(toParticle);
    float3 view = toParticle * rsqrt(dot(toParticle, toParticle));
    float stretch = min(travel * 30.0 / (distance * 0.3 + 1.0) + 1.0, 10.0) * kind.z;
    float2 corner = bits.xy - 0.5;
    float3 along = motion * stretch * corner.y * 2.0;
    float3 side = cross(motion, view) * kind.y * corner.x;
    float3 p = side * 2.0 + along + now;
    Particle output;
    output.position = p.y * globals[1] + (p.x * globals[0] + (p.z * globals[2])) + globals[3];
    float cameraMove = length(globals[4].xyz - weather[0].xyz) * 5.0 + 1.0;
    float4 snow;
    snow.w = bits.w / cameraMove;
    float4 drop;
    drop.w = ((1.0 + weather[1].w) + bits.z * 0.5) * 0.032;
    drop.xyz = (globals[6].xyz + globals[7].xyz) * 0.25 + weather[1].xyz + 0.25;
    snow.xyz = globals[7].xyz * min(abs(globals[8].y) * 4.0, 1.0) + globals[6].xyz;
    output.color = rain ? drop : snow;
    output.uv = data.xy;
#if PRECIPITATION >= 1
    output.position = float4(0.0, 0.0, 0.0, -1.0);
#endif
    return output;
}
)";

// NVIDIA HBAO vertical blur and composite, which multiplies the occlusion into the scene. AO 0 compiles the stock
// shader; 1 also fades the occlusion out with distance and with the Height Fog between the camera and the point. Fade
// constants at b5 hold the fog density per metre at the camera height in x and the fade start and end distances in y
// and z, in the occlusion depth's metres.
constexpr char kAmbientOcclusion[] = R"(
cbuffer PixelGlobalShaderData_s : register(b0)
{
    float2 g_AOResolution, g_InvAOResolution, g_FocalLen, g_InvFocalLen;
    float g_NumDirs, g_NumSteps, g_TanAngleBias, g_AngleBias;
    float g_R, g_sqr_R, g_inv_R, g_AspectRatio;
    float2 g_FullResolution, g_InvFullResolution;
    float g_HalfBlurRadius, g_BlurRadius, g_BlurSharpness, g_BlurFalloff;
    float g_InvRandTexSize, g_FogK, g_FogAmount, g_Attenuation;
    float g_PowExponent, g_Contrast, g_LinA, g_LinB;
    float g_DualResThreshold, g_MaxFootprintPixels;
    float2 pad;
};
#if AO
cbuffer Fade : register(b5) { float4 aoFade; };
#endif
Texture2D tAoLinDepth : register(t0);
SamplerState LinearSampler : register(s0);

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float2 centre = tAoLinDepth.Sample(LinearSampler, uv).xy;
    float2 step = float2(0.0, g_InvFullResolution.y);
    float sum = centre.x, total = 1.0;
    [unroll]
    for (int i = 0; i < 10; ++i)
    {
        float r = 0.5 + 2.0 * i - g_BlurRadius;
        float2 tap = tAoLinDepth.Sample(LinearSampler, uv + r * step).xy;
        float gap = centre.y - tap.y;
        float weight = exp2(-gap * gap * g_BlurSharpness - r * r * g_BlurFalloff);
        sum += weight * tap.x;
        total += weight;
    }
    [unroll]
    for (int j = 0; j < 10; ++j)
    {
        float r = 1.5 + 2.0 * j;
        float2 tap = tAoLinDepth.Sample(LinearSampler, uv + r * step).xy;
        float gap = centre.y - tap.y;
        float weight = exp2(-gap * gap * g_BlurSharpness - r * r * g_BlurFalloff);
        sum += weight * tap.x;
        total += weight;
    }
    float occlusion = 1.0 - sum / total;
    float fog = exp2(-centre.y * centre.y * g_FogK);
    float strength = (1.0 - g_FogAmount) + g_FogAmount * fog;
#if AO
    strength *= exp(-aoFade.x * centre.y) * (1.0 - smoothstep(aoFade.y, aoFade.z, centre.y));
#endif
    return exp2(log2(1.0 - occlusion * strength) * g_PowExponent);
}
)";

// Hides the game's flat cloud layers when the volumetric clouds draw.
constexpr char kHidden[] = R"(
float4 main(float4 position : SV_Position) : SV_Target
{
    discard;
    return 0;
}
)";

// Near terrain, the stock "fastterrainshader" pair. The pixel shader picks two material variants per zone from the
// tiling displacement atlas and blends a flat far colour, a 21.3 m mid atlas tier and a 3.05 m near atlas tier with
// detail normals, then lights them with the sun, the sky, baked occlusion and up to four point lights. TERRAIN 1 hides
// the atlas repetition with two noise-chosen tile offsets per tier, adds world-space macro colour variation and fades
// the tiers by radial instead of square distance. BlendMain and FarMain are the mid-distance and far terrain pixel
// shaders: flat colours of the two strongest painted materials, from the patch maps fading into the world maps.
// TERRAIN 1 gives every terrain shader the same macro colour variation and bends the 512 m texture zone borders with
// world noise. SMOOTH 1 lights every terrain shader by the slope of a B-spline smoothed height map: the far shaders in
// place of their 32 m slope map, the near shader by turning its fixed-slope normal, so flat ground keeps its brightness. Without TERRAIN and SMOOTH the stock shaders compile.
constexpr char kTerrain[] = R"(
#ifndef TERRAIN
#define TERRAIN 0
#endif
#ifdef VERTEX
cbuffer Globals : register(b0) { float4 vc0[28]; };
cbuffer Camera : register(b1) { float4 vc1[5]; };
cbuffer Patch : register(b2) { float4 vc2[3]; };

struct TerrainPoint
{
    float4 position : SV_Position;
    float4 v1 : TEXCOORD0;
    float4 v2 : TEXCOORD1;
    float4 v3 : TEXCOORD2;
    float3 v4 : TEXCOORD4;
    float3 v5 : TEXCOORD5;
    float3 v6 : TEXCOORD6;
};

TerrainPoint VertexMain(float4 v0 : POSITION)
{
    TerrainPoint o;
    float4 grid = v0 * vc2[0].xyxy + vc2[1];
    // Geomorph to the coarser LOD's height by square rings, matching the LOD grid.
    float morph = saturate(max(abs(grid.z), abs(grid.x)) * vc2[0].z + vc2[0].w);
    float3 local = float3(grid.x, morph * (grid.w - grid.y) + grid.y - vc0[4].y, grid.z);
    float4 clip = local.y * vc1[1];
    clip = local.x * vc1[0] + clip;
    clip = local.z * vc1[2] + clip;
    clip += vc1[3];
    o.position = clip;
    float depth = clip.w - clip.z;
    o.v1.xy = v0.xz * vc2[2].zz + vc2[2].xy;
    float3 world = local + vc0[4].xyz;
#if TERRAIN
    float reach = length(local);
#else
    float reach = max(max(abs(local.z), abs(local.y)), abs(local.x));
#endif
    o.v3.zw = 1.0 - saturate((reach - vc1[4].xz) * vc1[4].yw);
    o.v1.zw = world.xz * asfloat(0x38000000) + 0.5;
    float fog = saturate(depth * vc0[13].w);
    float lift = 1.0 - min(world.y * vc0[13].z - vc0[13].x, vc0[13].y);
    o.v2.w = depth * vc0[12].z + (fog * lift - vc0[12].x);
    o.v2.xyz = world;
    o.v3.y = depth * asfloat(0x3a83126f) + asfloat(0x43484ccd) - world.y;
    float under = max(1.0 - exp2(-(depth * vc0[15].w)), 0.0);
    o.v3.x = vc0[4].y < 200.0 ? under : 0.0;
    o.v4 = vc0[18].xyz * world.z + (vc0[17].xyz * world.y + (vc0[16].xyz * world.x + vc0[19].xyz));
    o.v5 = vc0[22].xyz * world.z + (vc0[21].xyz * world.y + (vc0[20].xyz * world.x + vc0[23].xyz));
    o.v6 = vc0[26].xyz * world.z + (vc0[25].xyz * world.y + (vc0[24].xyz * world.x + vc0[27].xyz));
    return o;
}
#else
cbuffer Globals : register(b0) { float4 cb0[145]; };
// Near: t8 and t9 are the normal and diffuse atlases. Blend and far: t8 and t9 are the world material weight and id
// maps, t0 the world slopes, t3 to t5 the patch weight, id and slope maps.
Texture2D t0 : register(t0);
Texture2D t3 : register(t3);
Texture2D t4 : register(t4);
Texture2D t5 : register(t5);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t6 : register(t6);
Texture2D t7 : register(t7);
Texture2D t8 : register(t8);
Texture2D t9 : register(t9);
Texture2D<uint4> t10 : register(t10);
Texture2D t11 : register(t11);
SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s3 : register(s3);
SamplerState s4 : register(s4);
SamplerState s5 : register(s5);
SamplerState s2 : register(s2);
SamplerState s6 : register(s6);
SamplerState s7 : register(s7);
SamplerState s8 : register(s8);
SamplerState s9 : register(s9);
SamplerState s11 : register(s11);

#if TERRAIN
float TerrainHash(float2 p)
{
    p = frac(p * float2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return frac((p.x + p.y) * p.x);
}

// Smooth value noise from 0 to 1.
float TerrainNoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(TerrainHash(i), TerrainHash(i + float2(1, 0)), u.x),
                lerp(TerrainHash(i + float2(0, 1)), TerrainHash(i + float2(1, 1)), u.x), u.y);
}

float2 TileShift(float index)
{
    return float2(TerrainHash(float2(index, 7.13)), TerrainHash(float2(19.7, index)));
}

// Two tile offsets chosen by a smooth noise index and their blend weight, after Quilez's texture repetition: the offset
// changes only where its weight is zero, so the tiles show no seams.
void TileOffsets(float2 world, float scale, out float2 first, out float2 second, out float blend)
{
    float index = TerrainNoise(world / scale) * 8.0;
    float i = floor(index);
    first = TileShift(i);
    second = TileShift(i + 1.0);
    blend = smoothstep(0.2, 0.8, frac(index));
}

// World offset of up to 110 m over four octaves that bends the 512 m texture zone squares into ragged natural borders.
float2 ZoneWarp(float2 world)
{
    float2 offset = 0.0;
    float amplitude = 120.0, scale = 420.0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        offset += (float2(TerrainNoise(world / scale + i * 5.3), TerrainNoise(world / scale + 23.9 - i * 3.1)) - 0.5) * amplitude;
        amplitude *= 0.42;
        scale *= 0.3;
    }
    return offset;
}
// Brightness and hue that change over 37 m, 290 m and 2.1 km.
float3 MacroTint(float2 world)
{
    float a = TerrainNoise(world / 37.0), b = TerrainNoise(world / 290.0 + 17.3), c = TerrainNoise(world / 2100.0 + 41.7);
    float n = (a - 0.5) * 0.3 + (b - 0.5) * 0.4 + (c - 0.5) * 0.5;
    return (1.0 + n * 0.3) * (1.0 + (b - 0.5) * float3(0.06, 0.0, -0.08) + (c - 0.5) * float3(-0.04, 0.03, 0.0));
}
#endif


#ifndef SMOOTH
#define SMOOTH 0
#endif
#if SMOOTH
// GO's 16 m terrain height map over the whole world, x in metres.
Texture2D heights : register(t24);
SamplerState heightSampler : register(s13);

// Terrain height in metres smoothed by a cubic B-spline through the 16 m height map, from four bilinear taps.
float SmoothHeight(float2 world)
{
    float2 texel = (world + 16384.0) / 16.0 - 0.5;
    float2 base = floor(texel), f = texel - base;
    float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0, w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0;
    float2 w3 = f * f * f / 6.0, w2 = 1.0 - w0 - w1 - w3;
    float2 g0 = w0 + w1, g1 = w2 + w3;
    float2 p0 = (base - 0.5 + w1 / g0) / 2048.0, p1 = (base + 1.5 + w3 / g1) / 2048.0;
    return g0.y * (g0.x * heights.SampleLevel(heightSampler, p0, 0).x + g1.x * heights.SampleLevel(heightSampler, float2(p1.x, p0.y), 0).x) +
        g1.y * (g0.x * heights.SampleLevel(heightSampler, float2(p0.x, p1.y), 0).x + g1.x * heights.SampleLevel(heightSampler, p1, 0).x);
}

// Downhill slope of the smoothed terrain in the stock slope encoding, gradient / 4.263.
float2 SmoothLean(float2 world)
{
    float h = SmoothHeight(world);
    return (h - float2(SmoothHeight(world + float2(2.0, 0.0)), SmoothHeight(world + float2(0.0, 2.0)))) *
        (0.5 / asfloat(0x40886d88));
}

// A normal turned by the rotation that takes straight up to the smoothed ground's normal, so flat ground keeps it.
float3 FollowGround(float3 n, float2 world)
{
    float2 tilt = SmoothLean(world) * asfloat(0x40886d88);
    float3 ground = normalize(float3(tilt.x, 1.0, tilt.y));
    float3 axis = float3(ground.z, 0.0, -ground.x);
    return ground.y * n + cross(axis, n) + axis * (dot(axis, n) / (1.0 + ground.y));
}
#endif

// Texture zone id from 0 to 7 at a world position, one per 512 m patch.
float ZoneAt(float2 uv, float2 world)
{
#if TERRAIN
    uint width, height;
    t7.GetDimensions(width, height);
    int2 texel = clamp(int2(floor((uv + ZoneWarp(world) * (1.0 / 32768.0)) * float2(width, height))), 0, int2(width, height) - 1);
    return round(t7.Load(int3(texel, 0)).x * 255.0);
#else
    return round(t7.Sample(s7, uv).x * 255.0);
#endif
}

// Stock weight curve of the four material weights in a weight map; the fourth is what the first three leave.
float4 CurvedWeights(float4 weights)
{
    weights.w = 1.0 - saturate(dot(weights.xyz, 1.0));
    return weights < 0.5 ? weights * 0.125 : weights * 1.875 - 0.875;
}

// The two largest of four weights and the two payloads that go with them, in the stock pairwise order.
void TopTwo(float4 weights, float4 a, float4 b, out float2 top, out float2 topA, out float2 topB)
{
    bool c0 = weights.y < weights.x, c1 = weights.w < weights.z;
    float hi01 = c0 ? weights.x : weights.y, lo01 = c0 ? weights.y : weights.x;
    float hi23 = c1 ? weights.z : weights.w, lo23 = c1 ? weights.w : weights.z;
    bool p = lo23 < hi01, q = lo01 < hi23;
    top = float2(p ? hi01 : lo23, q ? hi23 : lo01);
    topA = float2(p ? (c0 ? a.x : a.y) : (c1 ? a.w : a.z), q ? (c1 ? a.z : a.w) : (c0 ? a.y : a.x));
    topB = float2(p ? (c0 ? b.x : b.y) : (c1 ? b.w : b.z), q ? (c1 ? b.z : b.w) : (c0 ? b.y : b.x));
}

// The two strongest materials of a weight and id map pair, by weight.
void Materials(float4 weights, float4 ids, out float2 top, out float2 id)
{
    float2 unused;
    TopTwo(CurvedWeights(weights), round(ids * 15.0), 0.0, top, id, unused);
}

// Flat colour of two materials blended by weight, with the variant picked by slope and the tiling displacement, and
// the blended displacement (slope xy, hollow z) and normal strength for lighting.
void FarMaterial(float zone, float2 weights, float2 ids, float2 lean, float2 world, out float3 albedo, out float3 shape,
                 out float strength)
{
    float2 rows = zone * 16.0 + ids;
    float pick = sqrt(min(dot(lean, lean), 1.0)) * 36.0;
    float low = floor(pick), part = frac(pick);
    float2 top, row, variant;
    TopTwo(weights.xyxy * float4(1.0 - part, 1.0 - part, part, part), rows.xyxy, float4(low, low, low + 1.0, low + 1.0),
        top, row, variant);
    float4 lookA = t6.Sample(s6, float2(variant.x, row.x) * float2(asfloat(0x3d842108), asfloat(0x3c008081)));
    float4 lookB = t6.Sample(s6, float2(variant.y, row.y) * float2(asfloat(0x3d842108), asfloat(0x3c008081)));
    float2 column = frac(float2(lookA.x, lookB.x) * 63.75);
    float4 slopes = float4(ddx(world), ddy(world));
    float lod = min(max(log2(dot(slopes, slopes)) * 0.5 + 0.5, 0.0), 6.0);
    float scale = exp2(lod);
    float2 at = frac(world * (1.0 / 256.0)) * float2(0.25, 1.0) * (1.0 - scale * (1.0 / 512.0)) + scale * float2(1.0 / 4096.0, 1.0 / 1024.0);
    float3 da = t2.SampleLevel(s2, float2(column.x + at.x, at.y), lod).xyw * 2.0 - 1.0;
    float3 db = t2.SampleLevel(s2, float2(column.y + at.x, at.y), lod).xyw * 2.0 - 1.0;
    float2 share = top / dot(top, 1.0);
    float3 d = share.y * db + share.x * da;
    float2 bend = share.x * lookA.zw + share.y * lookB.zw;
    shape = float3(d.xy * float2(1.0, -1.0), 0.5 - d.z * 0.5);
    float2 shaped = bend.x * shape.xy + lean;
    pick = sqrt(min(dot(shaped, shaped), 1.0)) * 36.0;
    low = floor(pick);
    part = frac(pick);
    TopTwo(weights.xyxy * float4(1.0 - part, 1.0 - part, part, part), rows.xyxy, float4(low, low, low + 1.0, low + 1.0),
        top, row, variant);
    float4 flatA = t1.Sample(s1, float2(variant.x, row.x) * float2(asfloat(0x3d842108), asfloat(0x3c008081)));
    float4 flatB = t1.Sample(s1, float2(variant.y, row.y) * float2(asfloat(0x3d842108), asfloat(0x3c008081)));
    share = top / dot(top, 1.0);
    albedo = share.x * flatA.xyz + share.y * flatB.xyz;
    strength = bend.y;
}

// Fog and underwater tint over a lit colour, shared by every terrain shader.
float4 Finish(float3 color, float4 v2, float4 v3)
{
    color -= cb0[13].xyz;
    color = color * min(exp2(-v2.w), 1.0) + cb0[13].xyz;
    float3 tinted = (cb0[14].xyz - color) * saturate(v3.x) + color;
    return float4(v3.y < 0.0 ? color : tinted, 1.0);
}

// Sun, sky and baked occlusion on a flat-coloured far material.
float4 FarShade(float3 albedo, float3 shape, float strength, float2 lean, float4 v1, float4 v2, float4 v3)
{
#if TERRAIN
    albedo *= MacroTint(v2.xz);
#endif
    float cavity = 1.0 - strength * shape.z * asfloat(0x3f19999a);
#if SMOOTH
    lean = SmoothLean(v2.xz);
#endif
    float2 tilt = (strength * 1.5 * shape.xy + lean) * asfloat(0x40886d88);
    float rise = rsqrt(dot(tilt, tilt) + 1.0);
    float3 n = float3(tilt.x * rise, rise, tilt.y * rise);
    float4 occlusion = t11.Sample(s11, v1.zw);
    float horizon = max(saturate(cb0[0].z - dot(occlusion.wy, cb0[0].xy)), cb0[10].w);
    float sun = saturate(dot(n, -cb0[4].xyz)) * horizon * (occlusion.x * 0.5 + 0.5);
    float3 sky = (rise * 0.5 + 0.5) * (cb0[10].xyz - cb0[11].xyz) + cb0[11].xyz;
    return Finish((cb0[3].xyz * sun + cavity * occlusion.x * sky) * albedo, v2, v3);
}

// Mid atlas colour for both material variants at an in-tile position.
float3 MidTier(float2 inTile, float inset, float2 border, float4 tile, float lod, float weight)
{
    float4 at = inTile.xxyy * float4(0.125, 0.125, 0.25, 0.25) * inset + border.xxyy + tile;
    float4 a = t9.SampleLevel(s9, at.xz, lod);
    float4 b = t9.SampleLevel(s9, at.yw, lod);
    return weight * a.xyz + weight * b.xyz;
}

// Near atlas detail normal and colour for both material variants at an in-tile position.
void NearTier(float2 inTile, float inset, float2 border, float4 tile, float lod, float weight, out float2 normal,
              out float3 color)
{
    float4 at = inTile.xxyy * float4(0.125, 0.125, 0.25, 0.25) * inset + border.xxyy + tile;
    float4 na = t8.SampleLevel(s8, at.xz, lod);
    float4 nb = t8.SampleLevel(s8, at.yw, lod);
    float4 da = t9.SampleLevel(s9, at.xz, lod);
    float4 db = t9.SampleLevel(s9, at.yw, lod);
    normal = weight * (nb.xy * 2.0 - 1.0) + weight * (na.xy * 2.0 - 1.0);
    float share = min(weight, 1.0);
    color = share * db.xyz + (da.xyz - da.xyz * share);
}

float4 main(float4 position : SV_Position, float4 v1 : TEXCOORD0, float4 v2 : TEXCOORD1, float4 v3 : TEXCOORD2) : SV_Target
{
    float zone = ZoneAt(v1.zw, v2.xz);
    float4 slopes = float4(ddx(v2.xz), ddy(v2.xz));
    float3 lods = min(max(log2(dot(slopes, slopes)) * 0.5 + float3(0.5, asfloat(0x40333333), 5.5), 0.0), 6.0);
    float row = (zone * 16.0 + 1.0) * asfloat(0x3c008081);
    float4 zoneInfo = t6.Sample(s6, float2(asfloat(0x4014a529), row));
    float column = zoneInfo.x * 63.75, strength = zoneInfo.w * 1.5;
    // Tiling displacement: its slope picks the material.
    float scale0 = exp2(lods.x);
    float2 tiling = frac(v2.xz * (1.0 / 256.0)) * float2(0.25, 1.0);
    float inset0 = 1.0 - scale0 * (1.0 / 512.0);
    float2 border0 = scale0 * float2(1.0 / 4096.0, 1.0 / 1024.0);
    float4 displace = t2.SampleLevel(s2, float2(frac(column) + (tiling.x * inset0 + border0.x), tiling.y * inset0 + border0.y), lods.x);
    float3 d = float3(displace.x, displace.y, displace.w) * 2.0 - 1.0;
    float2 slope = d.xy * float2(1.0, -1.0);
    float2 lean = zoneInfo.z * slope + 1.0;
    float pick = sqrt(min(dot(lean, lean), 1.0)) * 36.0;
    float low = floor(pick), part = frac(pick);
    float2 variants = float2(part < 1.0 - part ? low : low + 1.0, 1.0 - part < part ? low + 1.0 : low);
    float weight = max(1.0 - part, part);
    weight = weight / dot(float2(weight, weight), float2(1.0, 1.0));
    float2 normal = strength * slope + 1.0;
    float2 at = variants * asfloat(0x3d842108);
    float4 lookA = t6.Sample(s6, float2(at.x, row));
    float4 lookB = t6.Sample(s6, float2(at.y, row));
    float2 tiles = round(float2(lookA.y, lookB.y) * 255.0) * 0.125;
    float4 flatA = t1.Sample(s1, float2(at.x, row));
    float4 flatB = t1.Sample(s1, float2(at.y, row));
    float3 flat = weight * flatB.xyz;
    flat = weight * flatA.xyz + flat;
    float4 tile = float4(frac(tiles), floor(tiles) * 0.25);
    // Mid tier.
    float scale1 = exp2(lods.y);
    float inset1 = 1.0 - scale1 * asfloat(0x3baaaaab);
    float2 border1 = scale1 * float2(asfloat(0x39aaaaab), asfloat(0x3a2aaaab));
#if TERRAIN
    float2 midFirst, midSecond;
    float midBlend;
    TileOffsets(v2.xz, 41.0, midFirst, midSecond, midBlend);
    float3 mid = lerp(MidTier(frac(v2.xz * 0.046875 + midFirst), inset1, border1, tile, lods.y, weight),
        MidTier(frac(v2.xz * 0.046875 + midSecond), inset1, border1, tile, lods.y, weight), midBlend);
#else
    float3 mid = MidTier(frac(v2.xz * 0.046875), inset1, border1, tile, lods.y, weight);
#endif
    normal *= asfloat(0x40886d88);
    float flatness = rsqrt(dot(normal, normal) + 1.0);
    normal *= flatness;
    // Near tier.
    float scale2 = exp2(lods.z);
    float inset2 = 1.0 - scale2 * asfloat(0x3baaaaab);
    float2 border2 = scale2 * float2(asfloat(0x39aaaaab), asfloat(0x3a2aaaab));
    float2 detail;
    float3 near;
#if TERRAIN
    float2 nearFirst, nearSecond;
    float nearBlend;
    TileOffsets(v2.xz + 71.0, 9.0, nearFirst, nearSecond, nearBlend);
    float2 detailA, detailB;
    float3 nearA, nearB;
    NearTier(frac(v2.xz * 0.328125 + nearFirst), inset2, border2, tile, lods.z, weight, detailA, nearA);
    NearTier(frac(v2.xz * 0.328125 + nearSecond), inset2, border2, tile, lods.z, weight, detailB, nearB);
    detail = lerp(detailA, detailB, nearBlend);
    near = lerp(nearA, nearB, nearBlend);
#else
    NearTier(frac(v2.xz * 0.328125), inset2, border2, tile, lods.z, weight, detail, near);
#endif
    detail *= v3.z * 4.0;
    float rise = sqrt(abs(1.0 - dot(detail, detail)));
    float3 base = float3(normal.x, flatness, normal.y);
    float3 n = detail.x * float3(flatness, -normal.x, 0.0) + base;
    n = rise * base + n;
    n = detail.y * float3(0.0, normal.y, -flatness) + n;
    n = normalize(n);
#if SMOOTH
    // The stock near normal leans by a fixed (1, 1) slope; the smoothed slope turns it, so flat ground lights as stock.
    n = FollowGround(n, v2.xz);
#endif
    float3 albedo = flat + v3.w * (v3.z * (near - mid) + mid - flat);
#if TERRAIN
    albedo *= MacroTint(v2.xz);
#endif
    // Lighting.
    float4 occlusion = t11.Sample(s11, v1.zw);
    float horizon = max(saturate(cb0[0].z - dot(occlusion.wy, cb0[0].xy)), cb0[10].w);
    float baked = occlusion.x * 0.5 + 0.5;
    float3 sky = saturate(n.y * 0.5 + 0.5) * (cb0[10].xyz - cb0[11].xyz) + cb0[11].xyz;
    float3 local = v2.xyz - cb0[7].xyz;
    uint4 lights = t10.Load(int3(int2(local.xz * cb0[8].x + cb0[8].y), 0));
    float3 lamps = 0.0;
    if (lights.x)
    {
        float3 toA = cb0[lights.x + 15].xyz - local, toB = cb0[lights.y + 15].xyz - local;
        float da = dot(toA, toA), db = dot(toB, toB);
        float fa = saturate(-da * cb0[lights.x + 15].w + 1.0), fb = saturate(-db * cb0[lights.y + 15].w + 1.0);
        float la = saturate(dot(toA, n) * (rsqrt(da) * fa * fa)), lb = saturate(dot(toB, n) * (rsqrt(db) * fb * fb));
        lamps = la * cb0[lights.x + 80].xyz + lb * cb0[lights.y + 80].xyz;
        if (lights.z)
        {
            float3 toC = cb0[lights.z + 15].xyz - local, toD = cb0[lights.w + 15].xyz - local;
            float dc = dot(toC, toC), dd = dot(toD, toD);
            float fc = saturate(-dc * cb0[lights.z + 15].w + 1.0), fd = saturate(-dd * cb0[lights.w + 15].w + 1.0);
            float lc = saturate(dot(toC, n) * (rsqrt(dc) * fc * fc)), ld = saturate(dot(toD, n) * (rsqrt(dd) * fd * fd));
            lamps = ld * cb0[lights.w + 80].xyz + (lc * cb0[lights.z + 80].xyz + lamps);
        }
    }
    float cavity = 1.0 - zoneInfo.w * (0.5 - d.z * 0.5) * asfloat(0x3f19999a);
    cavity *= occlusion.x;
    float sun = saturate(dot(n, -cb0[4].xyz)) * horizon * baked;
    float3 light = cb0[3].xyz * sun + cavity * sky + lamps;
    return Finish(light * albedo, v2, v3);
}

// Mid-distance patches, "fastterrainshader_blend": the patch's own material maps fade into the world maps by v3.z.
float4 BlendMain(float4 position : SV_Position, float4 v1 : TEXCOORD0, float4 v2 : TEXCOORD1, float4 v3 : TEXCOORD2) : SV_Target
{
    float2 patchWeights, patchIds, worldWeights, worldIds;
    Materials(t3.Sample(s3, v1.xy), t4.Sample(s4, v1.xy), patchWeights, patchIds);
    Materials(t8.Sample(s8, v1.zw), t9.Sample(s9, v1.zw), worldWeights, worldIds);
    patchWeights = patchWeights / dot(patchWeights, 1.0) * (1.0 - v3.z);
    worldWeights = worldWeights / dot(worldWeights, 1.0) * v3.z;
    float2 weights, ids, unused;
    float4 both = float4(patchIds, worldIds);
    TopTwo(float4(patchWeights, worldWeights), both, both, weights, ids, unused);
    float zone = ZoneAt(v1.zw, v2.xz);
    float2 world = t0.Sample(s0, v1.zw).xy * 2.0 - 1.0, patch = t5.Sample(s5, v1.xy).xw * 2.0 - 1.0;
    float2 lean = v3.z * (patch - world) - patch;
    float3 albedo, shape;
    float strength;
    FarMaterial(zone, weights, ids, lean, v2.xz, albedo, shape, strength);
    return FarShade(albedo, shape, strength, lean, v1, v2, v3);
}

// Far terrain, "fastterrainshader_global": the world maps only.
float4 FarMain(float4 position : SV_Position, float4 v1 : TEXCOORD0, float4 v2 : TEXCOORD1, float4 v3 : TEXCOORD2) : SV_Target
{
    float2 weights, ids;
    Materials(t8.Sample(s8, v1.zw), t9.Sample(s9, v1.zw), weights, ids);
    weights /= dot(weights, 1.0);
    float zone = ZoneAt(v1.zw, v2.xz);
    float2 lean = -(t0.Sample(s0, v1.zw).xy * 2.0 - 1.0);
    float3 albedo, shape;
    float strength;
    FarMaterial(zone, weights, ids, lean, v2.xz, albedo, shape, strength);
    return FarShade(albedo, shape, strength, lean, v1, v2, v3);
}
#endif
)";

// Paved roads, the stock "splineroad" pixel shader, and dirt roads, "dirtroad" in DirtMain. Two road surfaces from an atlas strip blended along the spline,
// world detail, lane markings, rotated crack stamps from a 2 x 2 atlas placed per cell by a lookup table, sun shadows
// from three cascades (soft with a blocker search when cb4[3].y is set), sky, sun specular and up to four point lights.
// ROAD 1 warps the surface strip along the road by smooth noise, picks crack stamps by a hash of the cell
// instead of a table that repeats every eight cells, and fades both towards their average colour with distance.
// Without ROAD the stock shader compiles.
constexpr char kRoad[] = R"(
#ifndef ROAD
#define ROAD 0
#endif
cbuffer Globals : register(b0) { float4 cb0[145]; };
cbuffer Material : register(b1) { float4 cb1[1]; };
cbuffer Shadows : register(b4) { float4 cb4[5]; };
Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t4 : register(t4);
Texture2D t5 : register(t5);
Texture2D<uint4> t6 : register(t6);
Texture2D t11 : register(t11);
Texture2D t12 : register(t12);
SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s4 : register(s4);
SamplerState s5 : register(s5);
SamplerState s11 : register(s11);
SamplerComparisonState s12 : register(s12);
SamplerState s13 : register(s13);

static const float2 kDisk[12] = {
    float2(asfloat(0x3cf75d9a), asfloat(0x3d9f1173)), float2(asfloat(0xbe190c0b), asfloat(0xbd970bd0)),
    float2(asfloat(0x3e75cdd5), asfloat(0xbd8f0f9d)), float2(asfloat(0xbe314014), asfloat(0x3e91d9f5)),
    float2(asfloat(0xbda5d420), asfloat(0xbed14424)), float2(asfloat(0x3ece4e6a), asfloat(0x3e979229)),
    float2(asfloat(0xbf1476c0), asfloat(0x3d80baa6)), float2(asfloat(0x3ee16356), asfloat(0xbf002b1f)),
    float2(asfloat(0x3c7a0d78), asfloat(0x3f3ff5d8)), float2(asfloat(0xbf134528), asfloat(0xbf1a5882)),
    float2(asfloat(0x3f6a22d5), asfloat(0x3d7c58ac)), float2(asfloat(0xbf47f7ad), asfloat(0x3f1fd72c))};

#if ROAD
float RoadHash(float2 p)
{
    p = frac(p * float2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return frac((p.x + p.y) * p.x);
}

// Offset along the road strip from smooth 1D value noise with one random value per repeat, within +-0.25 repeats.
// Its slope stays above -0.75, so the warped strip only stretches or squeezes and never shows a feature twice.
float RoadWarp(float v)
{
    float index = floor(v);
    float a = RoadHash(float2(index, 11.9)), b = RoadHash(float2(index + 1.0, 11.9));
    return (lerp(a, b, smoothstep(0.0, 1.0, v - index)) - 0.5) * 0.5;
}

// Surface colour of both road kinds with the strip warped along the road, so each repeat shifts and stretches by its
// own amount without a seam. Past 25 m the strip fades to a coarse mip, and past 90 m to its average along the road.
float4 RoadSurface(float4 uv, float blend, float reach)
{
    float2 warp = float2(0.0, RoadWarp(uv.y));
    float4 near = lerp(t0.Sample(s0, uv.xy + warp), t0.Sample(s0, uv.zw + warp), blend);
    float4 coarse = lerp(t0.SampleBias(s0, uv.xy + warp, 3.0), t0.SampleBias(s0, uv.zw + warp, 3.0), blend);
    return lerp(near, coarse, smoothstep(25.0, 90.0, reach));
}
#endif

// Shadow comparisons of four taps around a cascade position.
float Cascade(float2 at, float depth)
{
    float4 taps;
    taps.x = t12.SampleCmpLevelZero(s12, cb0[12].w * float2(0.75, asfloat(0x3daaaaab)) + at, depth);
    taps.y = t12.SampleCmpLevelZero(s12, cb0[12].w * float2(-0.25, 0.25) + at, depth);
    taps.z = t12.SampleCmpLevelZero(s12, cb0[12].w * float2(-0.75, asfloat(0xbdaaaaab)) + at, depth);
    taps.w = t12.SampleCmpLevelZero(s12, cb0[12].w * float2(0.25, asfloat(0xbdaaaaab)) + at, depth);
    return dot(taps, 0.25);
}

// Up to four point lights from the light grid cell at a world position.
float3 Lamps(float3 world, float3 n)
{
    float3 local = world - cb0[7].xyz;
    uint4 lights = t6.Load(int3(int2(local.xz * cb0[8].x + cb0[8].y), 0));
    float3 lamps = 0.0;
    if (lights.x)
    {
        float3 toA = cb0[lights.x + 15].xyz - local, toB = cb0[lights.y + 15].xyz - local;
        float da = dot(toA, toA), db = dot(toB, toB);
        float fa = saturate(-da * cb0[lights.x + 15].w + 1.0), fb = saturate(-db * cb0[lights.y + 15].w + 1.0);
        float la = saturate(rsqrt(da) * fa * fa * dot(toA, n)), lb = saturate(rsqrt(db) * fb * fb * dot(toB, n));
        lamps = la * cb0[lights.x + 80].xyz + lb * cb0[lights.y + 80].xyz;
        if (lights.z)
        {
            float3 toC = cb0[lights.z + 15].xyz - local, toD = cb0[lights.w + 15].xyz - local;
            float dc = dot(toC, toC), dd = dot(toD, toD);
            float fc = saturate(-dc * cb0[lights.z + 15].w + 1.0), fd = saturate(-dd * cb0[lights.w + 15].w + 1.0);
            float lc = saturate(rsqrt(dc) * fc * fc * dot(toC, n)), ld = saturate(rsqrt(dd) * fd * fd * dot(toD, n));
            lamps = ld * cb0[lights.w + 80].xyz + (lc * cb0[lights.z + 80].xyz + lamps);
        }
    }
    return lamps;
}

// Sun shadow from three cascades, soft with a blocker search when cb4[3].y is set.
float SunShadow(float2 v0, float3 v2, float3 v3, float3 v4)
{
    float shadow = 1.0;
    if (asuint(cb4[3].x))
    {
        float e0 = max(abs(v2.y * 30.0 - 5.0), abs(v2.x * 10.0 - 5.0));
        float e1 = max(abs(v3.y * 30.0 - 15.0), abs(v3.x * 10.0 - 5.0));
        float e2 = max(abs(v4.y * 30.0 - 25.0), abs(v4.x * 10.0 - 5.0));
        float dither = frac(dot(v0.xy, float2(asfloat(0x3eef965b), asfloat(0xbf342246))));
        float lit;
        if (asuint(cb4[3].y))
        {
            float angle = dither * asfloat(0x40c90fdb) + asfloat(0xc0490fdb);
            float2 spin = float2(sin(angle), cos(angle)) * asfloat(0x3c03126f);
            float into1 = saturate(e0 + asfloat(0xc079999a)), into2 = saturate(e1 - 4.0);
            spin *= 1.0 - into1;
            float d0 = saturate(v2.z), d1 = saturate(v3.z), d2 = saturate(v4.z);
            bool open = t12.Sample(s13, v2.xy).x >= d0;
            float near = d0 * 70.0;
            float2 axisU = spin, axisV = spin.yx * float2(-1.0, 1.0);
            float2 blockers = 0.0;
            [unroll] for (int i = 0; i < 12; ++i)
            {
                float2 at = float2(dot(float3(axisU, v2.x), float3(kDisk[i], 1.0)), dot(float3(axisV, v2.y), float3(kDisk[i], 1.0)));
                float depth = saturate(-t12.Sample(s13, at).x * 70.0 + near);
                blockers += float2(depth, 0.0 < depth ? 1.0 : 0.0) + (i == 0 ? float2(0.0, asfloat(0x358637bd)) : 0.0);
            }
            float spread = blockers.x / blockers.y + asfloat(0x3cf5c28f);
            axisU *= spread;
            axisV *= spread;
            float sum = open ? asfloat(0x3dcccccd) : 0.0;
            [unroll] for (int j = 0; j < 12; ++j)
                sum += t12.SampleCmpLevelZero(s12, float2(dot(float3(axisU, v2.x), float3(kDisk[j], 1.0)),
                    dot(float3(axisV, v2.y), float3(kDisk[j], 1.0))), d0);
            float soft = sum * asfloat(0x3da94196);
            lit = into1 * (Cascade(v3.xy, d1) - soft) + soft;
            lit = into2 * (Cascade(v4.xy, d2) - lit) + lit;
        }
        else
        {
            bool in0 = e0 + dither < asfloat(0x409e6666), in1 = e1 + dither < asfloat(0x409e6666);
            float3 pick = in1 ? v3.zxy : v4.zxy;
            pick = in0 ? v2.zxy : pick;
            lit = Cascade(pick.yz, saturate(pick.x));
        }
        shadow = saturate(saturate(saturate(e2 - 4.0) + lit) * cb0[9].z + cb0[9].w);
    }
    return shadow;
}

float4 main(float4 v0 : SV_Position, float2 v1 : TEXCOORD0, float3 v2 : TEXCOORD1, float3 v3 : TEXCOORD2,
            float3 v4 : TEXCOORD3, float4 v5 : TEXCOORD4, float4 v6 : TEXCOORD5, float4 v7 : TEXCOORD6,
            float4 v8 : TEXCOORD7, float4 v9 : TEXCOORD8) : SV_Target
{
#if ROAD
    float reach = length(cb0[5].xyz - v5.xyz);
    float4 base = RoadSurface(v7, v6.w, reach);
#else
    float4 base = t0.Sample(s0, v7.xy);
    base = v6.w * (t0.Sample(s0, v7.zw) - base) + base;
#endif
    float4 detail = t4.Sample(s4, v8.xy);
    float4 marking = t5.Sample(s5, (detail.xy * 2.0 - 1.0) * asfloat(0x3b449ba6) + v6.xy);
    // Crack stamps from the four cells around the point: (u-1, v-1), (u-1, v), (u, v-1), (u, v).
    float2 cell = floor(v8.zw);
    float4 cu = cell.xxyy + float4(-1.0, 0.0, -1.0, 0.0);
    float4 fu = v8.zzww - cell.xxyy + float4(1.0, 0.0, 1.0, 0.0);
    float4 stampA, stampB, stampC, stampD;
#if ROAD
    float2 cellA = float2(cu.x, cu.z), cellB = float2(cu.x, cu.w), cellC = float2(cu.y, cu.z), cellD = float2(cu.y, cu.w);
    stampA = t1.Sample(s1, float2(RoadHash(cellA), RoadHash(cellA + 41.3)));
    stampB = t1.Sample(s1, float2(RoadHash(cellB), RoadHash(cellB + 41.3)));
    stampC = t1.Sample(s1, float2(RoadHash(cellC), RoadHash(cellC + 41.3)));
    stampD = t1.Sample(s1, float2(RoadHash(cellD), RoadHash(cellD + 41.3)));
#else
    stampA = t1.Sample(s1, float2(cu.x, cu.z) * float2(asfloat(0x3f21986e), asfloat(0x3dfc6341)));
    stampB = t1.Sample(s1, float2(cu.x, cu.w) * float2(asfloat(0x3f21986e), asfloat(0x3dfc6341)));
    stampC = t1.Sample(s1, float2(cu.y, cu.z) * float2(asfloat(0x3f21986e), asfloat(0x3dfc6341)));
    stampD = t1.Sample(s1, float2(cu.y, cu.w) * float2(asfloat(0x3f21986e), asfloat(0x3dfc6341)));
#endif
    float4 px = float4(stampA.x, stampB.x, stampC.x, stampD.x), py = float4(stampA.y, stampB.y, stampC.y, stampD.y);
    float4 size = float4(stampA.z, stampB.z, stampC.z, stampD.z), pw = float4(stampA.w, stampB.w, stampC.w, stampD.w);
    float4 grow = 1.0 / min(max((size * 2.0 - 1.0) * asfloat(0x3e99999a) + 1.0, 0.0), asfloat(0x3f3504f3));
    float4 su = (fu.xxyy - px) * grow - 0.5;
    float4 sv = (fu.zwzw - py) * grow - 0.5;
    float4 turn = sqrt(px * size + pw * py) * asfloat(0x4048f5c3);
    float4 s = sin(turn), c = cos(turn);
    float4 ru = (su * c - sv * s) + 0.5;
    float4 rv = (su * s + sv * c) + 0.5;
    float4 inside = (ru <= 11.0 ? 1.0 : 0.0) * (rv <= 11.0 ? 1.0 : 0.0) * (ru >= 1.0 ? 1.0 : 0.0) * (rv >= 1.0 ? 1.0 : 0.0);
    inside *= v6.z != 0.0 ? 1.0 : 0.0;
#if ROAD
    inside *= 1.0 - smoothstep(25.0, 90.0, reach) * 0.7;
#endif
    ru = (ru + floor(size * 2.0)) * 0.5;
    rv = (rv + floor(pw * 2.0)) * 0.5;
    float3 cracks = (1.0 - t2.Sample(s2, float2(ru.x, rv.x)).xyz) * inside.x;
    cracks = (1.0 - t2.Sample(s2, float2(ru.y, rv.y)).xyz) * inside.y + cracks;
    cracks = (1.0 - t2.Sample(s2, float2(ru.z, rv.z)).xyz) * inside.z + cracks;
    cracks = (1.0 - t2.Sample(s2, float2(ru.w, rv.w)).xyz) * inside.w + cracks;
    float3 crack = 1.0 - cracks;
    float bright = min(length(crack) * asfloat(0x3f169697), 1.0);
    float gloss = marking.w * (base.w * bright);
    float3 tint = base.w * (detail.xyz - 1.0) + 1.0;
    float3 surface = base.xyz * (gloss * (marking.xyz + 1.0 - tint) + tint);
    float3 albedo = crack * surface;
    float shadow = SunShadow(v0.xy, v2, v3, v4);
    // Lighting.
    float4 occlusion = t11.Sample(s11, v1.xy);
    float horizon = max(saturate(cb0[0].z - dot(occlusion.wy, cb0[0].xy)), cb0[10].w);
    float shade = horizon * shadow;
    float3 n = normalize(v9.xyz);
    float3 sky = saturate(n.y * 0.5 + 0.5) * (cb0[10].xyz - cb0[11].xyz) + cb0[11].xyz;
    float sun = saturate(dot(-cb0[4].xyz, n)) * shade * (occlusion.x * 0.5 + 0.5);
    float power = (10.0 - gloss * 8.0) - surface.x * crack.x;
    float3 halfway = normalize(normalize(cb0[5].xyz - v5.xyz) - cb0[4].xyz);
    float3 shine = exp2(power * log2(saturate(dot(n, halfway)))) * cb0[1].xyz;
    float strength = detail.x * shade * base.w * bright * cb1[0].x * 0.5;
    shine *= strength * strength;
    float3 lamps = Lamps(v5.xyz, n);
    float3 color = albedo * (cb0[3].xyz * sun + (sky * occlusion.x + lamps)) + shine;
    color = (color - cb0[13].xyz) * min(exp2(-v9.w), 1.0) + cb0[13].xyz;
    if (asuint(cb4[3].w) != 0 && base.w * v5.w - cb4[4].x < 0.0)
        discard;
    return float4(color, base.w * v5.w);
}

// Dirt roads, the stock "dirtroad" pixel shader: the two surfaces, shadows, sky, sun and point lights.
float4 DirtMain(float4 v0 : SV_Position, float3 v1 : TEXCOORD0, float3 v2 : TEXCOORD1, float3 v3 : TEXCOORD2,
                float3 v4 : TEXCOORD3, float4 v5 : TEXCOORD4, float4 v6 : TEXCOORD5, float4 v7 : TEXCOORD6) : SV_Target
{
#if ROAD
    float4 base = RoadSurface(v7, v1.z, length(cb0[5].xyz - v5.xyz));
#else
    float4 base = t0.Sample(s0, v7.xy);
    base = v1.z * (t0.Sample(s0, v7.zw) - base) + base;
#endif
    float shadow = SunShadow(v0.xy, v2, v3, v4);
    float4 occlusion = t11.Sample(s11, v1.xy);
    float horizon = max(saturate(cb0[0].z - dot(occlusion.wy, cb0[0].xy)), cb0[10].w);
    float3 n = normalize(v6.xyz);
    float3 sky = (saturate(n.y * 0.5 + 0.5) * (cb0[10].xyz - cb0[11].xyz) + cb0[11].xyz) * occlusion.x;
    float sun = saturate(dot(-cb0[4].xyz, n)) * horizon * shadow * (occlusion.x * 0.5 + 0.5);
    float3 color = base.xyz * (sun * cb0[3].xyz + sky + Lamps(v5.xyz, n)) - cb0[13].xyz;
    color = color * min(exp2(-v6.w), 1.0) + cb0[13].xyz;
    if (asuint(cb4[3].w) != 0 && base.w * v5.w - cb4[4].x < 0.0)
        discard;
    return float4(color, base.w * v5.w);
}
)";
}
}
