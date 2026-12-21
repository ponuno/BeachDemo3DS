# WaterDemo — Technical Reference

This document is the complete engineering reference for the New Nintendo 3DS
beach demo in this repository. It describes the frame pipeline, every rendering
technique, the PICA200/citro3d conventions used, hardware workarounds found
during hardware testing, reusable code patterns, performance notes, controls,
and known limitations.

It is written for reuse in other homebrew projects and for maintaining this one.
For a player-facing overview see [README.md](README.md).

## Contents

1. [Project layout](#1-project-layout)
2. [Build and runtime environment](#2-build-and-runtime-environment)
3. [Memory layout and the heap override](#3-memory-layout-and-the-heap-override)
4. [Frame lifecycle and command submission](#4-frame-lifecycle-and-command-submission)
5. [Render passes](#5-render-passes)
6. [PICA200 / citro3d rules and hardware workarounds](#6-pica200--citro3d-rules-and-hardware-workarounds)
7. [Shader catalog](#7-shader-catalog)
8. [Scene, sky, day cycle and atmosphere](#8-scene-sky-day-cycle-and-atmosphere)
9. [Clouds and cloud shadows](#9-clouds-and-cloud-shadows)
10. [Character: mesh, animation, lighting and controls](#10-character-mesh-animation-lighting-and-controls)
11. [Ocean shader and water simulation](#11-ocean-shader-and-water-simulation)
12. [Water particles, wake, shore foam and rain](#12-water-particles-wake-shore-foam-and-rain)
13. [Wet sand, puddles and shoreline detail](#13-wet-sand-puddles-and-shoreline-detail)
14. [Campfire and projected firelight](#14-campfire-and-projected-firelight)
15. [Shadows and reflections](#15-shadows-and-reflections)
16. [Footprints](#16-footprints)
17. [Procedural textures and the PICA200 ProcTex unit](#17-procedural-textures-and-the-pica200-proctex-unit)
18. [Storm, weather audio and procedural PCM](#18-storm-weather-audio-and-procedural-pcm)
19. [FPS overlay and touch input](#19-fps-overlay-and-touch-input)
20. [Controls](#20-controls)
21. [Performance model and tuning](#21-performance-model-and-tuning)
22. [Reusable patterns: quick reference](#22-reusable-patterns-quick-reference)
23. [Verification and troubleshooting](#23-verification-and-troubleshooting)
24. [Known limitations](#24-known-limitations)

---

## 1. Project layout

| Path | Responsibility |
|---|---|
| `source/main.c` | Entry point, frame loop, render-target setup, three-pass ordering, reflection clip plane, FPS overlay, touch controls. |
| `source/heap.c` | Strong `__system_allocateHeaps()` override that prevents the old-libctru startup panic on large homebrew memory layouts. |
| `source/camera.c`, `include/camera.h` | Third-person follow/orbit camera, zoom, rotation-only sky view, planar-reflection view matrices. |
| `source/scene.c`, `include/scene.h` | Sky dome, terrain, terrain AO, all static props, palms with wind, umbrella, islands, gulls, sky updates, main/reflection scene rendering. |
| `source/daycycle.c`, `include/daycycle.h` | Five-minute day/night cycle, sun/moon direction, sky and light colors, shadow strength, TEV tint helpers. |
| `source/character.c`, `include/character.h`, `source/character.v.pica` | Procedural humanoid mesh, CPU skinning, animation, platformer controls, footprints triggering, normal/rim/point-light rendering. |
| `source/sand.c`, `include/sand.h`, `source/sand.v.pica`, `source/shore.v.pica` | Wet-sand shader, puddle mask, puddle reflections, shoreline detail/caustics overlay. |
| `source/water.c`, `include/water.h`, `source/water.v.pica` | Ocean mesh, Gerstner waves, CPU wave height, vertex colors, fragment lighting, reflection lookup, transparency, shadow overlay. |
| `source/waterfx.c`, `include/waterfx.h`, `source/fx.v.pica` | Spray, foam, wake, shore foam, splash rings, storm leaves, breakers, shared glow mesh, particle VBO and FX shader binding. |
| `source/footprints.c`, `include/footprints.h` | Footprint relief atlas, CPU shading, fading/washing, blended decal rendering. |
| `source/rain.c`, `include/rain.h` | Rain drops, splashes, wetness/cover simulation, hardware fog management, rain audio PCM. |
| `source/storm.c`, `include/storm.h` | Storm intensity/gusts, lightning geometry and flash, thunder/wind audio, storm shadow direction. |
| `source/clouds.c`, `include/clouds.h` | Procedural cloud field, cloud puffs, transmission shadow map, projected cloud shadows, experimental PICA200 Gas renderer. |
| `source/shadow.c`, `include/shadow.h`, `source/shadow.v.pica` | 512 × 512 moving shadow map, Shadow2D setup, receiver TEV blending, water shadow overlay, tile coverage tests. |
| `source/campfire.c`, `include/campfire.h` | Fire mesh/sparks, projected ground light with prop and leg shadows, positional character light, point-light toggle. |
| `source/surface_noise.c`, `include/surface_noise.h` | Shared PICA200 ProcTex noise/LUT/color-table state for water ripples and sand ridges. |
| `source/fx.v.pica` | Generic world-space RGBA vertex shader shared by particles, clouds, footprints, rain, lightning, HUD and halos. |
| `source/sky.v.pica` | Shared world-space position + RGB vertex shader (terrain, props, gulls, character fallback). |
| `source/dome.v.pica` | Minimal sky-dome shader (premultiplied MVP, position + color). |
| `Makefile` | devkitARM/libctru/citro3d build; compiles `.v.pica` with Picasso into `.shbin` headers. |
| `README.md`, `README.ru.md`, `PROGRESS.md` | User overview, archived Russian notes, development log (historical; source code here is authoritative). |
| `*.png` | Azahar reference screenshots referenced by `README.md`. |

All visuals and audio are generated at startup or at runtime from code; there
are no external model, texture or sound files.

---

## 2. Build and runtime environment

### Toolchain

- devkitARM / devkitPro with `libctru`, `citro3d`, `picasso`, and `3dsxtool`.
- C99/ARMv6K hard-float, linked with `-lcitro3d -lctru -lm`.
- Makefile automatically compiles every `source/*.v.pica` with Picasso and
  embeds the generated `.shbin` as `*_shbin.h`.
- Output: `WaterDemo.3dsx` (and `.elf`, `.smdh`).

Typical shell:

```sh
export DEVKITPRO=/opt/devkitpro
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"
make clean
make
```

On this development machine the same build is run inside WSL using
`$DEVKITPRO=/home/vasya/devkitpro`.

### Target notes

- Designed for **New Nintendo 3DS** (uses the C-Stick for camera orbit).
- Tested in **Azahar** for correctness and visual iteration, and on retail
  New 3DS hardware for timing and hardware errata.
- **Azahar does not reproduce all PICA200 hardware errata** (missing cache
  effects, fog corruption, shader pipeline hangs). Always verify on hardware.
- Top screen only, 400 × 240 display target; the internal top framebuffer is
  portrait-oriented, so screen-space coordinates are rotated 90° (see FPS overlay).
- Bottom screen is left black; it is not used as a touch surface, the top
  screen touch panel is used via `hidTouchRead()`.

---

## 3. Memory layout and the heap override

### Why `source/heap.c` exists

Older libctru builds computed the application heap size as
`remaining - 32 MiB` without capping it to `OS_HEAP_AREA_SIZE`. On large
homebrew memory layouts (e.g. 178 MiB layout) the first
`svcControlMemory(OS_HEAP_AREA_BEGIN, ...)` request was larger than the
region allowed by the OS, and `__system_allocateHeaps()` crashed before
`main()` with `svcBreak(USERBREAK_PANIC)` (crash dump code `00000089`).

`heap.c` provides a **strong definition** of `__system_allocateHeaps()` using
capped split logic:

- `HEAP_SPLIT_SIZE_CAP = 24 MiB`
- `LINEAR_HEAP_SIZE_CAP = 32 MiB`
- `HEAP_AREA_SIZE = OS_HEAP_AREA_END - OS_HEAP_AREA_BEGIN` (96 MiB)
- Queries the process resource limit to compute `remaining` rounded to 4 KiB.
- If both heap sizes are automatic, splits remaining memory, caps the main
  heap at 24 MiB, caps linear at 32 MiB, then if the main heap would exceed
  `HEAP_AREA_SIZE` moves the excess into the linear heap (when automatic) and
  clamps the main heap to `HEAP_AREA_SIZE`.
- Allocates `__ctru_heap` and `__ctru_linear_heap` via `svcControlMemory` with
  the computed sizes and initializes `fake_heap_start/end` and `mappableInit`.
- Keeps the large linear heap available for GPU-visible buffers while the
  libc heap stays within the OS heap area.

This override is required for the working 124 MiB homebrew layout used by
the demo; do not replace it with the stock weak allocator.

### CPU heap vs linear heap

| Memory | Allocator | Use |
|---|---|---|
| Normal heap | `malloc`/`free` | CPU-only staging arrays, mesh generation buffers, CPU-side particles, index temp copies. |
| Linear heap (`linearAlloc`) | never `free`d normally, check return values | Everything the GPU reads: VBOs, IBOs, dynamically updated vertex streams, textures' backing memory, generated command/vertex buffers, audio PCM passed to NDSP. |
| VRAM / render targets | `C3D_RenderTargetCreate` | Top-screen target, 128 × 256 reflection target, 512 × 512 shadow map target, optional 128 × 256 Gas accumulation target. |

### Cache coherency rule

The ARM11 data cache is not coherent with the PICA200.

- After **any** CPU write to linear memory that the GPU will read, call
  `GSPGPU_FlushDataCache(addr, size)`.
- Do it after the final write and before the draw that reads the data.
- For NDSP PCM buffers call `DSP_FlushDataCache(pcm, bytes)`.
- Do **not** flush the whole linear heap every frame. `main.c` ends each
  frame with `C3D_FrameEnd(GX_CMDLIST_FLUSH)` and every dynamic resource owner
  flushes only its own changed range. (The stock `C3D_FrameEnd(0)` fallback
  flushes the whole linear heap and is much more expensive.)

### Dynamic buffer ownership

- `C3D_FrameBegin(C3D_FRAME_SYNCDRAW)` waits for VBlank and drains the
  previous GX command queue. All CPU writes to dynamic VBOs happen **after**
  this call and before `C3D_FrameEnd`, so the GPU never reads a buffer while
  it is being overwritten.
- The same character VBO is read by the shadow pass, the main pass and the
  reflection pass in one frame; it is not modified between them.
- If `C3D_FrameBegin` returns false, continue the loop without writing any
  GPU-visible memory.

---

## 4. Frame lifecycle and command submission

### Frame flags

```c
if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) continue;
...
C3D_FrameSplit(GX_CMDLIST_FLUSH);  /* between main and reflection passes */
...
C3D_FrameEnd(GX_CMDLIST_FLUSH);
```

- `C3D_FRAME_SYNCDRAW` paces to the display refresh and retires the previous
  queue (safe dynamic VBO updates).
- `GX_CMDLIST_FLUSH` flushes only the submitted command list; data caches are
  explicitly flushed by each owner.
- `C3D_FrameSplit` at the midpoint submits the main view command list before
  rebinding the 128 × 256 reflection render target.

### Per-frame CPU update order (`source/main.c`)

1. `hidScanInput()`; START exits.
2. `C3D_FrameBegin(C3D_FRAME_SYNCDRAW)`.
3. Read `svcGetSystemTick()`; `ZL` toggles the campfire point light on/off.
   Touch input on the top panel:
   - touch left half (`px < 160`): `SurfaceNoise_Toggle()`
   - touch right half: `Water_ToggleOptical()`
4. `Camera_Update(deltaTime)`
5. `Rain_Update(ticks, D-Pad Up pressed)`
6. `DayCycle_Update(ticks, X pressed)`
7. Read `skyClear = DayCycle_Get()->clearColor`, `reflectionClear = skyClear & 0xffffff00`
   (reflection target alpha is cleared to 0; alpha 0 marks actual geometry for
   puddle coverage on the main target).
8. `Character_Update(deltaTime)` — controls, water contact, animation,
   CPU skinning, VBO/normal upload, footprint steps, campfire leg-shadow
   projection.
9. `Scene_Update(deltaTime)` — ZR toggle, D-pad Right wet/puddle mode, palm
   wind rebuild if storm/bent, sky vertex update, gull update, campfire update.
10. `Water_Update(deltaTime)` — wave time/swell, ripple and bow-wake state
    (the optical-reflection comparison mode is toggled separately by
    `Water_ToggleOptical()` from the touch panel).
11. `WaterFX_Update(deltaTime)` — spray/foam/rings/wake/leaves/breakers.
12. `Clouds_Update(deltaTime)` — B clouds on/off, D-pad Down regenerate sky,
    SELECT experimental Gas toggle, cloud evolution, transmission map update,
    billboard build.
13. On frame 0 clear the reflection target once with `reflectionClear`.
14. Render (see below), increment `frameCount`.

Startup requests New 3DS CPU speedup with `osSetSpeedupEnable(true)`.
The first simulation step is `1/60 s`; subsequent steps use elapsed system
ticks after `FrameBegin`, capped at 50 ms to bound jumps after a stall.
The camera-relative sky mesh refreshes about every 100 ms, with immediate
updates for lightning, hour skips and star visibility changes.

### Direct GPU register writes

citro3d does not wrap every PICA200 register. The project intentionally writes
some registers directly through `<3ds.h>` `GPUCMD_AddWrite()` while inside a
frame:

- `GPUREG_FRAGOP_CLIP` / `GPUREG_FRAGOP_CLIP_DATA0` for the single user clip
  plane in `SetReflectionClipPlane()`.
- `GPUREG_FOG_COLOR` in `Rain_Fog(true)` to avoid a mid-frame
  `TEXENV_UPDATE_BUFFER` state write (see section 6).

`GPUCMD_AddWrite` appends to the current command buffer immediately at the
call site; citro3d's own state flags are flushed later by `C3Di_UpdateContext()`
at the next draw. Keep this ordering in mind when mixing direct writes and
citro3d state calls.

---

## 5. Render passes

`main.c` uses three render targets:

| Target | Size / format | Purpose |
|---|---|---|
| `g_target` | 240 × 400 RGBA8 + Depth24Stencil8 (top screen, rotated) | Final image. |
| `g_reflTarget` | 128 × 256 RGBA8 + Depth24Stencil8 | Half-resolution planar reflection for the next frame (water/puddles). |
| Shadow target (inside `shadow.c`) | 512 × 512 RGBA8, no depth buffer | Directional shadow map (`Shadow Maestro`, packed depth+intensity). |
| Cloud target (optional Gas mode) | 128 × 256 RGBA8 | Experimental gas accumulation buffer. |

### Pass order inside one frame

1. **Shadow pass** — `SetReflectionClipPlane(false); Shadow_Render();`
   - If shadows are enabled and `shadowStrength > 0`: clear 512 × 512 shadow
     target to white, draw props/gulls (`Scene_RenderCasters`) and character
     (`Character_RenderCaster`), split command list.
   - Shadow map follows the character, covering a 32 m orthographic window
     around the player; depth span 160 m.
2. **Gas cloud accumulation (optional)** — `Clouds_Accumulate()` only when the
   experimental Gas renderer is on.
3. **Main pass** — clear `g_target` to `skyClear`, `C3D_FrameDrawOn(g_target)`:
   - `Scene_Render()`:
     - Sky dome (`domeProgram`, rotation-only `skyViewMatrix`), sun/moon
       disc, stars, `FX_Glow` halo for the sun/moon.
     - `Clouds_Draw()`.
     - `Storm_DrawBolt()` (if lightning active).
     - `Rain_Fog(true)` → hardware fog for terrain/props/character.
     - Terrain + optional `Sand_Bind()` wet shader, puddle reflections,
       shoreline detail/caustic pass.
     - Static props (single VBO + single DrawArrays); gulls (dynamic VBO).
     - `Campfire_Draw(false)` (ground light, fire mesh, glow).
   - `Rain_Fog(false); Footprints_Render(deltaTime); Rain_Fog(true);`
   - `Character_Render()`.
   - `Water_Render()`:
     - Ocean mesh with reflection, fragment lighting, detail, ProcTex.
     - Then disables fog, draws shadow-map overlay on water tiles with equal
       depth, restores opaque blend.
   - `Rain_Fog(false); WaterFX_Render(); Rain_Render(); drawFps(ticks, frameCount);`
4. **Reflection pass (for next frame)**:
   - `C3D_FrameSplit(GX_CMDLIST_FLUSH);`
   - Clear `g_reflTarget` to `reflectionClear` (RGB sky color, alpha 0).
   - Bind reflection target, enable world clip plane `Y >= 0`, switch camera to
     reflection view (`Camera_SetReflectionMode(true)`).
   - `Storm_DrawBolt()` (lightning reflected).
   - `Rain_Fog(true); Scene_RenderReflection(); Character_Render();`
     - Reflection scene draws static props, gulls and campfire; **skips the
       sky dome and terrain** (sky is represented by the clear color; terrain
       is skipped so underwater geometry cannot occlude the mirrored view).
   - `Sand_CaptureReflection(g_reflTarget)` records the RTT matrix for puddles.
   - `Rain_Fog(false); Camera_SetReflectionMode(false); clip plane off;`
5. `C3D_FrameEnd(GX_CMDLIST_FLUSH)`.

### Reflection math

The mirror view is constructed as `view * mirrorY` where `mirrorY` negates Y
(row 1, column 1 = -1), **not** as `LookAt(reflectedEye, reflectedTarget, +Y)`.
Using `LookAt` with the original up vector produces a rotated camera instead
of a mirrored one and flips the water image. Culling is disabled for mirrored
passes so the negative determinant is safe.

The one PICA200 user clip plane enforces `Y >= 0` in the reflection pass:

```c
clipMatrix = projection * reflectView;
inv = inverse(clipMatrix);
inv = transpose(inv);
c = inv * (0, 1, 0, 0);          // world plane in clip space
GPUCMD_AddIncrementalWrites(GPUREG_FRAGOP_CLIP_DATA0,
    { f32tof24(c.x), f32tof24(c.y), f32tof24(c.z), f32tof24(c.w) }, 4);
GPUCMD_AddWrite(GPUREG_FRAGOP_CLIP, 1);
```

`Water_Render` projects reflection UVs with `projection * reflectView`, but
because the RTT is written **after** the main draw, the water samples the
previous frame's reflection. It also supplies the previous frame's projection
when `opticalWater` is on to reduce swim/offset while the camera moves.

### Depth convention

PICA200's clipping Z range is `[-1, 0]`, and its default depth map scale is
`-1`, so nearer fragments have **greater** depth values. Almost all 3D draws
use `C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL)`. Equal-depth overlays
(puddle reflections, shoreline detail, campfire ground light, water shadow
overlay) use `GPU_EQUAL` with `GPU_WRITE_COLOR`.

---

## 6. PICA200 / citro3d rules and hardware workarounds

These rules were learned from console hangs and visual glitches that do not
show up in Azahar. Follow them when extending the project.

### 6.1 Write every configured vertex-shader output

Every component of every `.out` register must be written exactly once on every
execution path. Missing or duplicate writes can hang the PICA200 or produce
unstable geometry. This is why `character.v.pica`, `fx.v.pica`, `sand.v.pica`
and `water.v.pica` explicitly write `.w`/`.zw` components even when a semantic
only uses `.st`.

### 6.2 Shader limits and binary bloat

- Vertex shader limit is 512 instructions.
- Current audit: `water.shbin` ≈ 340 instructions / 64 operand descriptors;
  `character.shbin` ≈ 32 instructions / 12 descriptors.
- Keep shaders small; complex work is done in TEV/fixed-function stages.
- Compile with Picasso (`picasso -o file.shbin file.v.pica`), embedded via
  generated header.

### 6.3 Never call `C3D_TexBind(unit, NULL)` for `unit > 0`

citro3d dereferences the texture pointer in its unit bookkeeping; unbinding
unit 1 or higher crashed the console. Only `C3D_TexBind(0, NULL)` is used
(and only when dropping unit 0 safely). Prefer leaving a valid texture bound
or replacing it with the next needed texture.

### 6.4 Attribute / buffer setup conventions

```c
AttrInfo_Init(attr);
AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 3); // v0 pos
AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 3); // v1 RGB (alpha defaults to 1)
/* optional */ AttrInfo_AddLoader(attr, 2, GPU_FLOAT, 3); // v2 normal

BufInfo_Init(buf);
BufInfo_Add(buf, mainVbo, 24, 2, 0x10);   // two 3-float attributes
BufInfo_Add(buf, normals, 12, 1, 0x2);    // single attribute mapped to loader 2
```

- For `FXVertex` (`pos[3]`, `color[4]`, `uv[2]`): `BufInfo_Add(buf, vbo, 36, 3, 0x210)`.
- Stride must exactly match the in-buffer layout.
- A separate buffer for normals is legal (character point light uses
  `linearAlloc`ed `float[3]` array with stride 12, permutation `0x2`).
- `GPU_FLOAT` 3-component color attributes get alpha = 1.0 automatically on
  PICA200.

### 6.5 TEV stage hygiene

All six TEV stages (0–5) are global state. Reset every stage before a pass
that may rely on clean state, and remember the final stage affects output.

Shared helper pattern (`scene.c` `setupVertexColorState`, `fx.c`/`character.c`):

```c
for (int s = 0; s < 6; ++s) {
    C3D_TexEnv* e = C3D_GetTexEnv(s);
    C3D_TexEnvInit(e);
    C3D_TexEnvSrc(e, C3D_Both, GPU_PREVIOUS, 0, 0);
    C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
}
C3D_TexEnvSrc(C3D_GetTexEnv(0), C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
C3D_TexEnvFunc(C3D_GetTexEnv(0), C3D_Both, GPU_REPLACE);
```

- `character.c` resets **all six** stages (stage 5 was included to guarantee
  no stale ProcTex stage survives).
- `FX_Bind()` resets all six stages.
- `Water_Render` resets stage 5 after its ProcTex pass.
- `Sand_DrawDetail` resets all stages inside `Sand_Bind`/`setupVertexColorState`
  and ends by calling `SurfaceNoise_End()`.
- Forgetting the last stage led to stale combiner state on hardware.

### 6.6 Lighting environments are separate but share hardware registers

`water.c` owns `g_lightEnv`; `campfire.c` owns `fireEnv`. Each is bound only
for its own draw and `C3D_LightEnvBind(NULL)` is called afterwards. However,
both environments write the same shared hardware lighting registers, and
`C3D_LightEnvBind()` alone does **not** mark the environment dirty.

Required pattern before binding an environment whose mode may have been
overwritten by the other:

```c
C3D_LightEnvBumpMode(&g_lightEnv,
    g_detailReady ? GPU_BUMP_AS_BUMP : GPU_BUMP_NOT_USED);
C3D_LightEnvBind(&g_lightEnv);
```

For the campfire point light:

```c
C3D_LightEnvBumpMode(&fireEnv, GPU_BUMP_NOT_USED);
C3D_LightEnvBind(&fireEnv);
```

Failing to call `C3D_LightEnvBumpMode` caused water bump mapping to leak into
the character light and vice versa. Also, leaving the water lighting
environment bound while drawing pos+color geometry causes undefined normal
inputs on PICA200.

### 6.7 Fog hardware erratum — flickering / disappearing geometry

**Symptom:** on retail hardware, the character (or other geometry drawn right
after a fog toggle) randomly disappears/flickers for single frames or bursts,
while its shadow, water and static scene render normally. Azahar renders
correctly. This was the cause of the reported character flicker.

**Cause:** PICA200 has a known fog/gas erratum: enabling/disabling fog
(`GPU_FOG` ↔ `GPU_NO_FOG`, or writes to `GPUREG_TEXENV_UPDATE_BUFFER` during
active rendering) can corrupt depth/blend/TEV state for subsequent draws.
The project was toggling fog several times per frame; `main.c` called
`Rain_Fog(false); Footprints_Render(); Rain_Fog(true); Character_Render();`,
so the `GPU_NO_FOG` state write was flushed right before the character draw
(and right after the effect registers were bound), making the character
vanish intermittently. `Sand_DrawDetail`, `Campfire_Draw`, `Water_Render` and
the reflection pass also toggled fog.

**Workaround used (see `source/rain.c`):**

1. Keep the hardware fog unit in `GPU_FOG` mode for the **entire program**.
   `C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false)` is called once in
   `Rain_Init()`. `GPU_NO_FOG` is never passed to `C3D_FogGasMode` again.
2. Represent "fog off" with a 128-entry **identity fog LUT** whose visibility
   is 1.0 everywhere (differences 0). With `GPU_FOG` still selected, the final
   color is surface color with zero fog contribution, matching `GPU_NO_FOG`
   without changing fog mode. `clearFog` is built in `Rain_Init()`:

   ```c
   float clear[256];
   for (int i = 0; i < 128; ++i) clear[i] = 1.0f;     // values
   for (int i = 128; i < 256; ++i) clear[i] = 0.0f;   // differences
   FogLut_FromArray(&clearFog, clear);
   C3D_FogLutBind(&clearFog);
   C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false);
   ```

3. `Rain_Fog(bool enabled)` now only switches between the cached `clearFog`
   and the built `mist` LUT using `C3D_FogLutBind()`, tracking the active
   pointer in `fogLut` so duplicate uploads are skipped. Switching LUT data
   only touches `FOG_LUT_*` FIFO registers, not `TEXENV_UPDATE_BUFFER`.
4. Fog color is updated by writing the standalone register directly:

   ```c
   const float* c = DayCycle_Get()->horizon;
   u32 color = (u32)(255*c[0]) | ((u32)(255*c[1]) << 8) | ((u32)(255*c[2]) << 16);
   GPUCMD_AddWrite(GPUREG_FOG_COLOR, color);
   ```

   This avoids citro3d marking `C3DiF_TexEnvBuf` dirty and flushing a
   `TEXENV_UPDATE_BUFFER` write mid-frame. `C3D_FogColor(0x00ffffff)` is only
   called once during initialization so the internal cached color is defined.
5. The optional Gas cloud paths in `clouds.c` restore `GPU_FOG` (not
   `GPU_NO_FOG`) after using `GPU_GAS`. The Gas renderer remains experimental
   because it still switches between `GPU_FOG` and `GPU_GAS`.

If you copy this project's fog code to another game, **never toggle
`GPU_NO_FOG` between draws**; use identity/mist LUT swaps with `GPU_FOG`
always active, and avoid mid-frame `TEXENV_UPDATE_BUFFER` writes.

### 6.8 ProcTex unit 3 / texture-unit allocation

PICA200 texture unit 3 is switched to procedural texture mode when enabled.
`surface_noise.c` owns the shared noise LUT, RGB mapping LUT, and the 256-entry
color table. After the water or sand draw, `SurfaceNoise_End()` calls
`C3D_ProcTexBind(0, NULL)` to disable ProcTex mode and restore normal texture
unit behavior. Do not leave ProcTex enabled into unrelated draws.

Typical unit allocation:

| Unit | Typical contents |
|---|---|
| 0 | Main pass texture: Shadow2D map, water reflection RTT, puddle mirror RTT, cloud/fire/rain mask, texture in effects. |
| 1 | Water normal/detail texture (`g_detail`), wet-sand film/mask (`mask`) during sand passes. |
| 2 | Cloud transmission texture (`transmission`) for projected cloud shadows. |
| 3 | ProcTex hardware noise/mapping/color LUT (only while a ProcTex-enabled draw runs). |

### 6.9 Texture tiling and pixel layout

All runtime-generated textures are written in PICA200's 8 × 8 tiled layout.
For a 128 × 128 texture, a pixel `(x, y)` maps to linear index:

```c
static const int bits[8] = {0, 1, 4, 5, 16, 17, 20, 21};
int index = (y/8 * (width/8) + x/8) * 64 + bits[x & 7] + 2*bits[y & 7];
```

or for the interleaved 3D tile formula used by `spread3()` in `water.c`:

```c
unsigned spread3(unsigned n) {
    return (n & 1) | ((n & 2) << 1) | ((n & 4) << 2);
}
```

Mipmapped procedural textures use `C3D_TexInitMipmap` /
`C3D_TexInitWithParams(..., mipmapLevels, ...)`, then
`C3D_TexGenerateMipmap(&tex, GPU_TEXFACE_2D)` and `C3D_TexFlush(&tex)`.
Sampler wrap/filter must be set consistently (linear, repeat or clamp).

### 6.10 Hardware determinism: refresh ordering

- `C3D_FrameBegin(C3D_FRAME_SYNCDRAW)` also protects the GPU's post-vertex
  cache invalidation that citro3d performs inside `C3D_DrawArrays`
  (`GPUREG_VTX_FUNC = 1`).
- If you add a new dynamic VBO: allocate in `linearAlloc`, update only inside
  the frame after `FrameBegin`, call `GSPGPU_FlushDataCache()` on the written
  range, then draw.
- Do not move vertex writes outside `FrameBegin/FrameEnd`; that caused
  triangle flicker/corruption in earlier experiments.

---

## 7. Shader catalog

All shaders are plain `.v.pica` (Picasso assembly). Fragment shading on
PICA200 is fixed-function TEV + fragment lighting; there are no fragment
shaders.

### `sky.v.pica` — shared opaque pos + RGB transform

- Uniforms: `projection[4]`, `view[4]`, `lightUV[4]`, `cloudUV[2]`.
- Inputs: `v0` world position, `v1` RGB color.
- Outputs: `pos` clip position, `color`, `texcoord0.st` + `texcoord0w`
  (shadow UV), `texcoord2.st` (cloud UV).
- Used by terrain, props, gulls, and as character fallback if normal stream
  allocation failed.

### `dome.v.pica` — minimal sky dome

- Uniform: `skyMvp[4]` (`projection * rotation-only sky view`).
- Inputs: `v0` local dome position, `v1` vertex color.
- Outputs: `pos`, `color` only.
- Kept deliberately tiny to avoid console shader compiler/pipeline hangs
  caused by over-complex sky shaders.

### `shadow.v.pica` — shadow map caster

- Uniform: `lightClip[4]`.
- Inputs: `v0` position (w extended to 1).
- Outputs: `outpos` (light clip pos), `outclr = (0,0,0,1)` constant black.
- Shadow Maestro packs depth into RGBA8 when green is zero; shadow render uses
  `C3D_FragOpMode(GPU_FRAGOPMODE_SHADOW)` + `C3D_FragOpShadow(0, 1)`.

### `fx.v.pica` — world-space RGBA effects

- Uniforms: `projection[4]`, `view[4]`.
- Inputs: `v0` pos, `v1` RGBA, `v2` UV.
- Outputs: `outpos`, `outclr = v1`, `outuv = v2` (all components written).
- Used for particles, foam, wake, rain, lightning, clouds, footprints,
  campfire, cloud HUD overlay through `FX_Bind()`, and screen-space quads via
  `FX_BindScreen()` (identity projection/view).

### `shore.v.pica` — terrain detail / caustic overlay

- Uniforms: `projection[4]`, `view[4]`, `drift`, `strength`, `scale`.
- Inputs: `v0` terrain position, `v1` terrain color, `v2`? (uses attributes
  only through color/position; detail coordinates generated from world XZ).
- Outputs:
  - `pos` — same world transform as terrain (`GPU_EQUAL` depth match),
  - `color.xyz` — combined intensity, `color.w` — depth fade,
  - `grain` (`texcoord0.st`) — static grain UV (`scale.x`, shifted by
    `grainOffset` 16.0 to keep hardware noise mirror seam off the beach),
  - `layerA` (`texcoord1.st`) — caustic pattern A (`drift + scale.y * xz`),
  - `layerB` (`texcoord2.st`) — caustic pattern B with swapped/drifted
    coordinates and `scale.z`/`scale.w` controls.
- Fades detail out beyond first half-metre below sea level and in deep water.

### `sand.v.pica` — wet terrain response

- Uniforms: `projection[4]`, `view[4]`, `lightUV[4]`, `cloudUV[2]`, `eye`,
  `light`, `damp`, constants `k`, `film`.
- Inputs: `v0` pos, `v1` RGB, `v2` normal + local water retention (`Surface`).
- Vertex math:
  - `color.xyz = v1.rgb * (1 - damp.xyz * retention)`: damp darkening.
  - `V` = normalize(eye - world), `R = reflect(-V, N)` in world space.
  - Broad specular `(R·L)^16` scaled by `light.w`, plus grazing reflectance
    film term `film.x + film.y*(1-NdotV)^2`, clamped, multiplied by retention.
  - `color.w` = film/sky reflectance response for later TEV alpha path.
- Outputs pos, color, shadow UV (`texcoord0`), patch UV (`texcoord1` for wet
  film mask), cloud UV (`texcoord2`).

### `character.v.pica` — skinned character with point-light normals

- Uniforms: `projection[4]`, `view[4]`, `lightUV[4]`, `cloudUV[2]`.
- Inputs: `v0` skinned world pos, `v1` RGB color, `v2` skinned face normal.
- Outputs: `pos`, `color`, `eye` (view-space `-viewPos` for lighting),
  `nq` (`normalquat` quaternion for PICA200 fragment lighting), `shadow`
  (`texcoord0.st` + `texcoord0w`), `cloud` (`texcoord2.st` + `.zw`).
- Quaternion encoding (same convention as `water.v.pica`):

  ```picasso
  dp3 r2.x, view[0], v2
  dp3 r2.y, view[1], v2
  dp3 r2.z, view[2], v2
  mov r3, k.yxxx          ; k = (0,1,0.5,0.0001): (1,0,0,0)
  add r4.x, k.y, r2.z
  mul r4.x, k.z, r4.x     ; (1 + n.z) / 2
  cmp k.ww, ge, ge, r4.x
  jmpc cmp.x, emit         ; degenerate facing-away case: identity quat
  rsq r4.x, r4.x
  rcp r3.z, r4.x           ; sqrt((1+n.z)/2)
  mul r2.xy, k.z, r2.xy    ; n.xy / 2
  mul r3.xy, r2.xy, r4.x
  emit: mov nq, r3
  ```

  The fragment lighting unit interpolates the quaternion across the triangle
  and reconstructs per-fragment normals for the campfire point light.

### `water.v.pica` — ocean pipeline (~340 instructions)

- Uniforms: `projection[4]`, `view[4]`, `reflectProjView[4]`,
  `waveParams[3]`, `waveState[3]`, `timeConst`, `cameraPos`, `charData`,
  `rippleData`, `wakeDir`, `detailUV`, `skyColor`, `tint`, `cloudUV[2]`,
  `breakers`, `backlight`.
- Inputs: `v0` base world `(x, 0, z)`, `v1.x` still-water depth.
- Main path:
  - Sum 3 Gerstner waves: depth attenuation
    `att = max(0.25*depth + 0.10, 0.10)`; phase computed from frequency,
    direction, angular speed, time, phase; parabolic sine approximation
    wrapped to `[-pi, pi]` matching CPU `waveSin()`; horizontal XZ
    displacement and vertical height accumulated; analytical normal
    `N = normalize(-dH/dx, 1, -dH/dz)`.
  - Adds the local interaction ripple (impact/bow wake) driven by `charData`,
    `rippleData`, `wakeDir`; submerged vertices are pushed below terrain
    (`sinkScale`) so the depth buffer clips the water at the shoreline.
  - View-space position and clip-space `pos`; output `view` = `-viewPos`.
  - Early branch via `timeConst.w`: shadow-overlay mode outputs
    `outruv` from `reflectProjView` (actually shadow projection matrix is
    rebound to the same uniform slot), identity quaternion and white color.
  - Otherwise computes projective reflection UV with `reflectProjView`
    (raw `xyw` + normal-based distortion scaled by `w`, sampled through
    GPU Projection2D; `texcoord0w` carries `w`).
  - View-space normal + quaternion encode for fragment lighting (with
    degenerate branch to identity).
  - Per-vertex color: deep/shallow mix, Schlick/vertex reflectivity from
    `waterReflectance`, sky color, shoreline foam from depth + wave height,
    whitecaps (breakers from storm strength), crest backlighting
    (`backlight` uniform = sun direction + shadow strength; adds transmitted
    turquoise glow when looking toward the sun), distance fog to sky color.
  - Output alpha: depth-based transparency (`depth*0.35 + 0.15`), increased
    by fresnel, foam, fog; multiplied by a dry-land mask (`max(0,6*depth)`)
    so land is never painted opaque.
  - `detail` (`texcoord1.st` = `detailUV` world-scaled scrolling coordinates)
    drives hardware texture detail and ProcTex.
  - `cloud` (`texcoord2.st`) drives projected cloud shadows.

Caveats:
- Max 512 instructions; do not duplicate heavy wave calculations in a second
  shader unless needed. Shader compiles cleanly with Picasso's automatic NOP
  padding.
- The CPU wave height function must stay in sync with the GPU formula
  (amplitudes, depth attenuation, swell, parabolic sine, ripple/bow wake);
  if you edit wave constants, update both `water.v.pica` and `water.c`.

---

## 8. Scene, sky, day cycle and atmosphere

### Day/night model (`daycycle.c`)

- `DAY_TICKS = 300 s` real time (5 minutes), starts at **10:00**.
- X advances the time offset by one hour without skipping wave time.
- Sun/moon orbit angle from integer tick phase; tilt factor 0.72; light
  direction vector normalized toward sun (positive) or moon (night).
- Blended palettes for night/day/golden hour: `horizon`, `zenith`, `tint`,
  `disc`, `specular`, `clearColor`.
- `shadowStrength`, `discVisibility`, `stars` derived from altitude with
  smoothstep; weather cover and storm reduce visibility/shadow; lightning
  flash overrides direction/shadow strength and boosts horizon/zenith/tint
  toward lightning blue. Clear color packed RGBA; TEV colors are ABGR.
- `DayCycle_TintStage(stage)` writes the light tint into a TEV stage as
  `PREVIOUS * CONSTANT` (used by FX/rain/waterfx/water).
- `DayCycle_ShadowColor(r,g,b)` computes a TEV constant mixing 1 toward the
  supplied shadow tint by `shadowStrength`.

### Sky dome, sun/moon and stars (`scene.c`)

- Dome grid: 48 segments × 24 rings, radius 180, vertex-colored on CPU each
  frame from horizon→zenith gradient + glow around light direction + flash ion
  boost.
- Sun/moon disc: 24-step triangle fan tangent frame in the light direction,
  radius `0.042 * SKY_RADIUS * discVisibility`; colored by `light.disc`.
- Stars: 220 screen triangles generated once with random unit directions,
  size and brightness; colors recomputed only when stars visible; index count
  hides stars when `DayCycle_Get()->stars <= 0`.
- Sky uses `domeProgram` + rotation-only sky view matrix (UV/dome follows
  camera orientation, no translation).
- Additive `FX_Glow` halo: a shared radial glow mesh drawn as a camera-facing
  billboard at the sun/moon position when `discVisibility > 0`; glow radius
  scales with sky radius; fog state not applicable (uses FX shader).
- Sun/moon is drawn in `Scene_Render` before clouds; fog is enabled after sky
  via `Rain_Fog(true)` for world geometry.

### Terrain (`scene.c`)

- Grid: 64 × 64 cells over 120 × 120 m (`TERRAIN_CELLS=64`,
  `TERRAIN_SIZE=120`), 65 × 65 vertices, 24,576 triangles.
- Height function `terrainHeight(x,z)`:
  - Land (`z > SHORE_Z = 6`): base 0.5 m + dunes (`sin(0.22x+0.13z)` +
    `sin(0.11x-0.19z)`) scaled by `min(0.06*(z-6),1.4)` + Gaussian hill
    `4*exp(-((x-28)^2+(z-38)^2)/220)` + small detail waves.
  - Underwater (`z <= 6`): slope `0.5 - 3.5*(min((6-z)/12,1))` plus
    sandbars (`sin(0.55z + 1.5 sin(0.18x)) * sin(t*pi) * 0.45`) and detail
    fade.
- Vertex colors: dry sand (0.90,0.82,0.62) → wet sand (0.55,0.48,0.35) below
  y=0.3, grass blend on high dunes (z>14, y>0.9) with sinusoidal variation.
- `Scene_MeshHeight()` computes barycentric interpolation on the actual
  rendered terrain triangles (used by decals, footprints, etc.) while
  `Scene_TerrainHeight()` is the continuous analytic function used by
  physics, water depth, cloud/rain/sand checks. Keep both in mind for precise
  placement.
- Terrain indices are copied into `linearAlloc` and flushed; static VBO is
  created via `linearAlloc`.

### Contact AO baked into terrain (`bakeContact`)

Before terrain upload, `bakeContact(x, z, radius, strength)` loops all terrain
vertices and darkens vertex colors by `1 - strength * f²` with
`f = 1 - d²/r²` for `d < r`. Applied around:

- beach rocks (`radius ≈ 1.6 + rockRadius`, strength 0.24)
- palm roots (`radius 2.35`, strength 0.22)
- campfire/hearth (`radius 2.0`, strength 0.19)

It runs at initialization only; zero runtime cost.

### Props (`scene.c`)

All static props are merged into one VBO (`g_propsVbo`, up to 11,000 verts),
drawn with one `C3D_DrawArrays` call. Dynamic palms are a contiguous range
inside that VBO (`palmStart`..`palmEnd`) rebuilt only when storm/bent is active.

- **Rocks**: 7 sectors, three rings (buried base, shoulder, off-centre cap)
  with sinusoidal radius/rise; per-face flat colors (dark/mid/light); same
  generator for beach rocks and sea stacks.
- **Palms** (`PALM_COUNT = 6`): 7-segment bent 5-sided trunk with alternating
  ring shades and baked AO; 10 fronds per crown, each a folded strip of 4
  segments along a raised lighter midrib; 3 coconut octahedra; storm gust
  bends trunk (`sway`), droops/sweeps fronds and flutters them; crowns are
  exposed via `Scene_PalmCrown()` for storm leaves. Palm geometry is rebuilt
  in `Scene_Update` when storm strength > 0 or previously bent, then its
  vertex range is copied and flushed.
- **Beach umbrella**: pitched wooden pole, 20 curved coral/canvas panels
  with mid ring, drooping scalloped hem, pole height 2.35; analytic
  `Scene_UmbrellaHeight()` used for rain drop collisions.
- **Driftwood**: procedural log pieces; **starfish**: 5-arm star meshes
  placed at `(1.8, 11.0)` and `(-2.5, 9.5)`; **grass tufts**: up to 80 placed
  deterministically on dunes (`g_rngState=777`); **islands**: three low
  profiles at far ocean for horizon depth; **hearth**: 9 basalt ring rocks +
  5 tilted charred logs around `(FIRE_X, FIRE_Z)`.
- **Seagulls**: 3 birds × 24 verts (dynamic VBO); orbit circles at heights
  9–14 m, wings flap via sinusoidal parasagittal bend; updated every frame
  and cache-flushed.

### Fog / haze

- `Rain_Fog(true)` binds the mist LUT (clear-air visibility curve with near
  clear distance, storm/rain scaling); `Rain_Fog(false)` binds the identity
  clear LUT (see section 6.7).
- Fog color tracks `DayLight.horizon`, written directly to `GPUREG_FOG_COLOR`.
- Hardware fog is used for world geometry and water; HUD/particles/overlays
  get the identity LUT (or intentionally leave fog enabled only where
  intended). No per-fragment fog shader is needed.

---

## 9. Clouds and cloud shadows

### Cloud field (`source/clouds.c`)

- `GROUPS = 13` cloud groups, each with up to 10 lobes (`LOBES = 10`),
  8–10 groups of puffs in a 176 m repeating (`SPAN = 176`) world field at
  base attitude `BASE = 26 m`.
- Each cloud has position, lifetime 48–102 s, age, drift, stretch and lobe
  array; `spawnGroup()` creates three shapes (towering cumulus, elongated
  bank, small wisp) with lobed ellipsoid positions, aspect ratios, alpha and
  tone. Keeps open sky by rejecting placements within 29 m toroidally.
- `evolve()` grows/shrinks lobes continuously (birth/dissipation over 7 s),
  drifts with wind, stretches under rain cover; no popping since lobes are
  not randomized after spawn.
- Rendering gathers puffs around camera using toroidal wrapping (`±2` field
  repeats per puff), frustum culls, computes depth/fade, sorts back-to-front
  (`qsort`) unless Gas mode, and emits camera-facing billboards with tile UVs
  into one linear VBO (`LIMIT = 384` puffs max).
- Cloud puffs are colored analytically from horizon/tint, height shade, sun
  direction projection, rain cover and haze; alpha from cover and distance
  fade. They use a 128 × 128 RGBA8 mipmapped mask tile sheet (2 × 2 tiles of
  64 × 64 procedural noise masks with soft transparent gutters) so mipmapping
  doesn't bleed between silhouettes. Four noise masks are generated from
  octave value noise, radial edge mask and alpha smoothing.

### Cloud shadows

- A 128 × 128 `GPU_L8` `transmission` texture is rebuilt every 0.25 s:
  - CPU rasterizes lobe opacity into an 8-bit field using wrapped toroidal
    coordinates and smooth radial falloff (`opacity[]`).
  - Quantizes to `255 - ((opacity * strength) / 256)` where `strength` is
    `round(89 * shadowStrength)` (range 0–89 → up to 34% attenuation)
    and flushes the texture.
- `Clouds_Receive(location, stage)` computes two uniform rows projecting a
  world vertex along the sun ray to cloud altitude:

  ```c
  dx = light.x / light.y; dz = light.z / light.y;
  row0 = { 1/SPAN, -dx/SPAN, 0, (BASE*dx - windX)/SPAN };
  row1 = { 0, dz/SPAN, -1/SPAN, (windZ - BASE*dz)/SPAN };
  ```

  It binds `transmission` on texture unit 2 and modifies the given TEV stage
  to multiply `PREVIOUS * TEXTURE2`. Used on terrain (stage 3), character
  (stage 3), sand/water etc. If clouds/shadows disabled or strength 0, the
  stage remains a passthrough. The vertex shaders output cloud UV in
  `texcoord2`.

### Experimental PICA200 Gas cloud renderer (SELECT)

- Toggled at runtime with SELECT (`gas = !gas && initGas()`), off by default.
- `initGas()` creates a 128 × 256 RGBA8 render target and wraps its color
  buffer as an `RGBA8` texture `density` with nearest filtering; the buffer
  stores packed half-float accumulation data, not colors.
- `Clouds_Accumulate()` (before main pass) clears the target, draws cloud
  billboards with `GPU_FRAGOPMODE_GAS_ACC` + `C3D_FogGasMode(GPU_GAS)`, gas
  begin/deltaZ, then restores `GPU_FOG`.
- `Clouds_Draw()` in Gas mode uses `bindGas()`: a full-screen quad sampling
  `density` through a 9-entry stencil ramp (`GasLut_FromArray`) based on day
  light tint/rain cover/horizon, gas density inputs, accumulation max 4.0,
  attenuation 1.0, planar/view light factors and sun direction; draws with
  gas mode and restores `GPU_FOG`.
- **Caveat:** this mode still switches `GPU_FOG ↔ GPU_GAS`; keep the default
  standard clouds for hardware stability unless testing this experimental
  feature.

---

## 10. Character: mesh, animation, lighting and controls

### Procedural mesh (`character.c`)

- Coordinates in millimetres in joint-local space. A mesh section is a list
  of elliptical rings `{ y, rx, rz, z, material }`; a zero radius caps the
  mesh. `profile()` connects consecutive rings with sides (6–12) and computes
  smooth-ish per-strip shading and **face normals analytically** from the
  ring slope (no runtime normal recalculation from triangles).

  Normal formula for ring pair `lo → hi` at angle `(x=cos a, z=sin a)`:

  ```c
  dy = hi.y - lo.y;
  ny = (lo.rx - hi.rx)*x*x + (lo.rz - hi.rz)*z*z + (lo.z - hi.z)*z;
  inv = 1 / sqrt(dy*dy + ny*ny);
  n = { x*dy*inv, ny*inv, z*dy*inv };
  ```

- Materials palette (`SKIN, LINEN, SEA, TRIM, HAIR, STRAW, BAND`) with an
  explicit RGB palette; shading is `0.86 + 0.14*ny + 0.07*nx`.
- Sections: shirt/torso, head/hat (with hair blend on side/back rings),
  sleeves ×2, forearms ×2, shorts, calves ×2; plus two quads on the front
  head facets for dark eyes (`addEyes`) slightly clear of the face.
- **Baked AO** in bind-pose vertex colors: under hat brim (`1 - 0.23*y/220`),
  collar (`0.82`), sleeve cuffs (`0.76`), shorts cuffs (`0.76`), shorts under
  waist (`0.84`). Zero per-frame AO cost.
- Bone hierarchy (`Bone` array, 11 bones incl. root): torso, head, upper/lower
  arms L/R, upper/lower legs L/R. Offsets and parents define bind pose.
- Mesh count: `buildBindPose()` allocates capacity dynamically from ring
  counts; `firstVertex[]` stores per-bone vertex ranges so skinning and leg
  shadow projection can slice the array.

### CPU skinning, animation and normals

- `computeBoneMatrices()` builds row-major 4×4 world matrices:
  root = `Translate(g_pos) * RotY(facing)`; each bone local =
  `Translate(offset) * RotZ * RotX * RotY` (row-major `matMul`), world =
  parent world * local.
- `updateAnimation()` blends walk by `moveAmount = min(moveSpeed/0.90,1)`;
  walk phase speed `5.2 + 2.2*moveSpeed` scaled by `min(moveSpeed/1.1,1)`;
  air blend eases toward `g_jumping`; idle breathing/sway uses a phase;
  legs alternate sinusoidal swings, knees bend backward only, arms counter-
  swing and spread out in air; torso leans, head counter-rotates.
- `skinVertices()` loops bones and vertices:
  - transforms bind-pose position by bone matrix,
  - at each triangle start (`idx % 3 == 0`) rotates the face normal by the
    bone's upper-left 3×3 for both normal stream (if `g_normals`) and rim,
  - **rim light** (if ZR details enabled): computes view direction from
    camera to bone origin, `edge = 1 - |N·V|`, `rim = 0.42 * edge² *
    sun.shadowStrength * max(0, N·sun.direction)`, adds `rim * sun.specular`
    to vertex color,
  - writes posed colors and positions directly into the linear `g_vboData`,
  - calls `Campfire_ProjectLegs` on the leg range for local shadows,
  - flushes the posed VBO and, for point lighting, the normal stream.
- If `linearAlloc(g_normals)` fails, `Character_Init` falls back to
  `sky_shbin` and skips normal attribute setup; the campfire point light then
  uses its uniform warm-tint fallback.

### Rendering

- **Shadow pass**: `Character_RenderCaster()` draws `g_vboData` with the
  shadow shader via `Shadow_DrawCaster`.
- **Main pass**: `Character_Render()`:
  - binds character program, attributes 0=pos,1=color,2=normal (if present),
    two VBOs (`g_vboData` stride 24/2 attrs `0x10`, `g_normals` stride 12/1
    attr `0x2`),
  - resets all six TEV stages to passthrough then stage0 = `PRIMARY_COLOR`
    replace,
  - sets projection/view, `Shadow_Receive(uLoc_lightUV)` (TEV shadow tint +
    Shadow2D blend), `Clouds_Receive(uLoc_cloud, 3)` (cloud transmission
    multiply), then `Campfire_LightCharacter(g_pos, g_normals != NULL)`,
  - depth test `GPU_GREATER`/write all, cull none (mixed winding faces),
    `C3D_DrawArrays(GPU_TRIANGLES,0,g_vertCount)`, then unbinds lighting env.
- **Reflection pass**: same `Character_Render()` with reflection camera
  matrices; VBO data is identical for all three passes in the frame.
- **Campfire point light on character** (`campfire.c`):
  - When `fire` exists and point light is enabled, `Campfire_LightCharacter`
    checks distance to fire `(FIRE_X,FIRE_Z)` with cutoff `RADIUS+1`
    (RADIUS 5.6 m). Inside, it computes the flickering light's view-space
    position, updates `C3D_LightPosition/Diffuse/Ambient` with warm power,
    calls `C3D_LightEnvBumpMode(&fireEnv, GPU_BUMP_NOT_USED)` and binds
    `fireEnv`, then sets TEV stage 4 RGB to add
    `PRIMARY_COLOR * FRAGMENT_PRIMARY_COLOR` (point-lit color) with
    `MULTIPLY_ADD`.
  - Outside radius (or if point light toggled off), within `RADIUS` it falls
    back to a uniform warm tint constant in TEV stage 4 via
    `C3D_TexEnvColor(..., warmth(...))`; beyond `RADIUS+1` it returns without
    changing TEV.
  - **ZL** (handled in the main loop before simulation) toggles the campfire
    point light (`Campfire_TogglePointLight()`). When off, `character.c`
    switches to the simpler `sky_shbin` pos+color program (no normal
    attribute, no `normalquat` output), `skinVertices()` skips writing and
    flushing the normal stream, and the uniform warm-tint TEV path is used.
    This makes the toggle both a visual fallback and a real performance
    comparison against the fragment-lit path. Default is on.
- TEV/lighting interactions to preserve: `character.v.pica` outputs
  `normalquat`; fragment lighting requires clean shared lighting registers
  (section 6.6); all TEV stages are reset so previous water ProcTex state can
  never leak.

### Movement and controls (`Character_Update`)

Camera-relative analog movement with acceleration/deceleration:

| Constant | Value | Meaning |
|---|---|---|
| `MOVE_SPEED` | 3.6 | max horizontal speed (m/s) |
| `GROUND_ACCEL` / `GROUND_DECEL` | 23 / 28 | m/s² on ground |
| `AIR_ACCEL` / `AIR_DECEL` | 9 / 1.8 | m/s² steering vs drag in air |
| `TURN_SPEED` / `AIR_TURN_SPEED` | 15 / 9 | facing interpolation rate |
| `JUMP_SPEED` / `WATER_JUMP_SPEED` | 6.1 / 5.5 | initial upward speed |
| `GRAVITY` | 18 | m/s² |
| `JUMP_BUFFER` | 0.13 s | remembered jump press before landing |

- Reads circle pad with 0.15 deadzone, maps direction to camera yaw
  (`right=(cos yaw,-sin yaw)`, `up=(-sin yaw,-cos yaw)`), analog magnitude
  drives speed.
- Character turns toward stick direction immediately, not velocity.
- World bounds clamp `x,z` to ±25 m.
- Ground height from `Scene_TerrainHeight`; feet offset `LEG_LENGTH = 0.82`
  (upper 0.42 + lower 0.40). Water wet test uses hysteresis:
  `z < SHORE_Z+1` and `contactDepth > 0.10` (or already wet and
  `groundY < -0.02`).
- Buoyant rest height in water: `max(ground+0.82, waterY - 0.9 + 0.82)`.
- Jump: variable height (release A during rise halves upward speed once);
  `waterImpact` triggers once when descending through the surface; buffered
  jump auto-fires on landing.
- Every frame fills `CharacterState` (position, world velocity from delta,
  `inWater`, `waterImpact`) and sends to `Water_SetCharacterState`; WaterFX
  consumes it for ripples/wake/splashes.
- Footprints: landing on sand from water/air stamps both feet; walking stamps
  when the walk cosine crosses zero and actual XZ displacement occurred,
  using alternating foot side and stride `0.27 * moveAmount`.
- Character starts at `(0, 1.32, 10)` facing the ocean (`facing = π`).

---

## 11. Ocean shader and water simulation

### Mesh and attribution

- Water mesh: `WATER_GRID_CELLS = 96` → 97 × 97 = 9,409 vertices, 96 × 96 × 6
  = 55,296 u16 indices. Vertex format: `pos[3]` (x, 0, z) + `depth` (11th
  attribute: float depth), stride 16 bytes.
- `gradeCoord(i)` concentrates grid resolution around the playable surf and
  spreads cells toward the horizon:

  ```c
  u = -1 + 2*i/96;
  return (0.102 + 0.055*u^2 + 0.843*u^8) * u * 220.0f;
  ```

- Cells are grouped into 8 × 8-cell tiles in index order so the shadow overlay
  can skip tiles outside the shadow projection using `Shadow_CoversWater`.
- Still-water depth attribute: `WATER_LEVEL(0) - Scene_TerrainHeight(x,z)`,
  clamped outside the 120 m terrain coverage (beach side sinks, ocean stays
  deep).
- VBO and u16 index buffer live in linear memory and are flushed at init.

### Wave definitions (`initWaves`)

| Wave | Direction (normalized later) | Amplitude | Wavelength (k=2π/λ) | Speed | Phase |
|---|---|---|---|---|---|
| 0 | (1.0, 0.3) | 0.40 m | 32.0 m | 1.2 | 0.0 |
| 1 | (0.6, -0.8) | 0.31 m | 13.5 m | 1.8 | 1.7 |
| 2 | (-0.3, 0.95) | 0.19 m | 5.8 m | -1.65 (toward beach) | 4.2 |

- `swell = 1 + 1.45 * Storm_Strength()` multiplies amplitude in both CPU and
  GPU. `g_time += dt * (1 + 0.78 * gust)` and `detailTime += dt * (1 +
  1.9*rainIntensity + 1.65*gust)`.
- Vertex shader phase:
  `phase = k * dot(dir, xz) + (speed*k)*time + phaseOffset`; sine uses a
  parabolic approximation matching CPU `waveSin(phase)` (wrap to
  `[-π,π]`, `4/π² * p*(π-|p|)`). Keep the two in sync if modifying waves.
- Depth attenuation `att = max(depth*0.25 + 0.10, 0.10)` flattens waves in
  shallows (prevents water flooding the beach).
- Analytical normals accumulated from wave slopes and normalized; ripple and
  bow wake add height/normal contributions.

### CPU wave height (`Water_GetHeight`)

- Used by character floating, water FX, rain splashes, foam and shore contour
  queries so everything rides the same surface as the GPU water.
- Recomputes attenuation, 3 waves in `float`, `swell`, `g_time` and the
  interaction ripple:
  - `g_ripple` is a single impulse slot `(x,z,age,strength,life)`; impact
    spawns it at 1.5 strength / 0.82 s life.
  - When no impact active, `g_wakeX/Z` tracks the bow-wave direction (0.71×
    normalized velocity) and `g_ripple.x/z` follows the character; strength
    target `min(speed/3.5,1) * (0.84 + 0.46*immersion)`, smoothly decays when
    stopping.
  - Ripple height = `RIPPLE_AMPLITUDE(0.21) * rippleStrength * 1/(1 +
    dist²*DECAY(0.29) + 3*front²) * sin((dist + along)*FREQUENCY(2.55) -
    age*SPEED(6.5))`, with `front=max(0, along)` and minimum distance clamp.
  - `rippleStrength()` handles impact envelope `min(1,10t)*(1-t)` or wake
    strength when no impact.

### Ocean shading pipeline

1. **Vertex shader**: displacement, normals, view/projection, reflection UV,
   normal quaternion, per-vertex color/alpha, detail UV, cloud UV, shadow
   branch. It writes all outputs fully (section 6.1).
2. **Fragment lighting (Dual Specular)**:
   - `C3D_LightEnvInit(&g_lightEnv)`, material ambient/diffuse 0, specular0
     0.88, specular1 0.18, no emission.
   - One directional sun/moon light (`C3D_LightPosition` with w=0 from
     world light direction transformed by view; specular0/1 updated from
     `DayLight.specular`).
   - `LightLut_Phong(&g_lutPhong, 284.0)` → `GPU_LUT_D0` with input `NH`
     (tight highlight).
   - `LightLut_Phong(&g_lutSheen, 32.0)` → `GPU_LUT_D1` with input `NH`
     (broad sheen).
   - `LightLut_FromFunc(&g_lutFresnel, waterReflectance, 0, false)` with
     input `NV` → `GPU_LUT_FR` and `C3D_LightEnvFresnel(
     GPU_SEC_ALPHA_FRESNEL)`, where
     `waterReflectance(nv) = 0.095 + 0.735*(1-nv)^5`.
   - When detail texture exists: `C3D_LightEnvBumpSel(&g_lightEnv, 1)` and
     `C3D_LightEnvBumpNormalZ(&g_lightEnv, true)`; BumpMode is
     `GPU_BUMP_AS_BUMP` if detail ready else `GPU_BUMP_NOT_USED`, and must be
     re-applied before binding (section 6.6).
   - The fragment secondary color (D0 + D1 weighted by LUTs/Fresnel) is
     added in TEV (stage 2 in reflection mode, stage 1 without reflection).
3. **Reflection**:
   - `g_reflTarget` rendered after main pass; before sampling, `C3D_TexFlush`
     invalidates cache for the wrapped color buffer, binds as texture unit 0.
   - Sampler wraps the RTT buffer with `GPU_TEX_PROJECTION` (Projection2D)
     and linear filtering/clamp wrap, copied from a temporary dummy texture
     for lod/border fields (workaround for
     `C3D_RenderTargetCreateFromTex` not working in Azahar).
   - TEV reflection mode:
     - stage0: RGB = texture0 (reflection), alpha = primary alpha (vertex
       transparency).
     - stage1: interpolate between reflection (PREVIOUS) and water color
       (PRIMARY) using factor `FRAGMENT_SECONDARY_COLOR` alpha
       (`opticalWater` on) or constant gray 0x55555555 (comparison mode);
       alpha stays previous.
     - stage2: RGB = PREVIOUS + FRAGMENT_SECONDARY_COLOR (specular);
       alpha passthrough.
     - stages3-4 passthrough; stage5 gets detail/ProcTex additions.
   - Without reflection texture (initial frame or unavailable): stage0 =
     primary water color, stage1 = PREVIOUS + fragment secondary, rest
     passthrough.
   - `opticalWater` (default true; toggled by `Water_ToggleOptical()` via the
     right touch half) controls both the previous frame reflection matrix
     projection and the fresnel-driven reflection blend; when off, uses the
     current reflect matrix and fixed 1/3 blend.
   - `tint.w` is 0.18 when optical reflection active else 1, reducing double
     sky reflection in the final water color.
4. **Water detail texture** (`g_detail`):
   - 128 × 128 RGBA8 mipmapped, generated from periodic sine harmonics with
     bent crests and rough envelopes; RGB encodes three signed perturbation
     channels around 128, alpha carries signed luminance around 0.5.
   - Bound to texture unit 1, sampled via `texcoord1` (`detailUV` scrolling
     base plus wave detail motion), applied in TEV stage 3 with
     `GPU_ADD_SIGNED` and alpha (`GPU_TEVOP_RGB_SRC_ALPHA` on the texture
     channel) to break up flat shading.
5. **ProcTex water ripples**:
   - `SurfaceNoise_BindWater(detailTime)` resets TEV stage 5, configures the
     hardware ProcTex noise on unit 3 using `texcoord1` (`bindPattern(1,
     &sea)`), with moving phase/frequency, and sets stage 5:
     `RGB = PREVIOUS * TEXTURE3` with `GPU_TEVSCALE_2`. `SurfaceNoise_End()`
     disables ProcTex after the draw, and `Water_Render` resets stage 5.
6. **Per-vertex color contributions**:
   - Deep/shallow mix from depth; Schlick fresnel sky reflection;
   - shoreline foam; whitecaps thresholds using `breakers` uniform
     (0.235, 0.094, 1.56*Storm_Strength) and depth;
   - crest backlighting: `sunDir` dot view + crest height * `shadowStrength`
     (when ZR details enabled) adds `shallowDiff` turquoise glow;
   - distance fog to `skyColor`.
7. **Alpha/depth**:
   - Alpha = `clamp(depth*0.35 + 0.15)` plus fresnel/foam/fog up to 1,
     multiplied by `clamp(6*depth,0,1)` dry-land mask.
   - Depth test `GPU_GREATER`, write all, alpha blend
     `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` both color and alpha; cull none.
   - `drawTiles(false)` batches adjacent 8×8 tiles, rejecting boxes outside
     the camera frustum with margins for waves, ripples and shoreline sink.
8. **Water shadow overlay**:
   - After the main water draw, disable fog, call
     `Shadow_BeginWater(uLoc_reflectProjView)`; if active it binds the
     shadow map on unit 0 and sets equal-depth multiply blend.
   - Reuses the same index buffer and water program with `timeConst.w = 1`
     (shadow branch) and rebinds the shadow UV matrix into the uniform slot
     used by the shader's shadow path (`reflectProjView`); `drawTiles(true)`
     emits runs of 8×8-cell water tiles only where `Shadow_CoversWater` is
     true. Restores opaque blend at the end of `Water_Render`.

---

## 12. Water particles, wake, shore foam and rain

### Particle system (`waterfx.c`)

- Bounded CPU pools share one dynamic VBO with a separate indexed shore draw using
  `FXVertex` and the shared `fx` shader:
  - `MAX_SPRAY = 128` droplets, each 12 vertices (4 triangles): camera-facing
    streak fans oriented along projected velocity;
  - `MAX_FOAM = 120` foam patches, each 18 vertices (6-triangle ring fan),
    textured with a 128 × 128 RGBA8 mipmapped repeating cellular foam lace
    mask;
  - `MAX_RINGS = 3` splash rings (32 segments × 2 bands × 12 verts);
  - `SHORE_STEPS = 160` shoreline foam ribbon (644 vertices, 2,880 static
    indices). The ribbon refreshes after 32 ms using cached depth profiles;
    other effects can update every frame without rewriting the ribbon.
  - `MAX_LEAVES = 28` storm leaves blown from palm crowns;
  - `WAKE_SAMPLES = 36` persistent wake chain (2 sides × 4 bands).
- Maximum vertex buffer `MAX_FX_VERTS` = 6,956 vertices, allocated once.

### Emission and simulation

- **Bow wake & spray**: when `state.inWater` and horizontal speed > 0.12,
  spray rate `dt * speed * 24` (cap 6/frame) emits droplets off both sides
  using lateral normal; foam rate `dt * speed * 7` (cap 5/frame) emits paired
  foam along the sides, strength scales with `speedT = min(speed/3.5,1)`.
- **Entry burst**: on `state.waterImpact` (descending through surface), 38
  spray particles radial + 10 foam particles + a splash ring (1.55 life),
  with inherited horizontal velocity.
- **Ballistic spray**: gravity 9.81 m/s², storm gust wind acceleration
  5.2*gust; impacts with water can spawn a small lingering foam footprint
  (20% chance); droplets expire on surface or lifetime.
- **Foam**: drifts with initial velocity and drag, follows `Water_GetHeight`
  +0.035; disabled if stranded above dry terrain.
- **Wake chain** (`WAKE_SAMPLES = 36`, life 1.95 s): records samples based on
  swimming distance (>0.35 m/s), keeps old headings after turns, connects
  only when turn angle cosine >0.68 and within 1 m; `emitWake()` emits two
  expanding ribbon trails whose width grows with age (`.21 + t*.28`),
  thickness/spread expand over age and strength, fade alpha `(1-t²)` with
  sinusoidal ripple, colored dark teal at core edges and white at center;
  each side's 4 bands are connected with `connectEdges()` (12 verts/band →
  6 triangles). This produces the persistent curved V-shaped wake.
- **Shore foam**: `initShore()` finds the actual sand/water contour along X
  (−40..40 m in 0.5 m steps) by 10-step binary search on
  `Scene_TerrainHeight < 0` around `SHORE_Z=6`. Each frame `emitShore()`
  builds a 4-band ribbon at the animated shoreline over `Water_GetHeight`:
  front = contour + 2.4*wave − 0.08 + 0.12*wash; width `0.86 + 0.24*wash +
  0.16*fringe + 0.58*gale`; alpha fractions `{0,1,0.66,0}` and animated UVs
  scrolling along world coordinates; storm increases width/strength. UVs
  sample the cellular mask into broken white foam edges.
- **Splash rings**: expanding ring `radius = 0.23 + age*(0.85+strength)`,
  2-band strip with bright center and darker outer edges, life 1.55.
- **Storm leaves**: spawned from random palm crowns only during gusts
  (budget `dt*9*gale²` capped 1.5/frame), spin/drift/fall, killed on terrain
  contact, drawn as two small textured (no texture, colored) leaf triangles.
- **Breakers**: storm emits foam/spray at high wave crests sampled via
  `Water_GetHeight`/depth (rate `dt*44*gale`, cap) within −19..0 m relative
  to character, depth >0.08 required, crest height threshold
  `0.13*depth + 0.035`.
- **Foam mask**: generated at init as a repeating cellular noise network:
  64 Voronoi-like cells in 128 × 128 RGBA8 mipmapped texture; near-zero
  distance between nearest cell centers produces opaque lace lines, with
  bubbles inside; corners at (0,0)/(127,127) forced opaque so UV (0,0) makes
  solid spray/ring triangles opaque; repeat wrapping + linear mip filtering.
- Rendering binds `g_foamMask` to unit 0 and uses TEV stage0:
  RGB = primary color replace; alpha = primary alpha * texture0 alpha if mask
  exists; `DayCycle_TintStage(1)` multiplies tint by previous; alpha blend
  `SRC_ALPHA/ONE_MINUS_SRC_ALPHA`; depth test greater, color write only;
  light env unbound; cull none. If `MAX_FX_VERTS` exceeded, extra triangles
  are skipped safely.

### Rain (`rain.c`)

- `DROPS = 896` streaks; `HITS = 96` splash events.
- Drop state: position in a 21 m half-box around a point 7 m ahead of the
  camera, falling speed 7.8–12.2 m/s, size, storm wind drift
  (`wind = 3.2 + 1.4*gust + 9.5*Storm_Gust`), toroidal wrap around camera.
- Each drop is tested for visibility in view space; draws one 3-vertex
  streak with shutter width and alpha scaled by intensity/visibility; storm
  tilts streak (`-wind*shutter`, fall speed, lateral) and widens.
- Collision surfaces below y<7: terrain mesh (`Scene_MeshHeight`), umbrella
  (`Scene_UmbrellaHeight`), sea `Water_GetHeight` when ground<0.26 and wave
  height threshold; impact classified as sea / puddle / ground:
  - sea or puddle → expands a textured 2×2 ring splash quad using `ripple`
    texture (generated 32×32 radial ring with soft edge; corner transparency
    + opaque corners trick) for 0.25–0.34 s;
  - all hits → two small vertical splash streak triangles (for 0.125 s).
  - Puddle classification uses `Sand_HasPuddle(x,z)`.
- `ripple` 32 × 32 RGBA8 texture generated at init, repeated/linear.
- Weather state machine: D-Pad Up toggles rain on/off (during storm switches
  to rain); D-Pad Left toggles storm; cover smooths 0..1 over ~3 s; wind and
  intensity respond to storm gust; wetness rises with rain intensity
  (`+dt*0.34*intensity`) and dries (`-0.052*dt`), clamped 0..1. `Rain_Cover`,
  `Rain_Intensity`, `Rain_Wetness` feed sky, water, sand, clouds, palm wind.
- `Rain_Destroy` clears up to 4 NDSP channels (rain 0/1, thunder 2, wind 3),
  exits NDSP, frees PCM buffers and storm sound buffers.

---

## 13. Wet sand, puddles and shoreline detail

### Wet-sand shader (`Sand_Bind` in `sand.c`)

- `Sand_Init` allocates a `Surface` array (normal + water retention) for every
  terrain vertex, computes it from neighboring terrain heights:
  `slope = dx²+dz²`, `inv = 1/sqrt(1+slope)`, basin curvature
  `left+right+back+front-4y`, retention = `clamp(0.90 + 1.6*basin - 4*slope)`,
  sand mask from terrain color blue channel, shore mask from height. Only
  retention * sand * shore is stored as the per-vertex scalar.
- When `wet > 0`, `Sand_Bind(wet, puddles)` binds the `sand` shader on top of
  the terrain draw with second VBO `surface` (4 floats: nx,ny,nz,retention)
  and sets uniforms:
  - `projection`, `view`, `eye` (camera pos + patch scale), `light` (sun dir +
    0.87*shadowStrength),
  - `damp = (0.36,0.41,0.43,sqrt(wet))` for puddle mode, or
    `(0.38,0.34,0.27,sqrt(wet))` for soft wet film mode (D-pad Right toggles
    puddles on/off).
  - Shadow/cloud receives, binds `mask` 128 × 128 RGBA8 mipmapped procedural
    wet mask to unit 1; sets up TEV stages for wet/sand response; returns true
    so `Scene_Render` sets fog etc.
- `mask` is built from multi-octave periodic value noise and fine grain:
  channel semantics (packed as `((grain<<24)|(coverage<<16)|(gloss<<8)|shine)`):
  coverage 13% + 87% film + edge terms; gloss pattern; fine grain variation.
  Puddle detection `Sand_HasPuddle`: requires `puddleWet >= 0.44`, samples
  `mask` pixel at world XZ tile and multiplies by `Surface.retention`, then
  `coverage * retention * wet > 0.42`. Used by rain splashes to classify
  puddle impacts.
- TEV stages for wet terrain reuse the alpha channel to carry film
  reflectance: stage 0 mixes texture/detail and shadows, alpha path computes
  reflectivity; stage 1 modulates alpha with primary color; stage 2 applies
  wet mask texture and puddle threshold; stage 3 fades patches as `wet`
  decreases; stage 4 interpolates sky reflection color; optional stage 5
  adds sparkle if puddles enabled.
- `Sand_DrawReflections(wet, indices, count)` (only when film & puddles &
  wet > 0.20):
  - Uses the wrapped reflection image captured by `Sand_CaptureReflection()`
    (same 128 × 256 RTT as water; captured after each reflection pass so
    matrices match that image).
  - `mirrorUV` built from `projection * reflectView` with
    `0.5*(row + w)` homogeneous coordinates (`mirrorUV.r[2/3]` = w row) to
    project the mirror onto the sand.
  - Overwrites `lightUV` uniform with `mirrorUV`; binds mirror texture unit 0;
    resets all six TEV envs, sets stage0 RGB = texture0, alpha =
    primary alpha * texture1 alpha (mask); stage1-2 scale by wet strength;
    disables fog for the overlay; draws same terrain indices at equal depth
    with alpha blend `SRC_ALPHA / ONE_MINUS_SRC_ALPHA`; restores blend/depth
    and fog. Because the RTT is half-res, puddles have soft low-res
    reflections.

### Shoreline detail / caustics (`Sand_DrawDetail` + `shore.v.pica`)

- Always drawn when ZR details enabled, over the terrain rows covering the
  sandbars and playable beach (from row `TERRAIN_CELLS/2 - 4`, 20 rows of 64
  cells; indices are the terrain index buffer offset so it covers the surf
  and first dunes without processing the whole 120 m terrain).
- `initDetail()` generates a 128 × 128 RGBA8 mipmapped texture:
  - R/G/B = caustic/ridge intensity function (`caustic(x,y)` using jittered
    cell centers/warped coordinates), A = grain value (`0.75*noise +
    0.25*coarse`). Sampled at three UV sets by `shore.v.pica`: static grain
    and two drifting caustic layers (`drift` uniform uses time in
    `svcGetSystemTick` seconds, wrapping mod 100 s; `scale`, `strength`
    from day/shadow and wetness).
- TEV: binds the detail texture to units 0,1,2; stage0 combines texture 0
  with shadow/shore color and optionally texture3 (ProcTex sand ridges) via
  `GPU_INTERPOLATE` + alpha ops; stages 1 and 2 add the two moving caustic
  textures with `GPU_MULTIPLY_ADD` (double modulation preserves shadows; grey
  0x808080 is neutral); additive `DST_COLOR/SRC_COLOR` blend at equal depth;
  fog temporarily disabled for the overlay, restored afterwards; calls
  `SurfaceNoise_BindSand()` / `SurfaceNoise_End()` for ProcTex ridges.
- `surface_noise.c` builds the shared sand ridge pattern in the second half
  of the 256-entry ProcTex color table; uses static `grain` texcoord0
  coordinates with `grainOffset(16,0,0,0)` to keep the mirror seam away from
  the playable beach; toggled by left-half touch.

---

## 14. Campfire and projected firelight

### Simulation and mesh (`source/campfire.c`)

- Position `(FIRE_X=-2.45, FIRE_Z=11.65)`, base height sampled from terrain
  mesh (`Scene_MeshHeight`), radius `RADIUS=5.6 m`.
- Animated fire mesh (`FLAMES=7`, `SIDES=5`, `SPARKS=12`) written to a single
  dynamic linear VBO `fire` and flushed:
  - 7 flame tongues (one tall central + 6 around) with flickering height
    `h = (i?0.53:0.89)*(flicker + 0.19*wave)*(1-0.42*rain)`, wind/storm bend
    and sway, colored gradient orange/yellow; 5-sided tapered shell per flame
    (2 triangles per side between low ring/mid ring/tip = 15 tris × 3).
  - 12 embers/sparks rising sinusoidal paths with time, width shrinking with
    age, warm colors, 3 triangles each.
- `power = flicker * (1 - 0.45*rain) * (1 - 0.72*dayTintRed)`; flicker =
  `0.88 + 0.07 sin(13t) + 0.05 sin(23t)`; `flameTime` advances by dt and wraps
  at 100 s.
- Draws in two additive passes:
  1. **Ground/prop lighting** (`lit` static VBO plus dynamic ground-light
     texture): projected ground light mask (`groundLight` 128 × 128 L8),
     drawn at equal depth with additive blend; applies warm tint per vertex
     color.
  2. **Fire mesh**: `FX_Bind(fire)` with primary color replace/additive
     blend; plus `FX_Glow` halo at fire position.

### Projected ground-light mask

- `staticLight` 128 × 128 L8 base built in `Campfire_Init`:
  - `falloff` texture: radial function `pow(max(0,1-r²),2)/(1+5r²)` stored
    in 8-bit; used as a point-light distance attenuation approximation and
    projected shadow mask modulation.
  - `project(mask, mesh, count, dx, dz, height)`: for every triangle of a
    caster mesh whose vertex is below the light plane height, projects it
    from the low light `(FIRE_X+dx, base+height, FIRE_Z+dz)` onto the local
    sand plane; scanline rasterizes projected triangle (barycentric edge
    intersection per row) and copies falloff-based shadow coverage into the
    mask. Used for static occluders (rocks, logs, hearth props) averaged over
    6 emitter samples around the flame for softer shadows.
  - `groundLight` texture is the union of static prop shadows; updated every
    frame by `Campfire_ProjectLegs()` from the character's posed leg vertices
    (from `firstVertex[BONE_LEG_L_UP]` onward) using moving emitter offset
    (flame sway/gust) and height `.48 + .035*sin(13t)`; copies static mask
    then projects legs; texture is flushed.
- Drawing ground light:
  - `receivers()` filters terrain triangles and prop triangles intersecting
    the fire bounding square (`±RADIUS`), generating `lit` vertices (copies
    positions, multiplies vertex colors by a vertical distance falloff
    `1/(1+y²)`, sets UV into the ground-light texture) — static VBO.
  - Additive blend `ONE/ONE`; depth test `GPU_EQUAL`/color write; texture
    `groundLight` on unit 0 (if shadows enabled) or `falloff` for the glow
    base; TEV stages 0-1 modulate primary/vertex color by texture and warm
    constant `warmth(power)`; fire mesh drawn after.

### Character point light (`fireEnv`)

- `fireEnv` is a separate `C3D_LightEnv` with a single point light `point`.
- `LightLutDA_Create(&attenuation, fireFalloff, 0, RADIUS, RADIUS, 0)` where
  `fireFalloff(d, radius) = (1 - (d/radius)²)² / (1 + 5*(d/radius)²)`;
  `C3D_LightDistAttn(&point, &attenuation)`.
- In `Campfire_LightCharacter`:
  - if `!fire` return; distance from character to fire > `RADIUS+1` return;
  - if point enabled && hasNormals: update point position/diffuse/ambient
    from animated fire position and warm `power`; call
    `C3D_LightEnvBumpMode(&fireEnv, GPU_BUMP_NOT_USED)` + bind; TEV stage 4
    RGB = `PRIMARY_COLOR * FRAGMENT_PRIMARY_COLOR + PREVIOUS` (`MULTIPLY_ADD`);
  - else (point disabled or no normals) if within `RADIUS`: use uniform
    warm TEV stage 4 constant tint `warmth(power*falloff(distance))`
    multiplied add; no lighting env;
  - if outside `RADIUS+1`: return without touching TEV stage 4.
- `Campfire_TogglePointLight()` flips `pointEnabled`; **ZL** toggles it from
  the main loop before simulation. The character renderer additionally
  switches to the simpler pos+color shader and skips normal upload when
  `pointEnabled` is false (section 10). `Campfire_Update` runs even in daytime
  (power reduced by day tint).

---

## 15. Shadows and reflections

### Shadow map (`source/shadow.c`)

- `MAP_SIZE=512`, `MAP_SPAN=32.0f`, `DEPTH_SPAN=160.0f`; target is RGBA8
  without a depth buffer; color buffer wrapped as `C3D_Tex map` with
  `GPU_TEX_SHADOW_2D` + `GPU_TEXTURE_SHADOW_PARAM`, `border=0xffffffff`,
  linear filter, clamp-to-border; shadow comparison uses Shadow2D hardware.
- `updateMatrices()`:
  - `LookAt` from sun/moon direction to origin, orthographic light clip
    box; snaps translation in the light basis to texel grid
    (`round(center * MAP_SIZE/MAP_SPAN)`) to prevent shadow swimming.
  - Scale rows x/y by `2/MAP_SPAN`; build `lightUV` from `0.5*row + 0.5`.
  - Compress Z for PICA's `[-1,0]` clip depth (`1/DEPTH_SPAN`, offset
    `-0.5`) and reverse `lightUV` z accordingly; lightClip.w = 0 row for
    orthographic w? Actually `lightUV.r[3] = lightClip.r[3]`.
- `Shadow_Render()`:
  - Y toggles `enabled`; only active when `enabled && shadowStrength > 0`.
  - Clears shadow target to 0xffffffff, binds target; sets shadow shader
    program, lightClip matrix, attr 0 pos + attr 1 color (3 floats), resets
    all 6 TEV stages (stage0 primary replace), cull none, depth test off,
    `C3D_FragOpMode(GPU_FRAGOPMODE_SHADOW)`, `C3D_FragOpShadow(0,1)`;
  - `Scene_RenderCasters()` draws props and gulls; `Character_RenderCaster()`
    draws character; splits command list. Restores GL fragment mode/depth.
- `Shadow_Receive(matrixLoc)`:
  - Always calls `DayCycle_TintStage(2)` (so shadows still affect models at
    day/night when map disabled);
  - if not active returns false;
  - binds shadow map unit0, `C3D_TexShadowParams(false, 0.085/DEPTH_SPAN)`,
    sets `lightUV` uniform at `matrixLoc`; `C3D_LightEnvBind(NULL)`;
  - TEV stage0 multiplies primary color by shadow-tinted constant
    (`DayCycle_ShadowColor(0.53,0.60,0.70)`), stage1 interpolates between
    lit/shaded using Shadow2D texture0 visibility, so receiving models get
    hardware-projected shadows without fragment shaders.
- `Shadow_BeginWater(matrixLoc)`:
  - If active, binds map/shadow params, resets all 6 TEV stages, stage0
    interpolates between shadow tint constant and white by texture0, equal
    depth test, blend `DST_COLOR/ZERO` (multiply visibility into existing
    water pixel); used with `drawTiles(true)` in `water.c` to skip tiles
    outside the map.
- `Shadow_CoversWater(x0,z0,x1,z1)` conservative box-vs-light basis test
  including wave drift/height margin, used to batch water index tile draws.

### Planar reflection details

- Reflection target 128 × 256 (power-of-two required for texture sampling;
  half resolution saves cost; linear filtering hides pixels).
- Reflection image is sampled by water in the **next** frame (and puddles get
  the copy captured after the pass); clear color uses sky RGB with alpha 0
  so puddle coverage mask alpha marks actual models.
- `Water_SetReflectionSource(target)` wraps `target->frameBuf.colorBuf` as
  `C3D_Tex` without copying (zero-copy). It initializes a dummy 8×8 texture
  to copy sampler `param`/`lodParam`/`border`, then replaces texture mode with
  `GPU_TEX_PROJECTION`, linear filter, clamp-to-edge, and flushes before each
  sample in `Water_Render`.
- `Sand_CaptureReflection(target)` creates its own `mirror` wrapper around the
  same reflection target buffer and stores `mirrorUV` from the clip matrix so
  puddle reflections follow the previous frame's RTT and camera.
- Reflections lag by one frame by design (cannot sample the RTT while
  rendering to it); detachment during fast camera orbit is minimized by using
  the previous frame projection matrix for water reflection UVs and keeping
  captured matrices.
- No oblique near-plane clip exists on PICA200; terrain is skipped in the
  reflection pass and the manual world clip plane `Y >= 0` clips any mirrored
  geometry below sea level.

---

## 16. Footprints

- State: `COUNT=32` prints stored in a ring buffer; each has world x/z, y,
  orthonormal tangent basis (`u`, `v`), wetness, life (7 s), 9 height samples
  for local terrain slope, `fresh` flag.
- Footprint shape (`depth(x,y)`): implicit SDF union of 8 ellipses on the
  right foot: heel, outer arch, ball, and five toe pads, producing a soft
  footprint mask in a 16 × 32 texel tile.
- Atlas: 128 × 128 RGBA8 texture (8 × 4 tiles of 16 × 32); `buildRelief()`
  precomputes per-texel normal, cavity and rim data from finite differences of
  the depth field and stores tile-sample offsets. `Footprints_Init` sets
  linear filtering and no mip levels (`C3D_TexInitParams {128,128,1,...,false}`)
  to keep neighboring tiles isolated.
- Shading (`shade`): per-print Blinn/GGX-like sheen using day light direction,
  view direction, wetness-dependent roughness, cavity AO and rim highlight.
  Computes premultiplied **gain** written into the atlas pixel:
  `pixel = (value<<24) | alpha(160)` where `value` = `160 * clamp(gain)` and
  blend later applies `dst * (1 - a + rgb)`, preserving underlying terrain tint
  and shadow-map darkening.
  - To share CPU cost, each print's tile is reshaded only when fresh, every
    4th frame per print index, or on X time skip; changed atlas triggers
    `C3D_TexGenerateMipmap` (even with 1 level) and `C3D_TexFlush`.
- Rendering (`Footprints_Render`):
  - Each live print emits 24 vertices (8 quads → 8 vertices × 3? Actually 8
    grid quads × 6 verts = 48? Code `for k<24` uses `order[24]` = 8 quads × 3
    indices? It maps j=0..8 grid points to 24 vertices via 8 triangles?? Let's
    be accurate: `order[24]` has 4 quads × 6 entries: 0,3,1,1,3,4 (left),
    1,4,2,2,4,5 (top), 3,6,4,4,6,7 (bottom), 4,7,5,5,7,8 (right) => 4 quads =
    24 vertices. Grid is 3×3 corners, only 4 cells (excluding center? yes a
    ring of 4 quads around center) shaped as an 8-sided patch/rounded footprint
    silhouette. Each vertex position = print center + u/v tangent offsets,
    height from precomputed 3×3 height samples, color fade, UV into its atlas
    tile with 1-texel inset.
  - Flush dynamic vertices VBO, bind FX shader, bind atlas texture unit0,
    TEV stage0 modulate primary color * texture; light env unbound; cull
    none; depth test `GPU_GREATER` color write only; alpha blend
    `DST_COLOR / ONE_MINUS_SRC_ALPHA`; draw all in one call; restore blend &
    depth.
- Lifetime: `life -= dt*(1+2.2*rainIntensity)`; if underwater (height below
  water + 0.045) life decays extra to 2 s (`dt*5`) simulating surf wash.
- Placement (`Footprints_Step`): skip if terrain below −0.035 or on high dune
  far from shore (z>14 && y>0.9); avoid underwater; records terrain height at
  3×3 local points for conforming; mirrors tangent frame for left/right foot.

---

## 17. Procedural textures and the PICA200 ProcTex unit

### Texture generation patterns

- All textures are written in PICA 8×8 tiled order (see section 6.9):
  `ripple` (32×32 RGBA8), `detail` water (128×128 RGBA8 mip), `g_detail`
  shoreline (128×128 RGBA8 mip), `mask` sand (128×128 RGBA8 mip),
  clouds `mask` (128×128 RGBA8 2 mips), `transmission` (128×128 L8),
  `foamMask` (128×128 RGBA8 mip), footprint atlas (128×128 RGBA8),
  campfire `falloff`/`groundLight` (128×128 L8), cloud gas `density` is an
  RTT color buffer wrapped as texture.
- Mipmap generation: `C3D_TexGenerateMipmap(&tex, GPU_TEXFACE_2D)` after all
  tiles are filled; `C3D_TexSetFilterMipmap(&tex, GPU_LINEAR)` +
  `C3D_TexSetFilter`; wrap repeat or clamp as needed; flush before first use.
- Always verify linear memory pointers and set sampler border/wrap for
  Projection2D/RTT textures.

### Hardware ProcTex (`source/surface_noise.c`)

- PICA200 unit 3 can distort a texture coordinate with hardware noise and
  look up a color along a hardware LUT, without fragment shader ALU cost.
- `SurfaceNoise_Init()`:
  - Builds shared 129-entry LUTs:
    - `mapping`: linear 0..1;
    - `noise`: smoothstep `t²(3-2t)`;
  - Builds a 256-entry RGBA8 color table split into two 128-entry halves:
    - sea half (offset 0): grey ramp `128 + 13f + 5(f²-0.6)` from `f =
      cos(5a + 1.3 sin 2a) + 0.42 cos 9a`;
    - sand half (offset 128): grey gradient ridges `128 + 6 sin(4a + 0.8 sin
      a) - 2.1 sin 8a` (using same `a` formula).
  - Calls `C3D_ProcTexInit(&sea, offset 0, width 128)` and `(&sand, offset
    128, width 128)`, sets repeat wrap, linear filtering, combiner input
    (`GPU_PT_V` for both sea/sand? code uses `C3D_ProcTexCombiner(pt,false,
    GPU_PT_V, GPU_PT_V)`), configures sand fixed noise coefficients:
    U frequency 0.68, V amplitude 0.23/frequency 0.93.
  - Uploading LUTs is deferred until first bind inside an active frame
    (`uploaded` flag): `C3D_ProcTexLutBind(GPU_LUT_NOISE,&noise)`,
    `GPU_LUT_RGBMAP,&mapping`, `C3D_ProcTexColorLutBind(&colours)`.
- `SurfaceNoise_BindWater(time)`: resets TEV stage 5, updates sea noise
  coefficients with time-varying phase/small frequency spin, binds sea pattern
  at ProcTex coordinate 1 (water shader's `texcoord1` detail coordinates),
  sets stage 5 RGB = `PREVIOUS * TEXTURE3` (scale 2).
- `SurfaceNoise_BindSand()`: if enabled binds sand pattern at coordinate 0
  (terrain/shore `texcoord0` grain coordinates), returns enabled so
  `Sand_DrawDetail` can choose texture3 or constant in stage0; used for
  sand ridges.
- `SurfaceNoise_End()`: unbinds ProcTex via `C3D_ProcTexBind(0, NULL)`.
- `SurfaceNoise_Toggle()` flips `enabled` (left touch); when disabled water
  stage5 stays passthrough and sand details skip texture3; water normal detail
  (`g_detail`) still works, so ZR controls separate detail.
- **Coordinate hint:** keep playable coordinates positive (detailUV offset
  0.14, grain offset 16) because ProcTex noise repeats after 16 tiles at
  integer frequencies; offsetting avoids the hardware pattern mirror/seam
  near the beach.

---

## 18. Storm, weather audio and procedural PCM

### Storm (`storm.c`)

- State: strength eased toward requested (D-pad Left toggles storm, rain toggle
  can override), phase, gust = `strength*(0.71 + 0.19 sin(1.87t) + 0.10
  sin(4.21t))`; flash decay; `direction[]` lightning vector.
- Lightning strike generation:
  - Choose visible direction near view yaw (favor ocean if looking seaward),
    distance 92–159 m, height 30–39 m, normalize direction; compute thunder
    delay `distance*5/343` s (compressed time), next wait 5.2–11.8 s.
  - 32-step jagged main bolt with random drift/spread; 5 forks × 9 segments
    branching from mid points; each segment emits 3 nested ribbons (halo,
    blue sheath, hot white core) with 6 verts per layer = 18 verts/segment;
    bolt buffer `(STEPS + FORKS*BRANCH)*18` FXVertex in linearAlloc, flushed.
  - Flash envelope: strong 1→0 over ~0.13 s, brief secondary return stroke
    around 0.15 s, afterglow until ~0.27 s. Flash modifies `DayLight`
    direction/shadowStrength/sky/water/lightning tint and `FX_Glow` at bolt
    midpoint (`distance*0.25` halo) + additive ribbon draw with TEV stage0
    alpha from primary color * constant `sqrt(flash)`.
- `Storm_Update` drives storm wind sound (looping channel 3) and schedules
  thunder channel 2 when the delayed time arrives; gain/pitch vary with
  distance/pan/random rate.
- `Storm_DrawBolt` is called in main and reflection passes.

### Procedural audio (`rain.c`, `storm.c`)

- No external WAV/BRR assets; all PCM is generated at init into linear memory.
- NDSP init safety: `initAudio()` checks the DSP RAM banks
  `0x1ff50000..0x1ff70000` with `svcQueryMemory` to ensure read/write mappings
  exist before `ndspInit()` (a CIA/3DSX without DSP access can crash in
  ndspInit if mappings are missing). If unavailable, audio is quietly skipped.
- Rain: 2 channels (22050 Hz mono PCM16, stereo mix), lengths differ by 11917
  samples to avoid sync; filtered white noise: low-passed `low` + band-limited
  `mid` + occasional decaying crackle taps (threshold 0.0028) with edge fade;
  output scaled to 30000 and flushed with `DSP_FlushDataCache`. Channel
  volume/pan set from `intensity`; paused when intensity 0.
- Storm:
  - thunder (16000 Hz, 3 s buffer) shaped with multiple envelope re-triggers
    (indices 0,1700,4800,12000,21000,33500), low/mid filtered noise + crack;
    one-shot triggered with pan/distance gain and random pitch scale
    `0.87–1.09`.
  - wind (16000 Hz, 2 s looping buffer) low-passed noise; looping, paused
    when strength 0, stereo mix from gust.
- NDSP channel allocation: rain 0/1, thunder 2, wind 3; cleanup clears and
  exits NDSP.

---

## 19. FPS overlay and touch input

### FPS counter (`main.c`)

- Top-left opaque white text on translucent dark rectangle, updated every
  `SYSCLOCK_ARM11/2` ticks (~0.5 s):
  - `fps = frameDelta * SYSCLOCK / elapsed`, clamped to 99.
  - Digits encoded as 15-bit octal rows (3×5 pixel glyphs, top to bottom);
    blank tens digit if <10; string `"FPS"` appended (5 glyphs total).
  - Single background quad + up to 75 tiny ink quads batched into one
    dynamic vertex buffer `fpsVerts` (linearAlloc once, flushed only when
    rebuilt).
- Rendering:
  - `FX_BindScreen(fpsVerts)` sets identity projection/view so coordinates are
    screen-space `[-1,1]`; note top framebuffer rotation means x/y axes are
    swapped (`1 - 2*py/240`, `1 - 2*px/400`, z=-0.5).
  - TEV stage0 primary color replace; lighting env unbound; cull none;
    depth test disabled (`GPU_ALWAYS`, write color only); alpha blend
    `SRC_ALPHA / ONE_MINUS_SRC_ALPHA`; draw all triangles; restore blend and
    depth test.
- The overlay is drawn only when a frame was built; no GPU upload happens
  between updates.

### Touch controls

- `hidKeysDown() & KEY_TOUCH` reads `touchPosition` on the top touch panel:
  - `px < 160` (left half) toggles ProcTex shoreline ripples/sand ridges.
  - otherwise (right half) toggles optical reflection comparison via
    `Water_ToggleOptical()`.
- `hidKeysDown() & KEY_ZL` in the main loop toggles the campfire point light
  (`Campfire_TogglePointLight()`).
- Bottom screen is unused; no console text output at runtime.

---

## 20. Controls

| Input | Action |
|---|---|
| Circle Pad | Camera-relative movement; analog tilt sets speed; acceleration/braking; airborne momentum with limited steering. |
| C-Stick | Orbit camera yaw/pitch (New 3DS). |
| L / R | Zoom camera in / out (distance 2.5–20 m). |
| A | Jump. Hold for variable height; releasing early cuts rise; press shortly before landing is buffered. |
| X | Advance day cycle by 1 hour without skipping wave animation. |
| Y | Toggle dynamic shadow map & cloud shadows on/off. |
| B | Toggle clouds and cloud shadows visibility. |
| D-Pad Up | Toggle rain (during storm switches to normal rain). |
| D-Pad Left | Start/stop tropical storm (strong waves, wind, lightning, thunder). |
| D-Pad Down | Regenerate cloud sky layout. |
| D-Pad Right | Switch puddle mask vs soft wet-sand sheen mode. |
| ZL | Switch campfire point light on/off (off uses simpler pos+color shader and skips normal upload; uniform warm tint). |
| ZR | Toggle details: shoreline caustics, sand grain, crest backlighting, character rim lighting. Enabled by default. |
| Touch left half | Toggle PICA200 ProcTex water ripples and sand ridges. |
| Touch right half | Toggle optical angle-dependent water reflections vs fixed 1/3 reflection blend. |
| SELECT | Toggle experimental PICA200 Gas cloud renderer (hardware testing; default off). |
| START | Exit. |

---

## 21. Performance model and tuning

### Known observed performance

- Azahar default view: ~56 FPS at 400×240 with the full scene;
  wet/rain variant ~52 FPS in Azahar captures.
- Hardware report in the supplied capture (build before the fog fix): ~20–25
  FPS displayed, with character flickering. The point light is a suspect for
  the frame rate: press **ZL** to toggle it. When off, the demo uses the
  pos+color character shader, removes the second normal-buffer cache flush per
  frame, and skips quaternion encoding and per-pixel fragment lighting while
  keeping the uniform warm tint. Compare FPS on hardware with **ZL** on and
  off. Inspect the FPS counter on the hardware capture (the counter updates
  every ~0.5 s).

### Main costs and how they are controlled

- **Draw calls**: One static VBO/draw for props, one for terrain, one for gulls,
  one for sky dome (+ sun disc via same sky index range), one per cloud batch
  (standard), batched water and water shadow tile runs, one shore draw,
  one optional particle draw, one rain draw, one character draw (+ shadow + reflection),
  one footprint draw, campfire 2-3 draws, FPS 1 draw. Keep batching rather
  than adding per-prop draws.
- **CPU skinning**: ~hundreds of triangles per character, transformed on CPU
  every frame; cheap and avoids bone matrices in shader. Normals computed only
  at triangle starts.
- **Dynamic VBOs**: water/terrain/props static; character, gulls, clouds,
  rain, FX, campfire, footprints dynamic. Only changed regions flushed. Avoid
  full linear heap flush (`C3D_FrameEnd(0)`).
- **Expensive systems**: clouds opacity update every 0.25 s (CPU 128×128
  grid), water grid 9.4k verts/55k indices, 512 shadow map redraw every frame
  when active, 128×256 reflection pass every frame, 896 rain drops CPU
  simulation, foam mask/cellular textures generated once.
- **Tunable constants** if more headroom is needed:
  - water grid `WATER_GRID_CELLS` (affects vertices and shadow tile count);
  - reflection target resolution (`REFL_TARGET_W/H`);
  - cloud `GROUPS`/`LIMIT`/shadow map update interval (0.25 s);
  - rain `DROPS`/`HITS`, FX pool maxima;
  - shadow map `MAP_SIZE` (512 → 256 would cut bandwidth);
  - avoid enabling Gas cloud renderer unless profiling on hardware.
- **Memory**: linear allocations: water VBO ~150 KB + indices ~108 KB, terrain
  VBO ~101 KB + indices, props, character small, cloud/rain/FX buffers, NPCM
  audio ~0.7 MB total. Main heap holds CPU staging arrays only. Keep the heap
  override so memory layout stays predictable.

---

## 22. Reusable patterns: quick reference

### A. Strong heap override for old libctru crash

Copy `source/heap.c` into projects that crash at
`__system_allocateHeaps` / `svcBreak` on large layouts, or merge its capped
split into the project's heap setup. Keep `HEAP_AREA_SIZE` based on
`OS_HEAP_AREA_END - OS_HEAP_AREA_BEGIN`.

### B. Minimal PICA vertex shader skeleton

```picasso
.fvec projection[4]
.fvec view[4]
.out pos position
.out color color
.out uvtex texcoord0.st
.out - texcoord0w uvtex.p
.proc main
    mov r0, v0
    dp4 r1.x, view[0], r0
    dp4 r1.y, view[1], r0
    dp4 r1.z, view[2], r0
    dp4 r1.w, view[3], r0
    dp4 pos.x, projection[0], r1
    dp4 pos.y, projection[1], r1
    dp4 pos.z, projection[2], r1
    dp4 pos.w, projection[3], r1
    mov color, v1
    mov uvtex.xy, r0.xz
    mov uvtex.zw, r0.zw
    end
.end
```

Use one shared vector for split output semantics (e.g. `uvtex` mapped to
`texcoord0.st` and `texcoord0w uvtex.p`) and write all components.

### C. Reset TEV stages / bind vertex-color model

See section 6.5 and `setupVertexColorState()` in `scene.c`.

### D. Multiple VBO attributes (pos/color + separate normal stream)

See section 6.4 and `Character_Render()` in `character.c`.

### E. Dynamic VBO update inside frame

```c
if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) continue;
/* simulate and fill CPU staging arrays */
memcpy(vbo, staging, count * sizeof(Vertex));
GSPGPU_FlushDataCache(vbo, count * sizeof(Vertex));
/* bind attributes/buffers and draw */
C3D_FrameEnd(GX_CMDLIST_FLUSH);
```

### F. Hardware fog without flicker

Use `GPU_FOG` once, swap between a clear identity LUT and a mist LUT, and write
`GPUCMD_AddWrite(GPUREG_FOG_COLOR, color)` for color changes. Do not call
`C3D_FogGasMode(GPU_NO_FOG, ...)` between draws. See section 6.7.

### G. Reflection target without `C3D_RenderTargetCreateFromTex`

Create a normal `C3D_RenderTargetCreate(w,h,GPU_RB_RGBA8,GPU_RB_DEPTH24_STENCIL8)`,
then wrap its `frameBuf.colorBuf` in a `C3D_Tex` initialized from a dummy
texture's sampler params; set `GPU_TEX_PROJECTION`, linear filter, clamp wrap,
and `C3D_TexFlush(&tex)` before sampling. See `Water_SetReflectionSource`.

### H. Light environment switching with shared hardware regs

Always call `C3D_LightEnvBumpMode(env, mode)` before `C3D_LightEnvBind(env)`
when another lighting environment may have run since the last bind, and bind
`NULL` for unlit passes. See section 6.6.

### I. Procedural pixel tiling

Use the `bits[8]` / `spread3` formulas in section 6.9; generate mipmaps only
after filling all tiles, set filters/wrap, then `C3D_TexFlush`.

### J. Cloud shadow projection

Use `Clouds_Receive()`'s two uniform rows to project world vertices along the
light ray to cloud altitude and sample the transmission texture on unit 2 in
a TEV stage; keep it disabled cleanly when clouds/shadows are off.

### K. CPU/GPU wave parity

Keep wave table, depth attenuation, swell scaling, time integration, and the
parabolic sine in sync between CPU (`Water_GetHeight`) and vertex shader. Test
by comparing foot/foam/wake positions against the rendered surface.

### L. Projected ground light / fire mask

Project triangle meshes from a low point light onto a plane, rasterize rows
into an L8 texture with a radial falloff, refresh dynamic caster slices each
frame, and draw receivers at equal depth with additive blending. See
`campfire.c` `project()`/`receivers()`.

### M. Screen-space HUD overlay

Use identity matrices with `FX_BindScreen`, 90°-rotated coordinates for the
top framebuffer, batch glyph quads into one VBO, update/flush only when text
changes, and restore blend/depth state afterward. See `drawFps`.

### N. Safe NDSP startup

Check DSP RAM mappings with `svcQueryMemory` before calling `ndspInit()` if the
app can run without DSP service; free/clear channels on shutdown. See
`initAudio()`/`Rain_Destroy()`.

---

## 23. Verification and troubleshooting

### Build verification

- Build is successful when `make` emits `built ... WaterDemo.3dsx` and
  produces `WaterDemo.elf` / `.3dsx` (the build helper's incidental
  `arm-none-eabi-nm: 'build/WaterDemo.elf': No such file` comes from the wrong
  NM path in that helper, not from the link).
- Check shader compilation output `.shbin` sizes (character ~480 B, water
  ~2.5 KB) and absence of Picasso errors.
- `git diff --check` should report no whitespace errors after edits.
- Azahar smoke test: launch `.3dsx`, verify default scene shows character,
  fire, water reflections, shadow, no fog haze artifacts; press controls to
  test rain/wet/puddle, sunset, night, storm.

### Symptom → likely cause

| Symptom | Likely cause / fix |
|---|---|
| Character (or next draw) randomly disappears/flickers on hardware only | Fog mode switch erratum (`GPU_NO_FOG` / mid-frame `TEXENV_UPDATE_BUFFER`). Ensure only `GPU_FOG`, LUT swaps, direct `FOG_COLOR` write (section 6.7). |
| Console hang / crash dump after changing shader | Missing or duplicate vertex shader output component write, MOVA adjacency, shader >512 instructions, or `C3D_TexBind(unit>0,NULL)`. |
| Crash before `main`, `svcBreak`, dump `00000089` | Heap allocation bug; keep `source/heap.c` strong override and caps. |
| Dynamic VBO not updating / triangle garbage | Missing `GSPGPU_FlushDataCache`, writes outside `FrameBegin/FrameEnd`, or wrong `BufInfo_Add` stride/permutation. |
| Water lighting leaks into character or vice versa | Missing `C3D_LightEnvBumpMode` before bind, or leaving water env bound when drawing non-lit geometry. |
| Character lighting wrong / black normals | Normal stream not flushed, wrong attribute permutation (`0x2`), or `character_shbin` fallback active due to normal linearAlloc failure. |
| Water reflection offset/flipped/wrong mirrored camera | Built with `LookAt(reflectedEye,...,+Y)` instead of `view*mirrorY`; or sampling current reflection matrix with previous RTT (use previousClip when opticalWater). |
| Puddle reflections slide/disappear | `Sand_CaptureReflection` not called or mirrorUV uses wrong camera; puddles only render when wet >0.20 and puddles mode. |
| ProcTex seam/mirror near beach | Absolute ProcTex coordinates crossed 16-tile boundary; keep positive offset (`grainOffset`, `detailUV` offsets) and check `SurfaceNoise_End()` runs. |
| Stale TEV/lighting state after adding a pass | Reset all 6 TEV stages and unbind light env / ProcTex; check stage 5 especially. |
| Shadow map shadows gone at night/after Y | `Shadow_Render` only active when day shadowStrength >0; `DayCycle_TintStage` still applied. Check Y toggle and map clear. |
| Rain splashes not appearing | `Rain_Intensity` / `started`; drops collide with terrain/umbrella/water; wet puddle classification requires puddle mask. |
| Audio init crash on systems without DSP | `initAudio()` DSP memory check; NDSP optional. |

### Hardware testing checklist

1. Boot `.3dsx` from Homebrew Launcher on New 3DS with SD card.
2. Verify no startup panic; FPS overlay updates every 0.5 s.
3. Walk from beach into surf: character never flickers (`GPU_FOG` fix);
   footprints appear/fade; wet sand/puddle reflections show.
4. Jump, swim, turn: splash, wake, foam, spray, buoyancy, jump buffer.
5. Press ZR: caustics/grain/crest backlight/rim turn off/on; touch right
   reflection mode; ZL point light off/on (compare character tint and FPS);
   touch left ProcTex.
6. Press X through sunset/night; Y shadows; B clouds; D-pad Down new sky;
   D-pad Up rain; D-pad Left storm (lightning, thunder, leaves, whitecaps).
7. Confirm stable frame pacing/heat; measure battery/perf if needed.
8. Optionally test SELECT Gas mode separately (experimental; may have
   hardware fog/gas caveats).

---

## 24. Known limitations

- **Reflection latency and resolution:** water/puddle reflections use the
  previous frame's 128 × 256 RTT; fast camera motion can show slight lag and
  low-res softness. No oblique near-plane clipping; relies on `Y >= 0` plane
  and skipping terrain in reflection pass.
- **No fragment shaders:** all surface shading is vertex color + TEV + fixed
  fragment lighting/LUTs; details like water ripples/foam are approximations.
- **Character normals are per-face/per-strip:** CPU-generated face normals
  produce stylized faceted lighting; quaternion interpolation is per-triangle
  and quaternion normals are not normalized in `character.v.pica` (normals
  come from rigid rotation matrices; keep bone transforms rotation-only if
  extending).
- **Cloud shadow map refresh:** transmission texture updates every 0.25 s;
  fast wind/shadow changes are slightly stepped. Cloud billboards are sorted
  on CPU only in standard mode; Gas mode experimental and may switch fog/gas
  hardware modes.
- **Rain/particle pools are bounded:** visual density saturates if all slots
  are busy (oldest particles recycled); acceptable for current rates.
- **Hardware-specific workarounds:** heap override assumes the tested
  devkitPro/libctru layout; fog workaround uses direct GPU register writes for
  fog color and clip plane, which rely on citro3d's command buffer ordering.
- **Audio is optional:** if DSP access is unavailable, the demo runs silently
  without failing.
- **Only tested thoroughly in Azahar + retail New 3DS** (user hardware
  captures); other emulators/firmware layouts may behave differently.
- **Documentation drift:** `README.ru.md` and `PROGRESS.md` are historical and
  may describe older iterations; this file and current source are authoritative.
