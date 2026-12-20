#pragma once

#include "Ocean.h"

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

// The sea at a rest position over water depth metres deep. still is 1 on rivers and lakes, which carry no swell. size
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

// NVIDIA water surface, nvwatershader_lod0, pixel shader by default and vertex shader with VERTEX 1. WATER 0 compiles
// the stock pair. 1 is a new surface: the vertex shader moves the grid by the sea in ocean::Constants at b6, shrinking
// the waves over the water depth it reads from the hardware depth copy at t7 and the depth terms of the pixel
// shader's material bound at b4 and probed around each vertex, and finds river channels from the banks around it. The pixel shader lights
// it with GGX sun specular, Schlick fresnel and roughness from the weather and the waves lost to distance, absorbs
// and scatters light through the water depth, lights thin crests from behind, rings rain drops, runs flowing ripples
// along rivers, and draws whitecaps, shore foam that washes in from the waterline and the wake in the Wake constants
// at b5. 2 also traces screen-space reflections through the scene copy. Textures: t1 planar sky reflection, t2
// caustics in alpha, t5 scene copy, t6 foam, t7 hardware depth copy, t9 and t10 wave normals, t11 ripple normals.
constexpr char kWater[] = R"(
#if WATER >= 1
static const float kSeaLevel = 200.0;
// The sea clock in oceanWeather.z wraps every kClockPeriod seconds.
static const float kClockPeriod = )" JC2_STRINGIFY(GRAPHICS_CLOCK_PERIOD) R"(;
)" JC2_WATER_OCEAN R"(
#endif
#if VERTEX
cbuffer Globals : register(b0) { float4 globals[14]; };
cbuffer Reflection : register(b1) { float4 mirror[5]; };
cbuffer Waves : register(b2) { float4 waves[4]; };
cbuffer World : register(b3) { float4 world[3]; };
Texture2D displacement : register(t0);
Texture2D detailDisplacement : register(t1);
Texture2D rippleHeights : register(t2);
SamplerState displacementSampler : register(s0);
SamplerState detailSampler : register(s1);
SamplerState rippleSampler : register(s2);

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
    float4 river : TEXCOORD6; // Flow direction times channel share, still share, water depth in metres.
    float4 rest : TEXCOORD7;  // Rest position, crest height from -1 to 1, crest folding.
#endif
};

#if WATER >= 1
cbuffer WaterMaterial : register(b4) { float4 waterMaterial[2]; };
Texture2D bedDepth : register(t7);

float4 Project(float3 p)
{
    return p.z * globals[1] + p.x * globals[0] + p.y * globals[2] + globals[3];
}

// Water depth in metres below a point on the rest surface, from the scene depth behind it along the view: the drop of
// the view ray between the surface and the bed. Negative where something stands in front of the point. seen is 1 well
// inside the screen and falls to 0 over the outer quarter, so what a probe reports never switches between neighbouring
// vertices.
float BedDepth(float3 p, out float seen)
{
    float4 clip = Project(p);
    float2 ndc = clip.xy / max(clip.w, 1e-3);
    seen = clip.w > 0.0 ? saturate((1.0 - max(abs(ndc.x), abs(ndc.y))) * 4.0) : 0.0;
    uint width, height;
    bedDepth.GetDimensions(width, height);
    float2 size = float2(width, height);
    float2 texel = min(saturate(ndc * float2(0.5, -0.5) + 0.5) * size, size - 1.0);
    float raw = bedDepth.Load(int3(texel, 0)).x;
    float scene = 1.0 / (raw * waterMaterial[1].x + waterMaterial[1].y);
    float surface = clip.w - clip.z;
    return (scene - surface) * max(waves[0].z - p.z, 0.5) / max(surface, 1e-3);
}

// Share of land at a probe's water depth: dry ground or something standing out of the water. Rocks under the surface
// are not banks.
float Land(float probe)
{
    return saturate(1.0 - (probe + 0.1) / 0.3);
}

static const float kRings[3] = {8.0, 25.0, 60.0};

// Banks around q, from probes on three rings in eight directions. Returns the channel share: land on both sides along
// some direction, at any of the rings, and continuing into both neighbouring directions, so a lone rock is not a bank. doubled sums each pair's direction at double angle, weighted by its banks. blind
// is the share of pairs with a side that found no land but has probes off screen.
float Banks(float3 q, inout float2 doubled, out float blind)
{
    float land[8];
    float unknown[8];
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        land[i] = 0;
        float hidden = 0;
        float angle = i * 0.7853982;
        [unroll]
        for (int ring = 0; ring < 3; ++ring)
        {
            float seen;
            float probe = BedDepth(q + float3(cos(angle), sin(angle), 0.0) * kRings[ring], seen);
            land[i] = max(land[i], Land(probe) * seen);
            hidden = max(hidden, 1.0 - seen);
        }
        unknown[i] = hidden * saturate(1.0 - land[i] * 2.0);
    }
    float side[8];
    [unroll]
    for (int k = 0; k < 8; ++k)
        side[k] = land[k] * min(land[(k + 1) % 8], land[(k + 7) % 8]);
    float channel = 0;
    blind = 0;
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        float banks = side[j] * side[j + 4];
        float angle = j * 0.7853982 + 1.5707963;
        doubled += float2(cos(2.0 * angle), sin(2.0 * angle)) * banks;
        channel = max(channel, banks);
        blind += max(unknown[j], unknown[j + 4]) * 0.25;
    }
    return channel;
}

// The water around a rest point. Returns the water depth below the point: the depth read along the view, bounded by
// each probe's depth plus a steep sea bed's drop over the distance, which keeps shallows shallow where the view skims a
// shelving beach. river receives the flow direction along a channel and the channel share. Where the banks beside the
// point are off screen, as on a wide river under the camera, the channel comes from points 20, 40 and 70 m further
// from the camera, whose banks are in view. Rivers run away from the middle of the map, towards the coast.
float Surroundings(float3 p, float distance, out float3 river)
{
    static const float kBedSlope = 0.15;
    float seen;
    float depth = BedDepth(p, seen);
    float bound = 200.0;
    [unroll]
    for (int ring = 0; ring < 3; ++ring)
    {
        [unroll]
        for (int i = 0; i < 8; ++i)
        {
            float angle = i * 0.7853982;
            float probe = BedDepth(p + float3(cos(angle), sin(angle), 0.0) * kRings[ring], seen);
            bound = seen > 0.0 ? min(bound, max(probe, 0.0) + kBedSlope * kRings[ring]) : bound;
        }
    }
    float2 doubled = 0;
    float blind;
    float channel = Banks(p, doubled, blind);
    [branch]
    if (blind > 0.0 && channel < 1.0)
    {
        float2 away = normalize(p.xy - waves[0].xy + 1e-3);
        // One hidden side is enough to leave the local test unsure, so the remote points count in full.
        float trust = saturate(blind * 4.0);
        [unroll]
        for (int k = 1; k <= 3; ++k)
        {
            float2 remoteDoubled = 0;
            float remoteBlind;
            float remote = Banks(p + float3(away * (20.0 * k * k - 10.0 * k + 10.0), 0.0), remoteDoubled, remoteBlind) * trust;
            doubled += remoteDoubled * trust;
            channel = max(channel, remote);
        }
    }
    float angle = 0.5 * atan2(doubled.y, doubled.x + 1e-6);
    float2 flow = float2(cos(angle), sin(angle));
    flow *= dot(flow, p.xy) < 0.0 ? -1.0 : 1.0;
    river = float3(flow, channel * saturate((800.0 - distance) / 200.0));
    // Something standing in front of the point hides it: the probes beside it carry the depth.
    return clamp(depth < 0.0 ? bound : min(depth, bound), 0.0, 200.0);
}
#endif

Surface VertexMain(float4 vertex : POSITION)
{
    Surface output;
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
#if WATER >= 1
    float3 rest = p;
    float far = length(waves[0].xy - p.xy);
    float3 river;
    float depth = Surroundings(rest, far, river);
    float lake = saturate((rest.z - kSeaLevel - 2.0) / 3.0);
    float still = max(river.z, lake);
    // The grid coarsens with distance; past 2 km the waves ease to half height so the horizon stays calm.
    Sea sea = Ocean(rest.xy, depth, still, max(1.5, far * 0.01));
    float easing = lerp(1.0, 0.5, saturate((far - 2000.0) / 4000.0));
    offset += sea.offset * easing;
    output.river = float4(river.xy * river.z, still, depth);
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
    output.view = waves[0].xyz - p;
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
    output.halfway.xyz = normalize(halfway);
    output.projected = p.z * mirror[2].xyw;
    output.projected = p.x * mirror[1].xyw + output.projected;
    output.projected = p.y * mirror[3].xyw + output.projected;
    output.projected += mirror[4].xyw;
    return output;
}
#else
cbuffer Globals : register(b0) { float4 globals[15]; };
cbuffer Material : register(b1) { float4 material[7]; };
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
    float4 river : TEXCOORD6;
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
// Wake trail, newest first: world x and z, age in seconds, speed in m/s. terms: sample count, hull half-width, reach
// from the newest sample, lifetime in seconds.
cbuffer Wake : register(b5) { float4 wakeTrail[16]; float4 wakeTerms; };

float Square(float value)
{
    return value * value;
}

// Returns the wake's foam at a point on the water and adds its ripple slope. Behind the source a turbulent stripe as
// wide as the hull and two Kelvin arms spread at about 19.5 degrees, fading with age; ahead of it a bow wave that grows
// with speed.
float Wake(float2 position, inout float2 slope)
{
    float count = wakeTerms.x;
    [branch]
    if (count < 2.0 || distance(position, wakeTrail[0].xy) > wakeTerms.z)
        return 0.0;
    float width = wakeTerms.y;
    // The trail segment closest to the point.
    float best = 1e9;
    float2 closest = 0, along = 0;
    float age = 0, speed = 0, start = 0;
    [loop]
    for (int i = 0; i < 15; ++i)
    {
        if (i + 1 >= count)
            break;
        float4 a = wakeTrail[i], b = wakeTrail[i + 1];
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
            start = i == 0 ? t : 1.0;
        }
    }
    float moving = saturate((speed - 0.5) / 4.0);
    float life = Square(saturate(1.0 - age / wakeTerms.w));
    float spread = width + age * speed * 0.35;
    float lateral = best;
    float centre = exp(-Square(lateral / (width * (1.0 + age * 0.6))));
    float armWidth = 0.35 + age * 0.35;
    float arm = exp(-Square((lateral - spread) / armWidth));
    // Points beside or ahead of the newest sample get no trail wake; the bow wave covers them.
    float2 heading = -normalize(wakeTrail[1].xy - wakeTrail[0].xy + float2(1e-5, 0));
    float2 fromHead = position - wakeTrail[0].xy;
    float behind = saturate(-dot(fromHead, heading) / max(width, 0.1) + 0.5);
    float trail = (centre * 0.9 + arm * 0.7) * moving * life * (start > 0.0 ? 1.0 : behind);
    // Ripples running out across the arms.
    float2 side = lateral > 1e-3 ? (position - closest) / lateral : 0;
    float rippleEnvelope = exp(-Square((lateral - spread) / (armWidth * 3.0))) * moving * life;
    float phase = (lateral - spread) * 5.0;
    slope -= side * (0.06 * 5.0 * cos(phase) * rippleEnvelope) * waves[0].x;
    // Bow wave: a ring around the front of the hull, stronger with speed.
    float headSpeed = wakeTrail[0].w;
    float ring = exp(-Square((length(fromHead) - width * 1.2) / (width * 0.5)));
    float front = saturate(dot(fromHead, heading) / max(width, 0.1) + 0.6);
    float bow = ring * front * saturate((headSpeed - 1.0) / 8.0);
    slope -= normalize(fromHead + 1e-5) * (0.4 * bow * cos(length(fromHead) * 4.0)) * waves[0].x;
    return saturate(max(trail, bow));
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

// One detail layer: a pack normal map at a scale in tiles per metre, turned by angle and carried at velocity in metres
// per second. The drift is rounded to whole tiles per clock period, so the clock wrapping never jumps the texture.
// Returns the world slope.
float2 DetailLayer(Texture2D map, float2 position, float scale, float angle, float2 velocity, float clock)
{
    float2 axisU = float2(cos(angle), sin(angle)), axisV = float2(-axisU.y, axisU.x);
    float2 rate = round(float2(dot(velocity, axisU), dot(velocity, axisV)) * scale * kClockPeriod) / kClockPeriod;
    float2 uv = float2(dot(position, axisU), dot(position, axisV)) * scale - rate * clock;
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

#if WATER >= 2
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
    for (int i = 0; i < 40; ++i)
    {
        previous = travel;
        stride *= 1.15;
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
        float fade = border.x * border.y * (1.0 - smoothstep(0.6, 1.0, i / 40.0)) * saturate(ray.y * 8.0) *
            saturate(1.0 - 4.0 * dot(ray, -view));
        return float4(scene.SampleLevel(sceneSampler, hitUv, 0).rgb, fade);
    }
    return 0;
}
#endif

#if WATER >= 1
Output main(Surface input)
{
    // Vectors in the water frame: x and y are world x and z, z is up.
    float3 toEye = input.view;
    float distance = length(toEye);
    float3 eye = toEye / max(distance, 1e-3);
    float3 sun = normalize(material[2].xzy);
    float footprint = max(length(fwidth(input.foamUv.xy)), 1e-3);
    float storm = oceanWind.w, rain = oceanWeather.x, clock = oceanWeather.z;
    float still = input.river.z, waterDepth = input.river.w;
    float channel = length(input.river.xy);
    float2 flow = channel > 1e-3 ? input.river.xy / channel : 0;
    // Beside a bank the channel runs along the bank: drop the part of the flow that crosses the depth contours.
    {
        float2x2 toScreen = float2x2(ddx(input.foamUv.xy), ddy(input.foamUv.xy));
        float bedHere = max(LinearDepth(depth.Sample(depthSampler, input.position.xy * globals[8].zw).x) - input.halfway.w, 0.0);
        float2 depthStep = float2(ddx(bedHere), ddy(bedHere));
        float determinant = toScreen[0].x * toScreen[1].y - toScreen[0].y * toScreen[1].x;
        float2 across = float2(toScreen[1].y * depthStep.x - toScreen[0].y * depthStep.y,
            -toScreen[1].x * depthStep.x + toScreen[0].x * depthStep.y) / (abs(determinant) > 1e-8 ? determinant : 1e-8);
        float steep = length(across);
        across = steep > 1e-4 ? across / steep : 0;
        float2 along = flow - dot(flow, across) * across;
        float bankShare = saturate(steep * 4.0) * exp(-bedHere / 4.0);
        flow = dot(along, along) > 0.04 ? normalize(lerp(flow, normalize(along), bankShare)) : flow;
    }

    // Swell and wind waves, per pixel at the rest position.
    Sea sea = Ocean(input.rest.xy, waterDepth, still, footprint * 2.0);
    float2 gradient = sea.gradient;

    // Fine ripples from the game's normal textures, in its slope units over waves[0].x.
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
    // Rivers carry the same ripples along the channel, two phases half a cycle apart so the stretch never shows.
    [branch]
    if (channel > 0.01)
    {
        float metre = length(ddx(input.uv)) / max(length(ddx(input.foamUv.xy)), 1e-6);
        // Two-second cycles at 0.8 m/s, a calm river's surface speed.
        float cycle = frac(clock * 0.5);
        float2 travel = flow * 0.8 * 2.0 * metre;
        float2 shiftA = travel * cycle, shiftB = travel * frac(cycle + 0.5) + 0.37;
        float2 flowing = lerp(Detail(waveUv - shiftA, (input.uv - shiftA) * waves[0].y, waveWeight),
            Detail(waveUv - shiftB, (input.uv - shiftB) * waves[0].y, waveWeight), abs(1.0 - 2.0 * cycle));
        detail = lerp(detail, flowing, channel);
    }
    detail *= lerp(0.7, 1.4, storm) * 0.4;
    // Pack detail at four unrelated scales and directions, with a slow noise swelling and calming patches of it.
    // At sea the layers drift downwind, slower than the waves they draw so the surface never slides; on rivers they
    // ride the current at 0.6 to 0.9 m/s; still water barely drifts.
    float2 wind = oceanWind.xy * (1.0 - channel) + flow * channel;
    float baseAngle = atan2(wind.y, wind.x);
    float drift = lerp(lerp(0.8, 0.15, still), 1.0, channel);
    float patchy = lerp(0.55, 1.35, PackNoise(input.foamUv.xy * 0.013 + 0.51));
    float2 packDetail = DetailLayer(packDetailA, input.foamUv.xy, 1.0, baseAngle + 0.3, wind * (0.6 * drift), clock) * 0.10 +
        DetailLayer(packDetailA, input.foamUv.xy, 0.37, baseAngle - 0.45, wind * (0.7 * drift), clock) * 0.12 +
        DetailLayer(packDetailB, input.foamUv.xy, 0.137, baseAngle + 0.8, wind * (0.8 * drift), clock) * 0.14 +
        DetailLayer(packDetailB, input.foamUv.xy, 0.051, baseAngle - 0.2, wind * (0.9 * drift), clock) * 0.12;
    packDetail *= patchy * lerp(0.6, 1.5, storm) * lerp(1.0, 0.7, still * (1.0 - channel));
    float2 wakeSlope = 0;
    float wakeFoam = Wake(input.foamUv.xy, wakeSlope);
    gradient -= (detail + wakeSlope) / waves[0].x;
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
    float2 ndc = float2(refractUv.x, 1.0 - refractUv.y) * 2.0 - 1.0;
    float4 bed = rawBed * material[5] + (ndc.y * material[4] + ndc.x * material[3]) + material[6];
    bed.xyz /= bed.w;
    float2 causticUv = -bed.y * 0.25 + bed.xz;
    float pattern = packCaustics.Sample(packSampler, causticUv * 0.3).x * 0.5 +
        packCaustics.Sample(packSampler, causticUv * 0.11 + 0.37).x;
    pattern += pattern;
    float bedBelow = max(thickness, 0.0) * max(toEye.z, 0.5) / max(surfaceDepth, 1e-3);
    // Caustics focus a little below the surface and fade out by 5 to 8 m.
    float clearShallows = saturate(bedBelow * 3.0) * (1.0 - smoothstep(5.0, 8.0, bedBelow)) * 0.5 *
        (1.0 - 0.85 * max(channel, still));
    bedColor *= saturate(saturate(200.0 - bed.y) * (1.0 - input.foamUv.z)) * (pattern * pattern * pattern) * 0.35 * clearShallows + 1.0;
    float toSurface = max(surfaceDepth, 1e-3);
    float path = max(bedDistance - surfaceDepth, 0.0) * distance / toSurface;
    float below = max(thickness, 0.0) * max(toEye.z, 0.5) / toSurface;
    // Inland water carries silt: it absorbs faster and scatters green-brown at the sea body's brightness, so a patch
    // the river test reads differently shows as a hue shift, not a pale blotch.
    float inland = max(channel, still);
    float turbidity = lerp(1.6, 2.2, inland);
    float3 transmit = exp2(-path * globals[14].w * turbidity * lerp(float3(3.5, 1.0, 0.7), float3(2.0, 1.1, 1.1), inland));
    float waterLuma = dot(globals[14].xyz, kLuma);
    float3 shallow = lerp(float3(0.24, 0.72, 0.62), float3(0.45, 0.66, 0.5), inland) * waterLuma * 1.3;
    float3 deep = lerp(float3(0.03, 0.16, 0.3), float3(0.08, 0.17, 0.2), inland) * waterLuma;
    float3 scatter = lerp(shallow, deep, saturate(below / lerp(8.0, 5.0, inland)));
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
    float2 reflectUv = normal.xy * material[1].z * 1.5 + (input.projected.xy / input.projected.z + float2(0.0, -0.01));
    float4 sky = reflection.SampleBias(reflectionSampler, reflectUv, roughness * 6.0);
    sky.rgb *= 0.9;
#if WATER >= 2
    float4 traced = TraceReflection(screen, input.position.xy, input.halfway.w, normal.xzy);
    sky.rgb = lerp(sky.rgb, traced.rgb * 0.85, traced.a);
#endif
    float clear = 1.0 - sky.w;
    float facing = saturate(dot(normal, eye));
    float fresnel = 0.02 + (max(1.0 - roughness, 0.02) - 0.02) * pow(1.0 - facing, 5.0);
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

    // Foam: clumped whitecaps, lace that washes in to the waterline, river bank streaks and wakes.
    float breakup = packFoam.Sample(packSampler, input.foamUv.xy * 0.21).x * 0.6 +
        packFoam.Sample(packSampler, input.foamUv.xy * 0.067 + 0.3).x * 0.6;
    // Whitecaps: clumps drawn out along the wind that cover more of the sea offshore and as the wind rises, on the
    // upper half of the waves, with a ragged texture that thins out where the cover is light.
    float2 downwind = oceanWind.xy, crosswind = float2(-oceanWind.y, oceanWind.x);
    float2 windUv = float2(dot(input.foamUv.xy, downwind), dot(input.foamUv.xy, crosswind));
    float clumps = packFoamBody.Sample(packSampler, windUv * float2(0.006, 0.016) + 0.61).x *
        (PackNoise(windUv * float2(0.004, 0.009) + 0.29) * 0.6 + 0.4) * 1.1;
    float offshore = saturate(waterDepth / 12.0) * (1.0 - channel);
    float cover = saturate(storm * 1.2 - 0.1) * offshore * 0.9;
    float crestZone = smoothstep(0.45, 0.8, input.rest.z * 0.5 + 0.5) * (0.6 + 0.4 * saturate(input.rest.w * 2.0));
    float whitecap = smoothstep(1.0 - cover, 1.0 - cover + 0.25, clumps * crestZone);
    whitecap *= smoothstep(1.1 - whitecap, 1.5 - whitecap, breakup);
    // Shore foam: fronts that run up the shelving bed to the waterline, torn into lace by the foam texture, thinning
    // where the cover is light. The fronts and the waterline share one depth term, so the foam never parts from the edge.
    // The shore textures run along the shore and from open water to the wave front: along comes from the direction in
    // which the depth changes, across from the phase of the front running in.
    float2x2 toScreen = float2x2(ddx(input.foamUv.xy), ddy(input.foamUv.xy));
    float2 depthStep = float2(ddx(below), ddy(below));
    float determinant = toScreen[0].x * toScreen[1].y - toScreen[0].y * toScreen[1].x;
    float2 seaward = float2(toScreen[1].y * depthStep.x - toScreen[0].y * depthStep.y,
        -toScreen[1].x * depthStep.x + toScreen[0].x * depthStep.y) / (abs(determinant) > 1e-8 ? determinant : 1e-8);
    seaward = dot(seaward, seaward) > 1e-8 ? normalize(seaward) : float2(0.0, 1.0);
    float along = dot(input.foamUv.xy, float2(-seaward.y, seaward.x));
    // Surf runs in at sea, 45 fronts per clock period; rivers and lakes only lap, 10 per period.
    float phase = below * lerp(6.0, 3.5, storm) + clock * (6.2832 / kClockPeriod) * lerp(45.0, 10.0, inland);
    float across = 1.0 - frac(phase / 6.2832);
    float wave = packShoreWave.Sample(packSampler, float2(along * 0.06, across)).x;
    float lace = packShore.Sample(packSampler, float2(along * 0.11, across)).x * 0.6 +
        packFoam.Sample(packSampler, input.foamUv.xy * 0.37 + 0.13).x * 0.35 + breakup * 0.3;
    float shoreBand = exp(-below / lerp(0.8, 1.6, storm));
    // The waterline term stays below full cover, so the lace still tears the band at the edge.
    float shoreCover = (shoreBand * (0.4 + 0.8 * wave) + 0.85 * saturate(1.0 - below / 0.5)) * lerp(1.0, 0.6, inland);
    float shoreFoam = smoothstep(1.0 - shoreCover, 1.45 - shoreCover, lace);
    float2 bank = float2(-flow.y, flow.x);
    // Streaks ride the current at 0.8 m/s: 40 m of texture five times per clock period.
    float streak = packFoam.Sample(packSampler, float2(dot(input.foamUv.xy, flow) * 0.05 - frac(clock * 5.0 / kClockPeriod) * 2.0,
        dot(input.foamUv.xy, bank) * 0.2)).x;
    float riverFoam = channel * smoothstep(0.6, 1.0, streak) * exp(-below / 0.8) * 0.7;
    float foamAmount = saturate(max(max(whitecap, shoreFoam), riverFoam));
    foamAmount = max(foamAmount, wakeFoam * smoothstep(0.1, 0.7, wakeFoam * (0.6 + breakup * 0.5)));
    // Bubbles thin the foam from inside.
    foamAmount *= lerp(0.7, 1.0, packFoamDetail.Sample(packSampler, input.foamUv.xy * 0.9).x);
    // Foam is a rough white surface lit by the sun and the scene's ambient light: dark at night.
    float3 foamColor = 0.8 * (globals[3].xyz * saturate(-globals[4].y) * (0.3 + 0.4 * nl) + globals[10].xyz);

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
}
}
