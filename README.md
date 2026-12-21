# WaterDemo — Interactive Beach for New Nintendo 3DS

WaterDemo is a real-time graphics demo for the New Nintendo 3DS. Walk from the dunes into the surf, jump into a wave, or bring in a tropical storm. The same beach changes with the time of day, the weather, and the paths you take through sand and water.

For a deep technical dive into the rendering pipeline, PICA200 shaders, hardware workarounds, and reusable code patterns, see [TECHNICAL_REFERENCE.md](TECHNICAL_REFERENCE.md).

![WaterDemo in Azahar: the character stands between two palms on a sunny beach, facing the ocean and distant islands.](beach.png)

*Top screen captured in Azahar at 400 × 240. The FPS reading is from the emulator.*

## Run the demo

- **New Nintendo 3DS:** Copy `WaterDemo.3dsx` to `sdmc:/3ds/WaterDemo/WaterDemo.3dsx` and launch it from the Homebrew Launcher.
- **Azahar:** Open `WaterDemo.3dsx` directly. Map the Circle Pad and C-Stick separately so you can move and look around independently. Leave the default cloud renderer enabled.

The top-left counter shows the average frame rate over roughly half a second. The lower screen lists the controls and current settings. Tap either half once to change its water setting. Press **START** to exit.

The demo requests New 3DS CPU speedup on startup. To compare performance on hardware, keep the same camera angle, weather and lighting, and let the counter settle after each change.

## Scene features

| Feature | What to look for |
|---|---|
| Beach and islands | Dunes slope into shallow sandbars. Palms, rocks, driftwood, starfish, and a striped umbrella line the shore. Gulls fly overhead. |
| Animated character | A barefoot beachgoer in a straw hat, linen shirt, and teal shorts. Movement is camera-relative with smooth acceleration, turning, and air momentum. The character bobs with the waves in deeper water. |
| Campfire | Flickering flames light the beach. The stone ring and logs cast soft shadows, and the character casts a moving shadow away from the fire. Rain lowers the flames, and gusts carry sparks sideways. |
| Footprints | Walking leaves alternating prints. Landing on sand leaves a pair. Prints fade over time, and the surf washes them away near the waterline. |
| Ocean surface | Three overlapping Gerstner waves flatten in shallow water. Sun-facing slopes and turquoise crests stand out against darker troughs. Short ripples break up the highlights between swells. |
| Water highlights | Two specular curves combine bright pinpoints with a broader sheen in the same water draw. Both follow the color of the sun or moon. |
| Ambient occlusion | Vertex colors approximate contact shading around rocks, palm roots, and the fire ring, as well as under the hat brim and clothing edges. |
| Haze and glow | Clear-air haze blends distant objects toward the horizon color and thickens in rain. Small additive halos soften the sun, moon, fire, and lightning. |
| Shoreline detail | Two moving patterns simulate sunlight focused on the seabed (caustics). Sand grain stays fixed to the beach and softens as the sand gets wet. |
| Backlighting | Look toward the sun to see a turquoise glow through wave crests. Sunlit faces along the character's silhouette catch a narrow rim of light as you orbit the camera. |
| Foam and spray | The bow wave grows with speed and immersion. A V-shaped foam trail follows turns, spreads outward, and fades over about two seconds. Landing sends out rings and droplets. |
| Reflections and shadows | The water reflects the character, beach objects, and lightning. Moving shadows from the character, gulls, palms, and clouds cross the sand and waves. |
| Day and night | The demo starts at 10:00. A full day takes five real minutes. Warm evening light gives way to moonlight and stars, and shadows change direction at twilight. |
| Clouds | Procedural cloud groups drift, change shape, and cast soft shadows. You can generate a different sky without changing the time or weather. |
| Rain and puddles | Rain brings mist and softer light. Drops splash on the beach, sea, and umbrella. Puddles reflect nearby objects and ripple under raindrops. The sand stays wet after the sky clears. |
| Tropical storms | Gusts bend palms, scatter leaves, and drive the rain sideways. Waves grow taller and develop whitecaps. Forked lightning briefly changes the direction of the shadows. |
| Weather audio | When NDSP is available, the demo generates stereo rain, wind, and thunder. Thunder follows the flash with a delay based on the strike distance. |

## Controls

| Input | Action |
|---|---|
| Circle Pad | Move relative to the camera. Stick tilt controls speed. |
| C-Stick | Orbit the character and tilt the camera. |
| L / R | Zoom in / out. |
| A | Jump. Hold for a higher jump. A press just before landing is buffered. |
| X | Advance the lighting clock by one hour without skipping the wave animation. |
| Y | Toggle dynamic shadows, including cloud shadows. |
| B | Show or hide clouds and their shadows. |
| D-Pad Up | Toggle rain. During a storm, switch to ordinary rain. |
| D-Pad Left | Start a storm or return to the previous weather. |
| D-Pad Down | Generate a new cloud layout. |
| D-Pad Right | Switch between puddles and a softer wet-sand effect. |
| ZL | Switch the campfire's point light on or off. When off, the character uses the uniform warm tint instead. |
| ZR | Toggle caustics, sand grain, crest backlighting, and character rim lighting together. Enabled by default. |
| Touch screen, left half | Toggle PICA200 procedural ripples on the water and ridges in the sand. Keep **ZR** detail enabled to see the sand pattern. |
| Touch screen, right half | Compare angle-dependent water reflections with a fixed reflection blend. |
| SELECT | Switch between standard clouds and the experimental PICA200 Gas renderer on hardware. |
| START | Exit. |

![Close-up of the beachgoer in Azahar](character.png)

## Six things to try

1. **Follow the waterline.** Hold **L** to zoom in and tilt the camera down. Walk along the wet sand, then jump into the shallows with **A**. Look back to see where footprints give way to foam and ripples.
2. **Compare reflections.** Lower the camera until you are looking across the waves toward the palms. Touch the right half of the top screen, then tilt the camera down and compare again. The default reflection becomes stronger at shallow viewing angles.
3. **Watch a storm pass.** Face the ocean and press **D-Pad Left**. Give the wind a few seconds to build. After a lightning strike, press **D-Pad Left** again. While the beach is still wet, press **D-Pad Right** to compare the two wet-sand modes.
4. **Inspect the shallows.** In daylight, stand at the waterline and tilt the camera down. Press **ZR** to compare the moving light patterns underwater and the texture of the dry beach. Keep the camera still to compare FPS.
5. **Walk up to the fire.** Press **X** repeatedly until nightfall. Circle the fire just outside the stone ring. The shadow on the sand swings away from the flames independently of the moon shadow. Press **Y** to compare. Press **ZL** to switch the character's point light off and compare both the tint and the frame rate.
6. **Watch the wake.** Tilt the camera down and swim out past the sandbars. Turn slowly, then stop. The foam keeps spreading along the old path as the bow wave settles.

![Sunlit shallows and sand grain at the waterline in Azahar](shore.png)
![Wake in deep water](wake.png)
![Foam following a turn](turn.png)
![Campfire illuminating the beach at night in Azahar](campfire.png)
![Sunset glow and reflections looking along the waterline in Azahar](sunset.png)

## Rendering notes

WaterDemo uses **C**, **libctru**, and **citro3d** with PICA200 vertex shaders. The scene uses three main rendering stages:

1. **Shadows:** A 512 × 512 shadow map follows the character. Clouds use a separate 128 × 128 map that tracks how much light reaches the ground. The campfire projects the animated legs onto a 128 × 128 ground-light mask with precomputed shadows from the rocks and logs. This only reduces firelight, preserving the moonlit sand underneath.
2. **Main view:** The renderer draws the sky, beach, character, and ocean, then overlays spray, rain, and the FPS counter. The ocean uses a 96 × 96 grid of cells, with more detail near the shallows. The character and foam sample the wave height on the CPU.
3. **Reflection:** A mirrored camera renders into a 128 × 256 target for the next frame. A clip plane excludes geometry below sea level. The water and puddles share this image, so reflections can lag by one frame and appear offset on slopes. The sky color is calculated separately, and particles are omitted from this pass.

**Procedural textures:** PICA200 texture unit 3 distorts a coordinate with hardware noise and looks up a color along a curve. The sea and beach share a 256-entry color table, with 128 entries per surface. The ocean pattern moves across the normal map while the sand ridges stay anchored to the ground. Both run in existing draws and are enabled at startup.

**Lighting modes:** The character shader transforms skinned face normals into view-space quaternions. A flickering point light uses these normals and a distance falloff table to shade individual facets. The ground and props still use the projected light masks. Press **ZL** to switch the character point light off and use the simpler vertex-color path with a uniform warm tint instead.

## Build from source

Use a devkitPro environment with devkitARM, libctru, citro3d, `picasso`, `3dsxtool`, and GNU Make. From the repository root, with `DEVKITPRO` set to your installation directory:

```sh
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"
make clean
make
```

The build produces `WaterDemo.3dsx` in the repository root. Start with [`source/main.c`](source/main.c) for the frame loop, [`source/water.c`](source/water.c) for the ocean renderer, and [`source/water.v.pica`](source/water.v.pica) for wave displacement and shading. The [shoreline shader](source/shore.v.pica) uses one extra draw over a strip of terrain. It samples a single mipmapped 128 × 128 texture at three sets of coordinates: one fixed for grain and two drifting for caustics.

[Technical reference (rendering pipeline, shaders, PICA200 workarounds and reusable code)](TECHNICAL_REFERENCE.md)

[Archived technical notes in Russian](README.ru.md)
