#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "camera.h"
#include "scene.h"
#include "character.h"
#include "water.h"
#include "waterfx.h"
#include "shadow.h"
#include "daycycle.h"
#include "footprints.h"
#include "clouds.h"
#include "rain.h"
#include "sand.h"
#include "storm.h"
#include "fx.h"
#include "surface_noise.h"
#include "campfire.h"

#define DISPLAY_WIDTH   400
#define DISPLAY_HEIGHT  240

static const char* onOff(bool enabled) { return enabled ? "ON" : "OFF"; }

// Read the actual settings after all subsystems have handled this press.
// The bottom console is single-buffered; redraw only on mode changes.
static void drawControls(void)
{
    const char* weather = Rain_StormRequested() ? "Storm" :
                          Rain_Requested() ? "Rain" : "Clear";
    printf("\x1b[2J\x1b[H"
           "\n \x1b[36;1mWATER DEMO        \x1b[0mWeather: %s\n"
           " --------------------------------------\n"
           " Circle Pad   Move     A       Jump\n"
           " C-Stick      Look     L / R   Zoom\n"
           " X            +1 hour  START   Exit\n"
           "\n \x1b[36;1mWEATHER & SKY\x1b[0m\n"
           " D-Pad Up     Rain     Left    Storm\n"
           "       Down   New sky  Right   Puddles\n"
           "\n B       Clouds       %s\n"
           " SELECT  Cloud mode   %s\n"
           " Right   Wet sand     %s\n"
           "\n \x1b[36;1mLIGHTING & DETAIL\x1b[0m\n"
           " Y       Shadows      %s\n"
           " ZL      Point light  %s\n"
           " ZR      Fine detail  %s\n"
           "\n --------------------------------------\n"
           " \x1b[36;1mTAP LEFT           | TAP RIGHT\x1b[0m\n"
           " Surface pattern    | Water reflection\n"
           " %-18s | %s",
           weather, onOff(Clouds_Enabled()), Clouds_UsingGas() ? "Gas" : "Standard",
           Scene_PuddlesEnabled() ? "Puddles" : "Soft sheen",
           onOff(Shadow_IsEnabled()), onOff(Campfire_PointLightEnabled()),
           onOff(Scene_DetailsEnabled()), onOff(SurfaceNoise_Enabled()),
           Water_OpticalEnabled() ? "Angle-based" : "Fixed blend");
}

// One background and five 3x5 glyphs, batched into a single draw.
static FXVertex* fpsVerts;
static int fpsCount;

static void fpsRect(int x, int y, int w, int h, bool ink)
{
    static const int corners[] = {0,1,2,2,1,3};
    float c = ink ? 1.0f : 0.0f;
    for (int i = 0; i < 6; ++i) {
        int px = x + (corners[i] & 1)*w;
        int py = y + (corners[i] >> 1)*h;
        // The top framebuffer is rotated 90 degrees.
        fpsVerts[fpsCount++] = (FXVertex){
            {1-2.0f*py/DISPLAY_HEIGHT, 1-2.0f*px/DISPLAY_WIDTH, -0.5f},
            {c,c,c,ink ? 1.0f : 0.6f}, {0,0}
        };
    }
}

static void drawFps(u64 ticks, u32 frame)
{
    static u64 start;
    static u32 first;
    if (!fpsVerts) return;
    if (!frame) start = ticks;
    u64 elapsed = ticks-start;
    if (elapsed >= SYSCLOCK_ARM11/2) {
        unsigned fps = ((u64)(frame-first)*SYSCLOCK_ARM11 + elapsed/2)/elapsed;
        if (fps > 99) fps = 99;
        start = ticks;
        first = frame;
        // Each octal digit represents one row, top to bottom.
        static const u16 digits[] = {075557,026227,071747,071717,055711,
                                     074717,074757,071111,075757,075717};
        u16 text[] = {fps >= 10 ? digits[fps/10] : 0, digits[fps%10],
                      074644,075744,074717}; // FPS
        fpsCount = 0;
        fpsRect(5,5,50,16,false);
        for (int i=0; i<5; ++i)
            for (int bit=0; bit<15; ++bit)
                if (text[i] & (1u << (14-bit)))
                    fpsRect(9+8*i+(i>=2 ? 4 : 0)+2*(bit%3),8+2*(bit/3),2,2,true);
        GSPGPU_FlushDataCache(fpsVerts,fpsCount*sizeof(*fpsVerts));
    }
    if (!fpsCount) return;
    FX_BindScreen(fpsVerts);
    C3D_TexEnvSrc(C3D_GetTexEnv(0),C3D_Both,GPU_PRIMARY_COLOR,0,0);
    C3D_LightEnvBind(NULL);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
    C3D_DrawArrays(GPU_TRIANGLES,0,fpsCount);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
}

#define DISPLAY_TRANSFER_FLAGS \
    (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
     GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
     GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

static C3D_RenderTarget* g_target = NULL;
static C3D_RenderTarget* g_reflTarget = NULL;

// Reflection target: half resolution, power-of-two dims (required for texture
// sampling), same portrait orientation convention as the main target.
#define REFL_TARGET_W  128
#define REFL_TARGET_H  256

// PICA200 has one user clip plane in addition to its fixed clip volume.
// citro3d does not expose a wrapper for it, so program the registers directly.
// The plane is transformed from world space into clip space; keeping dot>=0
// means keeping the ORIGINAL world-space geometry above the water (Y >= 0).
static void SetReflectionClipPlane(bool enabled)
{
    if (!enabled) {
        GPUCMD_AddWrite(GPUREG_FRAGOP_CLIP, 0);
        return;
    }

    C3D_Mtx clipMatrix, inv;
    Mtx_Multiply(&clipMatrix, Camera_GetProjMatrix(),
                 Camera_GetReflectViewMatrix());
    Mtx_Copy(&inv, &clipMatrix);
    if (Mtx_Inverse(&inv) == 0.0f) {
        GPUCMD_AddWrite(GPUREG_FRAGOP_CLIP, 0);
        return;
    }
    Mtx_Transpose(&inv);

    const C3D_FVec worldPlane = FVec4_New(0.0f, 1.0f, 0.0f, 0.0f);
    const C3D_FVec c = Mtx_MultiplyFVec4(&inv, worldPlane);
    const u32 coeff[4] = {
        f32tof24(c.x), f32tof24(c.y), f32tof24(c.z), f32tof24(c.w)
    };
    GPUCMD_AddIncrementalWrites(GPUREG_FRAGOP_CLIP_DATA0, coeff, 4);
    GPUCMD_AddWrite(GPUREG_FRAGOP_CLIP, 1);
}

//---------------------------------------------------------------------------------
int main(int argc, char** argv)
//---------------------------------------------------------------------------------
{
    osSetSpeedupEnable(true);
    gfxInitDefault();
    consoleInit(GFX_BOTTOM, NULL);
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);

    g_target = C3D_RenderTargetCreate(DISPLAY_HEIGHT, DISPLAY_WIDTH,
        GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    C3D_RenderTargetSetOutput(g_target, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

    // Planar reflection target. C3D_RenderTargetCreateFromTex is unusable in
    // Azahar (needs a VRAM texture), so we render into a regular VRAM target
    // and wrap its color buffer as a texture on the water side.
    g_reflTarget = C3D_RenderTargetCreate(REFL_TARGET_W, REFL_TARGET_H,
        GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);

    Camera_Init();
    SurfaceNoise_Init();
    Scene_Init();
    Character_Init();
    Water_Init();
    bool fxReady = WaterFX_Init();
    if (fxReady) Scene_InitCampfire();
    if (fxReady) Footprints_Init();
    Shadow_Init();
    if (fxReady) Clouds_Init();
    if (fxReady) Rain_Init();
    if (fxReady) fpsVerts = linearAlloc((1+5*15)*6*sizeof(*fpsVerts));

    if (g_reflTarget)
        Water_SetReflectionSource(g_reflTarget);

    // CRITICAL: Call Camera_Update once before first render so g_view is valid.
    Camera_Update(0.016f);

    u32 frameCount = 0;
    DayCycle_Init(svcGetSystemTick());
    u64 lastFrame = 0;

    while (aptMainLoop())
    {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;

        // Wait before rewriting the shared caster VBOs. Shadow, main and
        // reflection passes must all see the same character and gull poses.
        if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW))
            continue;

        u64 ticks = svcGetSystemTick();
        float deltaTime = lastFrame ? fminf((ticks-lastFrame)/(float)SYSCLOCK_ARM11, 0.05f)
                                    : 1.0f/60.0f;
        lastFrame = ticks;
        if (hidKeysDown() & KEY_ZL) Campfire_TogglePointLight();
        if (hidKeysDown() & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            if (touch.px<160) SurfaceNoise_Toggle();
            else Water_ToggleOptical();
        }
        Camera_Update(deltaTime);
        Rain_Update(ticks, (hidKeysDown() & KEY_DUP) != 0);
        DayCycle_Update(ticks, (hidKeysDown() & KEY_X) != 0);
        u32 skyClear = DayCycle_Get()->clearColor;
        // Ocean uses RGB only. Alpha marks actual models for the puddles.
        u32 reflectionClear = skyClear & 0xffffff00u;
        Character_Update(deltaTime);
        Scene_Update(deltaTime);
        Water_Update(deltaTime);
        WaterFX_Update(deltaTime);
        Clouds_Update(deltaTime);

        // Initialize the read-back texture before its first use.  Later frames
        // deliberately do not clear it before the main pass.
        if (frameCount == 0 && g_reflTarget)
            C3D_RenderTargetClear(g_reflTarget, C3D_CLEAR_ALL, reflectionClear, 0);

        SetReflectionClipPlane(false);
        Shadow_Render();
        if (!frameCount || (hidKeysDown() & (KEY_B | KEY_Y | KEY_ZL | KEY_ZR |
                KEY_SELECT | KEY_DUP | KEY_DLEFT | KEY_DRIGHT | KEY_TOUCH)))
            drawControls();
        Clouds_Accumulate();

        //--- Main pass (uses last frame's reflection) ---
        C3D_RenderTargetClear(g_target, C3D_CLEAR_ALL, skyClear, 0);
        C3D_FrameDrawOn(g_target);
        Scene_Render();
        Rain_Fog(false);
        Footprints_Render(deltaTime);
        Rain_Fog(true);
        Character_Render();
        Water_Render();
        Rain_Fog(false);
        WaterFX_Render();
        Rain_Render();
        drawFps(ticks,frameCount);

        //--- Reflection pass for the next frame ---
        if (g_reflTarget) {
            // Submit and flush the main command list before binding the RTT.
            // No CPU wait is needed: the next FrameBegin waits for this queue.
            C3D_FrameSplit(GX_CMDLIST_FLUSH);
            C3D_RenderTargetClear(g_reflTarget, C3D_CLEAR_ALL, reflectionClear, 0);
            C3D_FrameDrawOn(g_reflTarget);
            SetReflectionClipPlane(true);
            Camera_SetReflectionMode(true);
            Storm_DrawBolt();
            Rain_Fog(true);
            Scene_RenderReflection();
            Character_Render();
            Sand_CaptureReflection(g_reflTarget);
            Rain_Fog(false);
            Camera_SetReflectionMode(false);
            SetReflectionClipPlane(false);
        }

        /* All dynamic linear buffers are explicitly flushed by their owners.
         * Do not flush the entire linear heap every frame: that is expensive
         * and can make an otherwise 60 Hz loop fall back to 30 FPS. */
        C3D_FrameEnd(GX_CMDLIST_FLUSH);

        frameCount++;
    }

    Rain_Destroy();
    Clouds_Destroy();
    Shadow_Destroy();
    Footprints_Destroy();
    WaterFX_Destroy();
    Water_Destroy();
    Character_Destroy();
    Scene_Destroy();
    if (g_reflTarget) C3D_RenderTargetDelete(g_reflTarget);
    C3D_RenderTargetDelete(g_target);
    C3D_Fini();
    if (fpsVerts) linearFree(fpsVerts);
    gfxExit();
    return 0;
}
