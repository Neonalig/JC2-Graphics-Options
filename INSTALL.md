# Graphics Options

Install Asset Composition 0.19.0 or later and deploy the ZIP through Vortex. Open **Mods** in the main or pause menu, choose Graphics Options, pick the options, accept changes and restart JC2. Settings are saved per profile.

The mod passes the choices to JC2 as launch options at startup, the same way Steam launch options work. Options you already set in Steam's launch options win over the mod. Each option left at Game Setting, 100% or Off keeps the game's behaviour.

| Option | Launch option |
| --- | --- |
| Window Mode | `/fullscreen`, `/windowed`, or `/windowed /borderless /widthW /heightW` at the desktop resolution |
| Frame Rate Cap | `/frameratecap` |
| V-Sync | `/vsync` |
| Fullscreen Refresh Rate | `/refreshrate` |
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
| Geometric Detail | `/lodfactor` |
| Shadow Resolution | `/shadowres`. Very High also sets the cascade size to 2560 in game code |
| Point Light Specular | `/plspec` |
| Post Effects | `/posteffects` |
| Soft Light Glow | None. Replaces the light glow shaders with ones that fade against the scene depth |
| Anisotropic Filter | `/aniso` |
| Texture Shimmer Reduction | None. Adds a mip bias to every mipmapped texture sampler |
| Sharpening | None. Draws a CAS pass over the 3D scene before the HUD |
| Post Anti-Aliasing | None. Draws FXAA over the 3D scene before the HUD |
| Height Fog | None. Draws height fog over the 3D scene before the HUD |
| Sun Shafts | None. Draws sun rays over the 3D scene before the HUD |
| Volumetric Clouds | None. Draws a cloud layer over the 3D scene before the HUD and hides the flat cloud layers |
| Water | None. Replaces the sea surface shader |
| Sky | None. Replaces the sky gradient shaders |
| Precipitation | None. Replaces the rain and snow particle vertex shader |
| Texture Mips | None. Asset Composition rebuilds every texture with a short mip chain from the game archives, or from a loose texture mod over it |
| Quality Preset | None. Sets the shadow, texture, anti-aliasing and atmosphere rows together |
| Render Scale | None. Asset Composition renders the 3D scene at 50% to 200% of the window and scales it to fit |
| HUD Resolution | None. Native draws the HUD at the window resolution when Render Scale or HDR is on |
| HDR, HDR Paper White, HDR Peak Brightness, HDR Contrast, HDR Saturation, HDR Highlights | None. Asset Composition presents an HDR10 or scRGB swap chain and expands highlights |

V-Sync, Film Grain, Screen Edge Fade, Ambient Occlusion, HBAO, Geometric Detail, Shadow Resolution, Point Light Specular, Post Effects and Anisotropic Filter write the game's saved display settings. Switching back to Game Setting keeps the last applied value until you change it in the game's Display menu.

## Test

1. Enable Diagnostic Logging under Mods > Graphics Options and restart.
2. Check `JC2GraphicsOptions.log` lists the primary display, "Adding launch options" and "The game read its command line". A missing last line means the game read its options before the plugin loaded.
3. Window Mode: Borderless Window. Check the game covers the screen without borders and Alt+Tab switches instantly. Try Windowed and Fullscreen.
4. Frame Rate Cap: 30 FPS with V-Sync Off. Check the frame rate holds at 30, for example with the Steam overlay counter.
5. Field of View: 130%. Check on foot, in a car and in a plane that the view is wider and nothing clips oddly.
6. Film Grain Off and Screen Edge Fade Off. Check the grain and dark edges are gone.
7. Shadow Distance 200%. Check distant shadows reach further.
8. Ambient Occlusion On, then HBAO On and Off. Check for darkening in corners and under cars, and report anything wrong or a large frame rate drop. With Ambient Occlusion on, the log should have "Replaced the ambient occlusion shader." and, once in the world, "Ambient occlusion fades from 120 to 600 m and with fog ...". Grass and ground detail should keep their contact shadows close by, but the darkening should fade out by a few hundred metres and should not show through Height Fog or fog weather. Report AO that vanishes right next to the camera or still shows far away. Geometric Detail: Ultra, then check the log line "Adding launch options" has "/lodfactor=3" and report whether buildings, rocks, trees or grass keep detail further away than with Game Setting.
9. Max Frame Latency 1 Frame. Check mouse aiming feels at least as responsive.
10. Add `/frameratecap=45` to Steam launch options with Frame Rate Cap 60. Check the log keeps the game's frameratecap and the game holds 45.
11. Anisotropic Filter: 16x. Check the log adds `/aniso=6` and roads stay sharp into the distance.
12. Texture Shimmer Reduction: Medium. Check the log has "Hooked NvAPI device creation", "Hooked D3DX10CreateDevice", "Created NvAPI device" on NVIDIA or "Created device" on other GPUs, "Hooked sampler creation" and Sampler lines reading "bias 0.00 to 0.50". Compare shimmer on roads, rooftops, fences and grass with Off. Try High.
13. With Texture Shimmer Reduction on, check shadows, water, sky, menus, the map and text look the same as with Off. Report any Sampler line saying "rejected with the bias".
14. Sharpening: Medium. Check the log has "Subscribed to the HUD pass", "Hooked the scene passes", "Scene filter shaders ready", "Filtering a WxH back buffer before the HUD" and "Filtered the first 3D frame before the HUD". Compare detail with Off and look for halos on edges. Check the HUD, map and menus are not sharpened. Try with Anti-aliasing on in the game's menu, Windowed and Fullscreen, and change resolution in game. Report any "Scene filters are off" line.
15. Buffering: Triple Buffering with V-Sync On. Check motion stays smooth and aiming feels more responsive than Game Setting.
16. Shadow Resolution High, Point Light Specular On at night, and Post Effects Off. Check each looks as described and report anything broken.
17. Input Smoothing: 0%. Check the log adds `/inputsmoothing=0.00` and aiming, the parachute camera and grapple reel-ins react without lag. Try 200% and check they feel smoother and slower.
18. Post Anti-Aliasing: FXAA High with the game's Anti-aliasing off. Check the same log lines as Sharpening, then compare power lines, fences, palm leaves and car edges with Off. Check HUD text, the minimap and menus stay as sharp as with Off. Try FXAA Low, and both with Sharpening Medium.
19. Texture Mips: Fade Detail. Check `JC2AssetComposition.log` reports `jc2.graphics-options RoadMips=2`, publishes about 245 textures to dropzone (roads, many `gb*_dif.dds` building textures and others) and ends with "Asset deltas: N built". Look at distant buildings in a city as well as roads: they should shimmer less than with Off. Look along long asphalt and dirt roads from a car and from the air: distant roads should shimmer less and keep their colour. Try Complete and compare dirt roads with Off. Report seams or colour bands where road types meet.
20. Height Fog: Medium. Check the log has "Scene filters: ... height fog 2", "scene depth kept" in "Shader swaps installed", "Found the linear depth shader.", "Captured WxH scene depth" at the render size, the Sharpening lines, then once in the world "Drawing the atmosphere. Scene depth WxH, format 41" with a near plane under 1 m, a far plane in kilometres, a sky distance just under it and a sensible distance for whatever is at the screen centre. Before it the log should have "The atmosphere reads the camera at x, y, z with a N degree field of view." with the player's position and about 45 degrees on foot. Report both lines, and any "The atmosphere waits for ..." or "skips a camera ..." line.
21. With Height Fog on, look across a valley and out to sea from a hilltop, then from a plane at 1,000 m. Haze should build with distance, sit low over valleys and the sea and thin out above you. The far sea and far hills at the horizon line should fade into the sky's horizon colour, with no white band over a saturated blue strip of sea. The haze colour should match the horizon and warm up towards the sun at sunset. Check nearby objects, the sky, clouds and the HUD look unchanged. Report halos around trees or buildings against the sky, fog that shifts as the camera turns, or a black or white haze. The sky just above the horizon should take the same haze, so far land, far sea and sky meet in one colour with no saturated blue strip, also in rain, fog and snow. In Fog weather the water near the shore should keep its surface colour and not show the sea bed or seaweed through the fog.
22. Dive under water with Height Fog on and check the underwater view is unchanged.
23. Sun Shafts: Medium. Look towards the sun past trees, buildings and mountain edges. Rays should stream from the sun and shadows of the obstacles should show as dark gaps. Turn away from the sun and check the rays fade out. Check at night and in heavy rain that no rays appear. Try Low and High.
24. With Sun Shafts or Height Fog on, check the log repeats "Sun direction x, y, z" every 10 seconds. y should be positive in daylight and negative at night. Report a line from midday, sunset and night, and one from a rain storm with its "Precipitation" value, which should rise above 0 while it rains.
25. Height Fog: Medium in a rain storm. Check the haze is thicker than in clear weather at the same place.
26. Volumetric Clouds: Default. Check the log has "clouds 2" in "Scene filters" and the "Drawing the atmosphere" line from step 20. Look up from the ground, then fly a plane up through the layer at 1,500 to 2,700 m and above it. Clouds should drift slowly, be lit from the sun's side with grey undersides, hide the sun when they pass in front of it and hide the ground below when you fly above them. Mountains should poke through. Check cloudy weather shows about half the sky covered, clear weather only a few clouds, a rain storm turns the layer overcast and clouds are dark grey at night. Report blocky or flickering edges, clouds showing through terrain or buildings, and the frame rate with and without the layer. Try Less and More: coverage should follow the weather in both, with fewer or more clouds, and cloudy weather should show clear clouds even on Less.
27. Volumetric Clouds with Sun Shafts: check passing clouds cut the sun rays.
28. With every option at its default, check the log has "Display output is stock: render scale 100%, HDR off." and the game looks and performs as before.
29. Render Scale: 50% in Borderless Window. Check the log has "Starting the renderer at WxH, shown at WxH" with half the window size, "Created a WxH blt swap chain" at the full window size, "The game renders into a WxH back buffer", "The HUD uses a WxH depth buffer", "Drew the first HUD at display resolution" and "Presented the first frame through the display output". The 3D scene should be softer and the frame rate higher. HUD text, the minimap, the map, the PDA, menus and prompts should stay as sharp as at 100% and sit in the same places. Report any HUD element that is cut off, misplaced, blurry or missing.
30. Render Scale: 150%, then 200%. Edges, fences, power lines and foliage should be smoother than at 100%. Check the HUD is unchanged and report the frame rate.
31. With Render Scale 50%, try Windowed, Fullscreen and changing the resolution in the game's Display menu. Check the log has "Resized the swap chain to WxH for a WxH game image" with the new size and the picture fills the window. Alt+Tab out and back in Fullscreen.
32. With Render Scale 75%, turn on Sharpening Medium, Post Anti-Aliasing FXAA High and Height Fog Medium. Check "Subscribed to the HUD pass", "Filtering a WxH back buffer before the HUD" at the scaled size and that each filter still works. Report haze edges around trees against the sky.
33. HUD Resolution: Render Scale, with Render Scale 50%. The HUD should scale with the 3D scene and look softer. Check "Drew the first HUD." in the log.
34. HDR: HDR10, with Use HDR on in Windows display settings. Check the log has "Created a WxH flip swap chain, format 24", "HDR10 colour space support 0x..., set 0x00000000" and "Display colour space 12, peak N nits". Check the sun, sky, headlights, explosions and lit windows at night are brighter than the rest of the scene, mid tones and shadows look as in SDR, and HUD text is a comfortable white. Report clipped or posterised skies, colour shifts and HUD elements that glow. Then set HDR to scRGB: the log should say "format 10" and "scRGB colour space support 0x..., set 0x00000000", the picture should match HDR10, and Steam screenshots are expected to fail.
35. HDR Paper White: Match Windows by default. Move the SDR content brightness slider in Windows HDR settings and restart JC2: the HUD and mid tones should follow. Then pick 100, then 300 nits. The HUD and mid tones should get darker, then brighter. HDR Contrast 150%: shadows should deepen and highlights lift; 100% should look flatter. HDR Saturation 0%: greyscale; 150%: stronger colour. HDR Highlights 0%: sky and lights stop near paper white; 200%: they reach further towards the peak. HDR Peak Brightness: 400 nits, then 1000 nits. Highlights should dim, then brighten.
36. HDR: HDR10 with Use HDR off in Windows. The log should say "Windows HDR is off for this display". Check the picture still shows and report how it looks.
37. HDR with the Steam overlay and Asset Composition overlays such as startup toasts: check both stay readable.
38. If DXVK is installed, check HDR in the same way. The log should list the DXGI path from the game folder.
39. Shadow Resolution: Very High. Check the log has "Shadow maps 2560x2560 per cascade." Shadow edges on the ground, under cars and from palm leaves should be sharper and shimmer less than High. Report missing or offset shadows, a crash at load, or the frame rate.
40. Shadow Distance 200% with Shadow Resolution Very High: distant shadows should reach further and keep their edges.
41. Quality Preset: pick Recommended. Shadows, filtering, mips, anti-aliasing, fog, shafts and clouds rows should change. Change Height Fog and check the preset shows Custom. Pick Vanilla and check the game looks stock after restarting.
42. With the Enhanced Edition road textures deployed and Texture Mips Fade Detail, check `JC2AssetComposition.log` has "base_atlas_dif.dds mip chain rebuilt from a loose asset" and the roads keep the Enhanced Edition look up close.
43. Soft Light Glow: Soft. Check the log has "Shader swaps installed: soft light glow fades over 50% of each glow's radius", "Found the linear depth shader.", "Replaced the soft light glow vertex shader." and "Replaced the soft light glow shader." and, once in the world, "Captured WxH scene depth" once at the render size, repeated only after a resolution change. Report any "draws at another size" line. Stand near red alarm lights and lamps on walls: the glow should keep the size and brightness it has with Off and fade out where it meets the wall and ledge instead of ending in a hard line. Try Softer: the fade should be wider, the brightness the same. Check glows in water reflections, through windows and at a distance still show, and report any glow that vanishes or flickers.
44. Water: Enhanced. Check the log has "water 1" in the "Shader swaps installed" line, "Replaced the water shader." and "Replaced the water vertex shader." once, and once in the world "Started drawing the sea: wind N m/s ..., significant wave height N m, storm N, rain N, snow N", repeated every 30 s as "Drawing the sea". Then check, comparing with Vanilla at the same spots:
    - Open sea from a boat in clear weather: long, slow swell with shorter waves on top, moving in one general direction and never resetting. Boats should ride the surface without sinking into it.
    - Beach: waves shrink and steepen as they reach the shore. White surf sits on the waterline with no dark gap between foam and sand, broken into lace rather than an even band, with fronts that run up the beach and back. Shallows are clear turquoise over sand, deep blue further out.
    - River: ripples and foam streaks travel along the channel, with no swell rolling across it. Wide rivers should be green-brown right up to the camera, with no sea-blue patch or boundary when looking down at them. Report rivers that flow uphill or across.
    - Rain storm: within about 20 s the sea turns rougher and greyer with clumps of whitecaps, more of them further from shore; rain draws expanding rings on the surface. Report the "Drawing the sea" line from a storm and from clear weather.
    - From a boat or a hill, the sea should show no repeating pattern or parallel lines, whitecaps should break in clumps, not along every crest, and distant sun glints should form a soft path rather than bright streaks.
    - Rivers should look green-brown and murky with depth, not pool-blue, with faint light patterns only in the clearest shallows.
    - Looking down into clear shallows, rocks and the sea bed should show through, bending with the waves and fading into dark blue-green as the water deepens.
    - Report waves that jump, flicker or move far too fast, cracks in the far sea, water flooding the beach, waves on lakes or ponds, and any change under water.
45. Water: Enhanced + Reflections. Near a boat, a pier or a cliff the water should reflect them at shallow viewing angles. Pan the camera: reflections should fade out at the screen edges rather than cut. Report the frame rate against Enhanced.
46. Sky: Enhanced. Check the log has "sky 1", "Replaced the sky vertex shader.", "Drawing the sky with the enhanced sky shader." and, once in the world, "The sky reads the sun at x, y, z" with y above 0 by day. The sky near the sun should be brighter and paler and the opposite sky deeper blue. Higher in the sky towards a low sun it should turn warmer. Look along the sea horizon from the beach, from 500 m and from a plane at 2,000 m: the sky should meet the sea and the distance haze without a white band or a blue band, and with HDR on the sky near the horizon should not glow brighter than the HUD. Check the sun, moon and stars still show and night looks as Vanilla. Then try Physical and report how its colours compare.
47. Volumetric Clouds: Default. Check the log has "flat cloud layers hidden", "Replaced the soft cloud layer shader." and "Replaced the cirrus cloud layer shader.". Only the volumetric clouds should show in the sky, whiter and softer than in 0.9. Report any flat clouds left, clouds that look grey or dark against the sky, and how they compare with the game's own clouds with the setting Off. Clouds should have soft, billowing edges with wisps at the base, bright rims towards the sun and darker undersides, with no stripes or dot patterns. Trees and hills in front of clouds should have no bright or white outline, and the sky beside them should keep its clouds.
48. Quality Preset: Recommended should also set Water Enhanced and Sky Enhanced; Extreme sets Water Enhanced + Reflections. Both also set Precipitation Enhanced.
48a. Precipitation: Enhanced. Check the log has "precipitation 1" in both the "Shader swaps installed" and "Scene filters" lines, "Replaced the precipitation vertex shader." once, and in rain "Started drawing the enhanced precipitation: rain N, snow N, dust N, wind N m/s; N rain drops, ..." repeated every 30 s as "Drawing precipitation". Then check:
    - Rain: none of the game's own streaks remain. Drops are thin, lit by the sky, brighter towards the sun, and lean with the wind. Splashes show as small soft rings that spread and fade on flat ground and roofs near you. Further out, faint rain sheets fall in front of the hills. Rain should not draw under roofs you stand beneath when looking down, nor under water.
    - Driving or flying fast stretches the drops into longer streaks; standing still they stay short.
    - Snow: flakes drift and sway slowly; flakes right in front of the camera are large and soft.
    - Sandstorm, with a weather mod sending dust: fine sand-coloured motes and faint blowing streaks rush along the wind, with drifting dust wisps further out. Report anything grey or white.
    - Report drops that float in place, pop in and out at a fixed distance, show through walls, or a large frame rate drop in heavy rain.
    - Wet ground: after about 45 s of heavy rain, flat ground, roads and roofs within 200 m turn darker and glossy, mirroring buildings, cars and the sky at low angles, with patchy puddle-like areas. The "wet ground" value in the log rises towards 1 in rain and falls back over about 3 minutes once it stops. Walls and the sea should not change. Report wet patches floating in the air, sharp edges where the wetness ends, or reflections that slide when turning.
48b. Bounce Light: Low, then High. Check the log has "bounce light 1" or "2" in the "Scene filters" line. Shaded ground next to sunlit sand, grass or walls should pick up a little of their colour, strongest close by and gone by about 300 m; the sky should not change. Report halos around objects, flicker when turning, washed-out shadows, or a large frame rate drop.
48d. Cloud Shadows, Sky Ambient and Weather Grade, with Volumetric Clouds on. Check the "Scene filters" line ends "cloud shadows 1, sky ambient 1, weather grade 1" and the log has "Started drawing cloud shadows 1, sky ambient 1, weather grade 1; rain ..., snow ..., dust ..., cloud coverage ...", then "Drawing cloud shadows ..." every 30 s.
    - Fly high on a clear day with broken clouds: soft dark patches should sit on the ground and sea under the clouds and drift with them. They should grow as rain sets in.
    - Shaded slopes and building sides should look slightly blue at noon and warm at dusk, not grey.
    - In a rain storm the picture should turn teal and muted over about 20 s, and recover when it clears.
    - In a sandstorm the haze should look pale and dusty, not strong orange. Over sunny desert sand the picture should be slightly brighter and warmer.
    - Report shadows that slide against the clouds, shadows inside buildings or tunnels, colour flicker when turning the camera, or a large frame rate drop.
48c. Wakes, with Water Enhanced. Check the log has "Wake tracking nothing." on land, "Wake tracking Rico in the water at x, y, z." when swimming or on the Hoverboard over the sea, and "Wake tracking Rico's boat at x, y, z." in a boat. Drive a boat fast and look back: a foam trail and two spreading arms with ripples should follow it and fade over about 4 s, with a foam ring at the bow that grows with speed. Swimming should leave a thin trail. Standing still should leave none. Report a wake that is offset from the hull, that appears on land or behind a car on a beach, or that jumps or flickers.
49a. With a weather mod sending the atmosphere, let it hand the weather back to the game. Cloud coverage, fog, haze, rain and wind should drift to the game's own over about 20 s instead of jumping in one frame. During a weather tour each step should change at once, with "Another mod set the atmosphere to show at once." in the log.
49. With a weather mod that uses the atmosphere interface, check the log has "Another mod set the atmosphere" once with its values, including the fog height, and that fog, cloud coverage and sky haze follow the weather. In fog weather with Height Fog on, the fog should lie thick and low over the sea and valleys and thin out on hilltops. In a sandstorm the whole sky and the haze should turn dusty, with clouds only lightly tinted. In fog weather the fog should be the weather's grey, not blue.
