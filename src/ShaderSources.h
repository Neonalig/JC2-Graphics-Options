#pragma once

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

#define JC2_WATER_SWELL R"(
#if WATER >= 1
// Four Gerstner waves of swell, in metres in the water's frame: x and y across, z up. Rows hold the direction, the
// wavelength and the height. The ripple scroll advances with time; each wave turns a whole number of times per unit
// of scroll, so its phase stays continuous where the scroll wraps.
static const float4 kSwell[4] = {float4(0.83, 0.56, 64.0, 0.35), float4(0.39, 0.92, 41.0, 0.22),
                                 float4(0.97, -0.24, 27.0, 0.14), float4(0.62, 0.78, 97.0, 0.45)};
static const float kTurns[4] = {3.0, 4.0, 5.0, 2.0};

// Returns the swell's displacement and, in gradient, its height slope at a point.
float3 Swell(float2 position, float scroll, out float2 gradient)
{
    float3 offset = 0;
    gradient = 0;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        float k = 6.2831853 / kSwell[i].z;
        float phase = k * dot(kSwell[i].xy, position) - 6.2831853 * kTurns[i] * scroll;
        float s, c;
        sincos(phase, s, c);
        offset.xy += kSwell[i].xy * (kSwell[i].w * 0.6 * c);
        offset.z += kSwell[i].w * s;
        gradient += kSwell[i].xy * (kSwell[i].w * k * c);
    }
    return offset;
}
#endif
)"

// NVIDIA water surface, nvwatershader_lod0, pixel shader by default and vertex shader with VERTEX 1. WATER 0 compiles
// the stock pair; 1 lifts the surface by Gerstner swell that carries to the horizon and adds depth absorption, swell and
// roughness that last into the distance, Schlick fresnel, a sharper sun glint with a glitter path, wider shore foam
// and the wake of the trail in the Wake constants at b5; 2 also traces screen-space reflections through the scene copy.
// Textures: t1 planar sky reflection, t2 caustics in alpha, t5 scene copy, t6 foam, t7 hardware depth copy, t9 and t10
// wave normals, t11 ripple normals.
constexpr char kWater[] = R"(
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
)" JC2_WATER_SWELL R"(
struct Surface
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float3 view : TEXCOORD1;
    float4 foamUv : TEXCOORD2;
    float4 blend : TEXCOORD3;
    float4 halfway : TEXCOORD4;
    float3 projected : TEXCOORD5;
};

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
    p += offset;
    output.blend.y = offset.z;
#if WATER >= 1
    // The swell fades to half height over 2 to 6 km, where the grid is too coarse to carry it.
    float2 gradient;
    float far = length(globals[4].xz - p.xy);
    p += Swell(p.xy, waves[1].z, gradient) * lerp(1.0, 0.5, saturate((far - 2000.0) / 4000.0));
#endif
    float4 clip = p.z * globals[1];
    clip = p.x * globals[0] + clip;
    clip = p.y * globals[2] + clip;
    clip += globals[3];
    output.position = clip;
    float depth = clip.w - clip.z;
    output.view = waves[0].xyz - p;
    float height = 1.0 - min(p.z * globals[13].z - globals[13].x, globals[13].y);
    float fade = saturate(depth * globals[13].w);
    output.foamUv.w = depth * globals[12].z + (fade * height - globals[12].x);
    output.halfway.w = depth;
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
)" JC2_WATER_SWELL R"(
static const float3 kLuma = float3(0.2125, 0.7154, 0.0721);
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

// Marches the reflected ray through the hardware depth copy and returns the scene colour it hits, with the hit's
// confidence in alpha. material[3] to [6] map (ndc x, ndc y, hardware depth, 1) to homogeneous world space.
float4 TraceReflection(float2 screen, float waterDepth, float3 normal)
{
    float4x4 toWorld = float4x4(material[3], material[4], material[5], material[6]);
    float4x4 toScreen = Inverse(toWorld);
    float raw = (1.0 / waterDepth - material[1].y) / material[1].x;
    float4 start = mul(float4(screen.x * 2.0 - 1.0, 1.0 - screen.y * 2.0, raw, 1.0), toWorld);
    float3 origin = start.xyz / start.w;
    float3 view = normalize(origin - globals[5].xyz);
    float3 ray = reflect(view, normalize(lerp(float3(0, 1, 0), normal, 0.5)));
    if (ray.y <= 0.0)
        return 0;
    float travel = 0.5, stride = 0.5;
    [loop]
    for (int i = 0; i < 28; ++i)
    {
        stride *= 1.22;
        travel += stride;
        float4 clip = mul(float4(origin + ray * travel, 1.0), toScreen);
        if (clip.w <= 0.0)
            break;
        float3 ndc = clip.xyz / clip.w;
        float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        if (any(uv < 0.0) || any(uv > 1.0))
            break;
        float rayDepth = LinearDepth(ndc.z);
        float sceneDepth = LinearDepth(depth.SampleLevel(depthSampler, uv, 0).x);
        if (rayDepth > sceneDepth && rayDepth - sceneDepth < max(stride * 2.0, 1.0))
        {
            float2 border = saturate(min(uv, 1.0 - uv) * 12.0);
            float fade = border.x * border.y * saturate(1.0 - i / 28.0) * saturate(ray.y * 8.0);
            return float4(scene.SampleLevel(sceneSampler, uv, 0).rgb, fade);
        }
    }
    return 0;
}
#endif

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
#if WATER >= 1
    // The stock waves fade out about 100 m away and filtering flattens the ripples, so far water reads as a flat
    // sheet. Two wider octaves of the wave normals carry swell to the horizon, stronger with distance to make up for
    // the filtering. Distance also roughens the surface for the fresnel and the sun.
    float distance = length(input.view.xy);
    float2 swell = waveNormals.Sample(waveSampler, input.uv * 0.37 + waves[0].zw * 0.11).xy * 0.6 +
        waveNormals.Sample(waveSampler, input.uv * 0.13 - waves[0].zw * 0.07).xy * 0.4 +
        waveNormals.Sample(waveSampler, input.uv * 0.051 + waves[0].zw * 0.03).xy * 0.35;
    slope += swell * (1.0 - waveWeight / 0.8) * lerp(0.4, 1.0, saturate(distance / 1500.0));
    // Steeper near waves so the surface reads as moving water, easing off with distance to avoid shimmer.
    slope *= lerp(1.4, 1.0, saturate(distance / 400.0));
    // The swell the vertex shader lifts the surface by also tilts the shading normal.
    float2 swellGradient;
    Swell(input.foamUv.xy, waves[0].z, swellGradient);
    slope -= swellGradient * waves[0].x * lerp(1.0, 0.5, saturate(distance / 6000.0));
    float wakeFoam = Wake(input.foamUv.xy, slope);
    float roughness = saturate(distance / 2000.0) * 0.6;
#endif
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
#if WATER >= 1
    // Red light is absorbed first, so deep water turns blue-green and shallow water shows the bed.
    // The scattered colour runs from turquoise over sand to deep blue, at the brightness of the game's water colour.
    float3 transmit = exp2(-max(thickness, 0.0) * globals[14].w * float3(2.2, 1.0, 0.7));
    float waterLuma = dot(globals[14].xyz, kLuma);
    float3 shallow = float3(0.25, 1.1, 0.95) * waterLuma * 1.6;
    float3 deep = float3(0.15, 0.6, 1.5) * waterLuma * 0.7;
    float3 scatter = lerp(shallow, deep, saturate(thickness / 15.0));
    float3 under = lit * transmit + scatter * (1.0 - transmit);
#else
    float murk = max(1.0 - exp2(-(thickness * globals[14].w)), 0.0);
    float3 under = murk * (globals[14].xyz - lit) + lit;
#endif
    float underLuma = dot(under, kLuma);
    float2 reflectUv = normal.xy * material[1].z + (input.projected.xy / input.projected.z + float2(0.0, -0.01));
    float4 sky = reflection.Sample(reflectionSampler, reflectUv - lift);
#if WATER >= 1
    sky.xyz *= 0.9;
#else
    sky.xyz *= 0.6;
#endif
#if WATER >= 2
    float4 traced = TraceReflection(screen, input.halfway.w, normal.xzy);
    sky.xyz = lerp(sky.xyz, traced.rgb * 0.8, traced.a);
#endif
    float clear = 1.0 - sky.w;
    float skyLuma = dot(sky.xyz, kLuma);
    float3 mixed = (underLuma * under + sky.xyz * skyLuma) / (skyLuma + underLuma);
    float facing = saturate(dot(normalize(input.view).yxz, normal));
#if WATER >= 1
    // Fresnel with a softer falloff than Schlick, so the sky shows across the water and not only at the horizon.
    // Rough water at the horizon reflects less than a mirror.
    float grazing = 1.0 - facing;
    float fresnel = 0.04 + (max(1.0 - roughness * 0.5, 0.04) - 0.04) * grazing * grazing * grazing;
#else
    float fresnel = (1.0 - facing) * (1.0 - facing);
#endif
#if WATER >= 1
    // Daylight through the thin, steep wave faces turns them turquoise.
    float faces = saturate(length(slope) * 6.0) * saturate(material[2].y * 2.0);
    under += globals[14].xyz * float3(0.5, 1.4, 1.1) * faces * 0.6;
#endif
    float3 color = fresnel * (mixed - under) + under;
    float sunUp = dot(normal.xzy, material[2].xyz);
    float light = near.y * (input.blend.y * 1.6 + (saturate(sunUp * sunUp * sunUp) + 0.6) - 1.0) + 1.0;
    float nh = saturate(dot(normalize(input.halfway.xyz), normal));
    float4 foamTexel = foam.Sample(foamSampler, (normal.xy * 0.05 + input.foamUv.xy * 0.2) * 1.8);
    float logNh = log2(nh);
    float glint = exp2(logNh * material[0].w);
#if WATER >= 1
    glint += exp2(logNh * material[0].w * 6.0) * 6.0;
    // A wider glitter path where distance roughens the surface.
    glint += exp2(logNh * material[0].w * lerp(1.0, 0.25, roughness / 0.6)) * roughness * 1.5;
#endif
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
#if WATER >= 1
    // A wider band of broken foam where the water meets the shore, rocks and hulls.
    float band = saturate(1.0 - belowSurface / 1.5) * saturate(belowSurface * 4.0);
    float breakup = foam.Sample(foamSampler, input.foamUv.xy * 0.37 + waves[0].zw * 0.5).y + foamTexel.y;
    foamAmount = max(foamAmount, smoothstep(0.4, 1.2, band * breakup) * (1.0 - rim));
    // Large, slowly drifting patches break the foam lines up, and foam thins to bubbles at its edges.
    float patches = foam.Sample(foamSampler, input.foamUv.xy * 0.061 - waves[0].zw * 0.13).y;
    foamAmount *= smoothstep(0.15, 0.75, patches) * 0.85;
    foamAmount = smoothstep(0.0, 1.0, foamAmount);
    // Wake foam breaks up into bubbles where it thins.
    foamAmount = max(foamAmount, wakeFoam * smoothstep(0.1, 0.7, wakeFoam * (0.6 + breakup * 0.5)));
#endif
    float3 result = foamAmount * (foamColor - color) + color;
    result = (result - globals[13].xyz) * min(exp2(-input.foamUv.w), 1.0) + globals[13].xyz;
    Output output;
    output.color = float4(result, exp2(logNh * (material[0].w * 8.0)) * clear * material[0].x * 4.5);
    output.copy = float4(result, edge);
    return output;
}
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
// compiles the stock shader; 1 draws thinner, more visible rain streaks whose length follows the fall speed, and small
// round snowflakes.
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
#if PRECIPITATION >= 1
    float3 kind = rain ? float3(0.0, 0.035, 0.07) : float3(1.0, 0.014, 0.014);
#else
    float3 kind = rain ? float3(0.0, 0.1, 0.07) : float3(1.0, 0.01, 0.01);
#endif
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
#if PRECIPITATION >= 1
    // Rain streaks stretch with the fall speed; snowflakes stay nearly round.
    float stretch = min(travel * 30.0 / (distance * 0.3 + 1.0) + 1.0, rain ? 14.0 : 1.6) * kind.z;
#else
    float stretch = min(travel * 30.0 / (distance * 0.3 + 1.0) + 1.0, 10.0) * kind.z;
#endif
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
#if PRECIPITATION >= 1
    drop.w = ((1.0 + weather[1].w) + bits.z * 0.5) * 0.08;
#else
    drop.w = ((1.0 + weather[1].w) + bits.z * 0.5) * 0.032;
#endif
    drop.xyz = (globals[6].xyz + globals[7].xyz) * 0.25 + weather[1].xyz + 0.25;
    snow.xyz = globals[7].xyz * min(abs(globals[8].y) * 4.0, 1.0) + globals[6].xyz;
    output.color = rain ? drop : snow;
    output.uv = data.xy;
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
