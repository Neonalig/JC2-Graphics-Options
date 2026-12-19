# Graphics Options

Install Asset Composition 0.11.0 or later and deploy the ZIP through Vortex. Open **Mods** in the main or pause menu, choose Graphics Options, pick the options, accept changes and restart JC2. Settings are saved per profile.

The mod passes the choices to JC2 as launch options at startup, the same way Steam launch options work. Options you already set in Steam's launch options win over the mod. Each option left at Game Setting, 100% or Off keeps the game's behaviour.

| Option | Launch option |
| --- | --- |
| Window Mode | `/fullscreen`, `/windowed`, or `/windowed /borderless /widthW /heightW` at the desktop resolution |
| Frame Rate Limit | `/frameratecap` |
| V-Sync | `/vsync` |
| Refresh Rate | `/refreshrate` |
| Max Frame Latency | `/dxframelatency` |
| Graphics Card | `/dxadapter` |
| Field of View | `/fovfactor` |
| Input Smoothing | `/inputsmoothing` |
| Film Grain | `/filmgrain` |
| Screen Edge Fade | `/edgefade` |
| Shadow Distance | `/shadowcull` |
| Buffering | `/dxbuffers` |
| Ambient Occlusion | `/ssao` |
| HBAO | `/hbao` |
| High-Res Shadows | `/shadowres` |
| Point Light Specular | `/plspec` |
| Post Effects | `/posteffects` |
| Anisotropic Filter | `/aniso` |
| Texture Shimmer Reduction | None. Adds a mip bias to every mipmapped texture sampler |
| Sharpening | None. Draws a CAS pass over the 3D scene before the HUD |
| Post Anti-Aliasing | None. Draws FXAA over the 3D scene before the HUD |
| Height Fog | None. Draws height fog over the 3D scene before the HUD |
| Sun Shafts | None. Draws sun rays over the 3D scene before the HUD |
| Volumetric Clouds | None. Draws a cloud layer over the 3D scene before the HUD |
| Road Texture Mips | None. Asset Composition rebuilds the road textures from the game archives |

V-Sync, Film Grain, Screen Edge Fade, Ambient Occlusion, HBAO, High-Res Shadows, Point Light Specular, Post Effects and Anisotropic Filter write the game's saved display settings. Switching back to Game Setting keeps the last applied value until you change it in the game's Display menu.

## Test

1. Enable Diagnostic Logging under Mods > Graphics Options and restart.
2. Check `JC2GraphicsOptions.log` lists the primary display, "Adding launch options" and "The game read its command line". A missing last line means the game read its options before the plugin loaded.
3. Window Mode: Borderless Window. Check the game covers the screen without borders and Alt+Tab switches instantly. Try Windowed and Fullscreen.
4. Frame Rate Limit: 30 FPS with V-Sync Off. Check the frame rate holds at 30, for example with the Steam overlay counter.
5. Field of View: 130%. Check on foot, in a car and in a plane that the view is wider and nothing clips oddly.
6. Film Grain Off and Screen Edge Fade Off. Check the grain and dark edges are gone.
7. Shadow Distance 200%. Check distant shadows reach further.
8. Ambient Occlusion On, then HBAO On and Off. Check for darkening in corners and under cars, and report anything wrong or a large frame rate drop.
9. Max Frame Latency 1 Frame. Check mouse aiming feels at least as responsive.
10. Add `/frameratecap=45` to Steam launch options with Frame Rate Limit 60. Check the log keeps the game's frameratecap and the game holds 45.
11. Anisotropic Filter: 16x. Check the log adds `/aniso=6` and roads stay sharp into the distance.
12. Texture Shimmer Reduction: Medium. Check the log has "Hooked D3DX10CreateDevice", "Created device", "Hooked sampler creation" and Sampler lines reading "bias 0.00 to 0.50". Compare shimmer on roads, rooftops, fences and grass with Off. Try High.
13. With Texture Shimmer Reduction on, check shadows, water, sky, menus, the map and text look the same as with Off. Report any Sampler line saying "rejected with the bias".
14. Sharpening: Medium. Check the log has "Hooked the scene passes", "Hooked the HUD pass", "Scene filter shaders ready", "Filtering a WxH back buffer before the HUD" and "Filtered the first 3D frame before the HUD". Compare detail with Off and look for halos on edges. Check the HUD, map and menus are not sharpened. Try with Anti-aliasing on in the game's menu, Windowed and Fullscreen, and change resolution in game. Report any "Scene filters are off" line.
15. Buffering: Triple Buffering with V-Sync On. Check motion stays smooth and aiming feels more responsive than Game Setting.
16. High-Res Shadows On, Point Light Specular On at night, and Post Effects Off. Check each looks as described and report anything broken.
17. Input Smoothing: 0%. Check the log adds `/inputsmoothing=0.00` and aiming, the parachute camera and grapple reel-ins react without lag. Try 200% and check they feel smoother and slower.
18. Post Anti-Aliasing: FXAA High with the game's Anti-aliasing off. Check the same log lines as Sharpening, then compare power lines, fences, palm leaves and car edges with Off. Check HUD text, the minimap and menus stay as sharp as with Off. Try FXAA Low, and both with Sharpening Medium.
19. Road Texture Mips: Fade Detail. Check `JC2AssetComposition.log` reports `jc2.graphics-options RoadMips=2` and publishes `base_atlas_dif.dds`, `base_dirtroad_atlas_dif.dds` and `detail_asphalt_dif.dds` to dropzone. Look along long asphalt and dirt roads from a car and from the air: distant roads should shimmer less and keep their colour. Try Complete and compare dirt roads with Off. Report seams or colour bands where road types meet.
20. Height Fog: Medium. Check the log has "Scene filters: ... height fog 2", the Sharpening lines, then "Depth copy WxH, format 41, 1 samples" with a near plane under 1 m, a far plane in kilometres and a sensible distance for whatever is at the screen centre. Report the line.
21. With Height Fog on, look across a valley and out to sea from a hilltop, then from a plane at 1,000 m. Haze should build with distance, sit low over valleys and the sea and thin out above you. The haze colour should match the horizon and warm up towards the sun at sunset. Check nearby objects, the sky, clouds and the HUD look unchanged. Report halos around trees or buildings against the sky, fog that shifts as the camera turns, or a black or white haze.
22. Dive under water with Height Fog on and check the underwater view is unchanged.
23. Sun Shafts: Medium. Look towards the sun past trees, buildings and mountain edges. Rays should stream from the sun and shadows of the obstacles should show as dark gaps. Turn away from the sun and check the rays fade out. Check at night and in heavy rain that no rays appear. Try Low and High.
24. With Sun Shafts or Height Fog on, check the log repeats "Sun direction x, y, z" every 10 seconds. y should be positive in daylight and negative at night. Report a line from midday, sunset and night, and one from a rain storm with its "Precipitation" value, which should rise above 0 while it rains.
25. Height Fog: Medium in a rain storm. Check the haze is thicker than in clear weather at the same place.
26. Volumetric Clouds: Broken. Check the log has "clouds 2" in "Scene filters". Look up from the ground, then fly a plane up through the layer at 1,500 to 2,700 m and above it. Clouds should drift slowly, be lit from the sun's side with grey undersides, hide the sun when they pass in front of it and hide the ground below when you fly above them. Mountains should poke through. Check a rain storm turns the layer overcast and that clouds are dark grey at night. Report blocky or flickering edges, clouds showing through terrain or buildings, and the frame rate with and without the layer. Try Scattered and Overcast.
27. Volumetric Clouds with Sun Shafts: check passing clouds cut the sun rays.
