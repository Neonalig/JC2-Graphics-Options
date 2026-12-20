# Graphics Options

![Graphics Options](artwork/cover.png)

Borderless window, render scale, HDR, frame rate limit, field of view, anisotropic filtering, texture shimmer reduction, sharpening, FXAA before the HUD, height fog, sun shafts, volumetric clouds, soft light glow, texture mips, quality presets, larger shadow maps, input smoothing, ambient occlusion and other display options from JC2's launch options, set in the in-game Mods menu.

[Installation and testing](INSTALL.md)

## Build

From the JC2 workspace, run `& './Vortex Extension/build-fomods.ps1' -Project 'Graphics Options'`. Packages go in `releases/`. Staging builds the Texture Mips deltas from the Steam installation, or from `JC2_GAME_PATH` when set.

## Tools

- `tools/Build-TextureMips.py` stages a delta for every texture whose mip chain stops short. `--self-test` checks the mip maths without the game.
- `tools/Inspect-Executable.py` disassembles JustCause2.exe and finds vtables by RTTI name, for locating render hooks.
