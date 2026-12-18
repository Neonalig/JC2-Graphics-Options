# Graphics Options

Install Asset Composition 0.9.8 or later and deploy the ZIP through Vortex. Open **Mods** in the main or pause menu, choose Graphics Options, pick the options, accept changes and restart JC2. Settings are saved per profile.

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
| Film Grain | `/filmgrain` |
| Screen Edge Fade | `/edgefade` |
| Shadow Distance | `/shadowcull` |
| HBAO | `/hbao` |

V-Sync, Film Grain, Screen Edge Fade and HBAO write the game's saved display settings. Switching back to Game Setting keeps the last applied value until you change it in the game's Display menu.

## Test

1. Enable Diagnostic Logging under Mods > Graphics Options and restart.
2. Check `JC2GraphicsOptions.log` lists the primary display, "Adding launch options" and "The game read its command line". A missing last line means the game read its options before the plugin loaded.
3. Window Mode: Borderless Window. Check the game covers the screen without borders and Alt+Tab switches instantly. Try Windowed and Fullscreen.
4. Frame Rate Limit: 30 FPS with V-Sync Off. Check the frame rate holds at 30, for example with the Steam overlay counter.
5. Field of View: 130%. Check on foot, in a car and in a plane that the view is wider and nothing clips oddly.
6. Film Grain Off and Screen Edge Fade Off. Check the grain and dark edges are gone.
7. Shadow Distance 200%. Check distant shadows reach further.
8. HBAO On. Check how it looks and report anything wrong.
9. Max Frame Latency 1 Frame. Check mouse aiming feels at least as responsive.
10. Add `/frameratecap=45` to Steam launch options with Frame Rate Limit 60. Check the log keeps the game's frameratecap and the game holds 45.
11. Disable the mod, restart and check the log reports disabled and the game uses its own settings.
