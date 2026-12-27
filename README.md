# Graphics Options

![Graphics Options](artwork/cover.png)

Borderless window, render scale, HDR, frame rate limit, field of view, anisotropic filtering, texture shimmer reduction, sharpening, FXAA, SMAA or TAA before the HUD, the game's MSAA sample count, brightness and gamma, height fog, sun shafts, volumetric clouds, enhanced water and sky, distant grass, distant night lights, far traffic from Living Panau, LOD distance beyond Ultra, terrain mesh distance, road anti-tiling, soft light glow, texture mips, quality presets, input smoothing, ambient occlusion and other display options from JC2's launch options, set in the in-game Mods menu.

[Installation and testing](INSTALL.md)

## Build

From the JC2 workspace, run `& './Vortex Extension/build-fomods.ps1' -Project 'Graphics Options'`. Packages go in `releases/`. Staging indexes textures from Steam or `JC2_GAME_PATH`. Asset Composition 0.28.0 or later builds and caches mip levels from the installed game at startup.

The Parity test reads `DX10_Shaders_F.shader_bundle` from the same game folder and checks on WARP that the HLSL in `src/ShaderSources.h` matches the game's water, sky and light glow shaders over random inputs. The Smoke test also checks that Height Fog blends the far sea into the sky's horizon colour. The Parity test checks that the enhanced sky meets the horizon without a step at several camera heights and that enhanced water keeps wave detail far away. The game's shaders are never copied into the repository.

## Atmosphere interface

Other mods, such as a weather mod, can set the atmosphere at runtime. Include `include/GraphicsOptionsAtmosphere.h` and look the export up:

```cpp
auto set = reinterpret_cast<GraphicsOptionsSetAtmosphereFn>(
    GetProcAddress(GetModuleHandleW(L"GraphicsOptions.asi"), GRAPHICS_OPTIONS_SET_ATMOSPHERE));
GraphicsOptionsAtmosphereV2 fog{sizeof(fog), 20.0f, {0.74f, 0.76f, 0.78f}, 0.7f, 0.5f, 1.5f, 0.3f};
if (set)
    set(reinterpret_cast<const GraphicsOptionsAtmosphereV1*>(&fog));
```

| Field | Effect | Stock |
| --- | --- | --- |
| `fogDensity` | Multiplies the Height Fog density, 0 to 50. | 1 |
| `fogHeight` | V2 only. Multiplies the Height Fog scale height, 0.05 to 10. Below 1 the fog settles low over the sea and valleys. | 1 |
| `fogColor`, `fogColorWeight` | Haze colour, linear RGB 0 to 1, and how much of it to use, 0 to 1. At weight 1 the Height Fog and its horizon blend use `fogColor`, no brighter than 1.2 times the horizon, instead of the sky's horizon colour, the enhanced sky dome takes its hue at the dome's own brightness (fully at the horizon, 80% overhead), and the volumetric cloud ambient takes 15% of the weight. Lower weights blend towards the stock colours. | weight 0 |
| `cloudCoverage` | Volumetric cloud base coverage, 0 to 1, before the Volumetric Clouds setting scales it. 0 is a clear sky and 0.5 covers about half of it at Default. Negative follows the game's rain. | -1 |
| `haze` | Multiplies the haze of the Enhanced and Physical Sky, 0 to 10. | 1 |
| `precipitation` | V3 only. Rain, snow or dust intensity, 0 to 1. Roughens the Enhanced water and draws rain rings. Negative follows the game. | -1 |
| `snowShare`, `dustShare` | V3 only. Share of `precipitation` falling as snow and as blowing sand, 0 to 1; the rest is rain. | 0 |
| `windSpeed` | V3 only. Wind at 10 m in m/s, 0 to 40. Sets the Enhanced water's wave height and whitecaps: 5 is a light breeze, 15 a storm. Negative derives it from the rain. | -1 |
| `windDirection` | V3 only. Direction the wind blows towards, world x and z. The sea turns to it over about 20 s. | 0.8, 0.6 |

`set(nullptr)` restores the stock values. `GraphicsOptionsAtmosphereV1`, `V2` and `V3` stay accepted; V3 needs 0.12.0 and V4 0.12.3.

The drawn atmosphere eases to each new call's values over about 20 s, including a switch between a sent value and a negative one that follows the game, and `set(nullptr)`. `GraphicsOptionsAtmosphereV4` adds `flags`: `GRAPHICS_OPTIONS_ATMOSPHERE_INSTANT` shows the values on the next frame, for a scene load or a tour step. The call is thread safe and returns 0 when `size` matches no version. Values only change features the player has turned on.

## Tools

- `tools/Build-TextureMips.py` stages texture names, archive references, hashes and fade settings. `--self-test` checks recipe selection without the game.
- `tools/Inspect-Executable.py` disassembles JustCause2.exe and finds vtables by RTTI name, for locating render hooks.

## Importing JC3 Water Textures

`importer/` builds a water texture pack from your own Just Cause 3 install. JC3 art is never shipped; the generated ZIP stays on your machine.

1. Run `importer/Build-ImporterZip.ps1` to make `releases/JC2-Graphics-Options-JC3-Water-Importer-<version>.zip`, or use a released copy.
2. Extract it and double-click `Import Water Textures.cmd`. It finds JC3 through Steam or asks for the folder.
3. Install the generated `JC2-Graphics-Options-JC3-Water-Textures-<version>.zip` with Vortex. It adds `AssetComposition/GraphicsOptions/WaterTextures/JC3/`.

| Pack file | JC3 source |
| --- | --- |
| `normal_detail_a.dds` | `textures/water/water_bump.ddsc` RG |
| `caustics.dds` | `textures/water/water_bump.ddsc` alpha |
| `foam.dds` | `textures/water/foam_merge.ddsc` green |
| `foam_shore.dds` | `textures/water/wave_dif.ddsc`, linear |
| `noise.dds` | `textures/noise/noise_perlin_dif.ddsc` red, linear |
| `rain_ripples.dds` | `textures/ripple_alpha_mpm.ddsc`, remapped to direction, time and falloff |
| `foam_body.dds` | `textures/water/foam_merge.ddsc` red |
| `shore_wave_mask.dds` | `textures/water/wave_mask.ddsc`, linear |
| `foam_detail.dds` | `textures/water/wave_foam_dif.ddsc`, linear |
| `underwater_rays.dds` | `textures/water/water_godrays_dif.ddsc`, linear |

JC3 has no second water normal, so the pack has no `normal_detail_b.dds`. Each source is checked against a SHA-256 of the verified file.

Water Textures in the Mods menu picks the pack, and switches without a restart. A newly installed pack is selected automatically, and removing the selected pack returns to Base. Base, the default, uses the textures Graphics Options ships, generated by `textures/Build-WaterTextures.py`. A file a pack lacks, such as the JC3 pack's `normal_detail_b.dds`, comes from Base. Pack folders follow `AssetComposition/GraphicsOptions/WaterTextures/<PackId>/` with a `pack.json`; the water shader reads all eleven files above.
