# WaterDemo — Interactive Beach for New Nintendo 3DS

WaterDemo is a real-time graphics demo for the New Nintendo 3DS. Walk from the dunes into the surf, jump into a wave, or bring in a tropical storm. The same beach changes with the time of day, the weather, and the paths you take through sand and water.

![WaterDemo in Azahar: the character stands between two palms on a sunny beach, facing the ocean and distant islands.](beach.png)

*Top screen captured in Azahar at 400 × 240. The FPS reading is from the emulator.*

## Run the demo

- **New Nintendo 3DS:** Copy `WaterDemo.3dsx` to `sdmc:/3ds/WaterDemo/WaterDemo.3dsx` and launch it from the Homebrew Launcher.
- **Azahar:** Open `WaterDemo.3dsx` directly. Map the Circle Pad and C-Stick separately so you can move and look around independently. Leave the default cloud renderer enabled.

The top-left counter shows the average frame rate over roughly half a second. Press **START** to exit.

## Scene features

| Feature | What to look for |
|---|---|
| Beach and islands | Dunes slope into shallow sandbars. Palms, rocks, driftwood, starfish, a striped umbrella, and a beach towel line the shore. Gulls fly overhead. |
| Animated character | The character turns toward the direction of travel, follows the terrain, and rises and falls with the waves in deeper water. |
| Footprints | Walking leaves alternating prints. Landing on sand leaves a pair. Prints fade over time, and the surf washes them away near the waterline. |
| Ocean surface | Three overlapping Gerstner waves flatten in shallow water. Depth affects color and transparency, while the viewing angle changes how much of the scene the water reflects. |
| Foam and spray | Moving through water leaves a foamy wake. Landing sends out expanding rings and airborne droplets. A separate band of foam follows the shoreline. |
| Reflections and shadows | The water reflects the character, beach objects, and lightning. Moving shadows from the character, gulls, palms, and clouds cross the sand and waves. |
| Day and night | The demo starts at 10:00. A full day takes five real minutes. Warm evening light gives way to moonlight and stars, and shadows change direction at twilight. |
| Clouds | Procedural cloud groups drift, change shape, and cast soft shadows. You can generate a different sky without changing the time or weather. |
| Rain and puddles | Rain brings mist and softer light. Drops splash on the beach, sea, and umbrella. Puddles reflect nearby objects and ripple under raindrops. The sand stays wet after the sky clears. |
| Tropical storms | Gusts bend palms, scatter leaves, and drive the rain sideways. Waves grow taller and develop whitecaps. Forked lightning briefly changes the direction of the shadows. |
| Weather audio | When NDSP is available, the demo generates stereo rain, wind, and thunder. Thunder follows the flash with a delay based on the strike distance. |

## Controls

| Input | Action |
|---|---|
| Circle Pad | Move along the world's axes. Rotating the camera does not change movement direction. |
| C-Stick | Orbit the character and tilt the camera. |
| L / R | Zoom in / out. |
| A | Jump. |
| X | Advance the lighting clock by one hour without skipping the wave animation. |
| Y | Toggle dynamic shadows, including cloud shadows. |
| B | Show or hide clouds and their shadows. |
| D-Pad Up | Toggle rain. During a storm, switch to ordinary rain. |
| D-Pad Left | Start a storm or return to the previous weather. |
| D-Pad Down | Generate a new cloud layout. |
| D-Pad Right | Switch between puddles and a softer wet-sand effect. |
| ZL | Compare angle-dependent water reflections with a fixed reflection blend. |
| SELECT | Switch between standard clouds and the experimental PICA200 Gas renderer on hardware. |
| START | Exit. |

## Three things to try

1. **Follow the waterline.** Hold **L** to zoom in and tilt the camera down. Walk along the wet sand, then jump into the shallows with **A**. Look back to see where footprints give way to foam and ripples.
2. **Compare reflections.** Lower the camera until you are looking across the waves toward the palms. Press **ZL**, then tilt the camera down and compare again. The default reflection becomes stronger at shallow viewing angles.
3. **Watch a storm pass.** Face the ocean and press **D-Pad Left**. Give the wind a few seconds to build. After a lightning strike, press **D-Pad Left** again. While the beach is still wet, press **D-Pad Right** to compare the two wet-sand modes.

## Rendering notes

WaterDemo uses **C**, **libctru**, and **citro3d** with PICA200 vertex shaders. The scene uses three main rendering stages:

1. **Shadows:** A 512 × 512 shadow map follows the character. Clouds use a separate 128 × 128 map that tracks how much light reaches the ground.
2. **Main view:** The renderer draws the sky, beach, character, and ocean, then overlays spray, rain, and the FPS counter. The ocean uses a 96 × 96 grid of cells, with more detail near the shallows. The character and foam sample the wave height on the CPU.
3. **Reflection:** A mirrored camera renders into a 128 × 256 target for the next frame. A clip plane excludes geometry below sea level. The water and puddles share this image, so reflections can lag by one frame and appear offset on slopes. The sky color is calculated separately, and particles are omitted from this pass.

## Build from source

Use a devkitPro environment with devkitARM, libctru, citro3d, `picasso`, `3dsxtool`, and GNU Make. From the repository root, with `DEVKITPRO` set to your installation directory:

```sh
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"
make clean
make
```

The build produces `WaterDemo.3dsx` in the repository root. Start with [`source/main.c`](source/main.c) for the frame loop, [`source/water.c`](source/water.c) for the ocean renderer, and [`source/water.v.pica`](source/water.v.pica) for wave displacement and shading.

[Archived technical notes in Russian](README.ru.md)
