#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "water.h"
#include "surface_noise.h"
#include "camera.h"
#include "scene.h"
#include "shadow.h"
#include "daycycle.h"
#include "clouds.h"
#include "rain.h"
#include "storm.h"

//---------------------------------------------------------------------------------
// Water system for New3DS PICA200.
//
// Rendering technique (from research on stylized/mobile water + PICA200 docs):
//   - Vertex shader: 3 Gerstner waves + ripple, depth-attenuated amplitude,
//     per-vertex color (deep/shallow mix, Schlick fresnel sky reflection,
//     shoreline foam, distance fog), view vector + normal quaternion outputs.
//   - Fragment: PICA200 hardware fragment lighting (MAESTRO-2G) adds per-pixel
//     Blinn-Phong sun specular via D0 LUT (N·H input), combined in TEV stage 1:
//         final = vertexColor + fragmentSecondaryColor
//   - Graded mesh: dense near the action, sparse toward the horizon.
//
// Memory: VBO 9409 verts * 16B = ~147KB, indices 55296 * 2B = ~108KB (linear).
//---------------------------------------------------------------------------------

#define WATER_GRID_CELLS  96
#define TILE_CELLS        8
#define TILE_INDICES      (TILE_CELLS * TILE_CELLS * 6)
#define TILES_PER_SIDE    (WATER_GRID_CELLS / TILE_CELLS)
static float tileFloor[TILES_PER_SIDE*TILES_PER_SIDE];
#define WATER_EXTENT      220.0f
#define WATER_LEVEL       0.0f

#define NUM_WAVES 3

// One geometric impulse; overlapping wakes are drawn in WaterFX.
#define RIPPLE_AMPLITUDE  0.21f
#define RIPPLE_FREQUENCY  2.55f
#define RIPPLE_SPEED      6.5f
#define RIPPLE_DECAY      0.29f
#define MIN_RIPPLE_DIST_SQ 0.001f

typedef struct {
    float pos[3];   // v0: (x, 0, z) world space
    float depth;    // v1.x: still-water depth = WATER_LEVEL - terrainHeight
} WaterVertex;

typedef struct {
    float x, z;
    float age;
    float strength;
    float life;
    bool  active;
} WaterRipple;

//--- State ----------------------------------------------------------------------

static WaterVertex* g_vertices = NULL;
static u16*         g_indices  = NULL;
static int          g_vertexCount = 0;
static int          g_indexCount  = 0;
static void*        g_waterVboData = NULL;

static DVLB_s*         g_waterDVLB = NULL;
static shaderProgram_s g_waterProgram;

static GerstnerWave   g_waves[NUM_WAVES];
static float          g_time = 0.0f;
static float          detailTime;
static float          swell = 1;
static int            uLoc_breakers;
static int            uLoc_backlight;
static CharacterState g_charState;
static WaterRipple    g_ripple;
static float          g_wakeX, g_wakeZ, g_wakeStrength;

// Fragment lighting (per-pixel sun specular)
static C3D_LightEnv  g_lightEnv;
static C3D_Light     g_sunLight;
static C3D_LightLut  g_lutPhong;
static C3D_LightLut  g_lutSheen;
static C3D_LightLut  g_lutFresnel;
static bool opticalWater = true;
bool Water_OpticalEnabled(void) { return opticalWater; }
static C3D_Tex g_detail;
static bool g_detailReady;
static int uLoc_detailUV;
static int uLoc_skyColor, uLoc_tint;
static int uLoc_cloud;

// Planar reflection: the reflection render target's VRAM color buffer wrapped
// directly as a texture (zero-copy). C3D_RenderTargetCreateFromTex is unusable
// in Azahar (requires a VRAM texture, and C3D_TexInitVRAM fails there), but
// C3D_RenderTargetCreate works — so main.c renders the mirror pass into a
// regular target and hands it to us here.
static C3D_Tex g_reflTex;
static bool    g_reflTexReady = false;

// Uniform locations
static int uLoc_projection = -1;
static int uLoc_view       = -1;
static int uLoc_reflectProjView = -1;
static int uLoc_waveParams = -1;
static int uLoc_waveState  = -1;
static int uLoc_timeConst  = -1;
static int uLoc_cameraPos  = -1;
static int uLoc_charData   = -1;
static int uLoc_rippleData = -1;
static int uLoc_wakeDir = -1;

#include "water_shbin.h"

//--- Wave definitions -----------------------------------------------------------

static void initWaves(void)
{
    // Wave 0: Large slow swell
    g_waves[0].direction[0] = 1.0f;
    g_waves[0].direction[1] = 0.3f;
    g_waves[0].amplitude    = 0.40f;
    g_waves[0].frequency    = 2.0f * (float)M_PI / 32.0f;
    g_waves[0].speed        = 1.2f;
    g_waves[0].phase        = 0.0f;

    // Wave 1: Medium wave, different direction
    g_waves[1].direction[0] = 0.6f;
    g_waves[1].direction[1] = -0.8f;
    g_waves[1].amplitude    = 0.31f;
    g_waves[1].frequency    = 2.0f * (float)M_PI / 13.5f;
    g_waves[1].speed        = 1.8f;
    g_waves[1].phase        = 1.7f;

    // Wave 2: Smaller chop
    g_waves[2].direction[0] = -0.3f;
    g_waves[2].direction[1] = 0.95f;
    g_waves[2].amplitude    = 0.19f;
    g_waves[2].frequency    = 2.0f * (float)M_PI / 5.8f;
    g_waves[2].speed        = -1.65f; // travel toward the beach
    g_waves[2].phase        = 4.2f;

    // Normalize directions
    for (int i = 0; i < NUM_WAVES; i++) {
        float len = sqrtf(g_waves[i].direction[0] * g_waves[i].direction[0] +
                          g_waves[i].direction[1] * g_waves[i].direction[1]);
        if (len > 0.0001f) {
            g_waves[i].direction[0] /= len;
            g_waves[i].direction[1] /= len;
        }
    }
}

//--- Mesh generation ------------------------------------------------------------
// Reserve more of the grid for swimming. Fine spacing through the surf,
// then a gradual transition to larger cells beyond the playable area.

static float gradeCoord(int i)
{
    float u = -1.0f + 2.0f * (float)i / (float)WATER_GRID_CELLS;
    float u2=u*u, u4=u2*u2;
    return (.102f + .055f*u2 + .843f*u4*u4*u4)*u*WATER_EXTENT;
}

static void buildWaterMesh(void)
{
    int vertsPerRow = WATER_GRID_CELLS + 1;
    g_vertexCount = vertsPerRow * vertsPerRow;
    g_indexCount  = WATER_GRID_CELLS * WATER_GRID_CELLS * 6;

    g_vertices = (WaterVertex*)malloc(g_vertexCount * sizeof(WaterVertex));
    g_indices  = (u16*)malloc(g_indexCount * sizeof(u16));

    for (int z = 0; z <= WATER_GRID_CELLS; z++) {
        for (int x = 0; x <= WATER_GRID_CELLS; x++) {
            int i = z * vertsPerRow + x;
            float wx = gradeCoord(x);
            float wz = gradeCoord(z);

            g_vertices[i].pos[0] = wx;
            g_vertices[i].pos[1] = 0.0f;
            g_vertices[i].pos[2] = wz;

            // Still-water depth attribute for the vertex shader.
            float depth = WATER_LEVEL - Scene_TerrainHeight(wx, wz);
            // Outside the terrain mesh coverage: beach side sinks hard out of
            // sight, ocean side stays deep water.
            if (fabsf(wx) > 59.0f || fabsf(wz) > 59.0f) {
                depth = (wz > 6.0f) ? -5.0f : 3.0f;
            }
            g_vertices[i].depth = depth;
        }
    }

    // Keep each 8x8 tile contiguous, so the shadow pass can reuse the same
    // index buffer and skip whole regions outside the light projection.
    for (int z = 0; z < WATER_GRID_CELLS; z++) {
        for (int x = 0; x < WATER_GRID_CELLS; x++) {
            int tile = (z/TILE_CELLS)*(WATER_GRID_CELLS/TILE_CELLS) + x/TILE_CELLS;
            int idx = tile*TILE_INDICES + ((z%TILE_CELLS)*TILE_CELLS + x%TILE_CELLS)*6;
            int i0 = z * vertsPerRow + x;
            int i1 = i0 + 1;
            int i2 = i0 + vertsPerRow;
            int i3 = i2 + 1;
            // Match the shader's 2x shoreline sink at all four corners.
            float depth = fminf(fminf(g_vertices[i0].depth,g_vertices[i1].depth),
                                fminf(g_vertices[i2].depth,g_vertices[i3].depth));
            tileFloor[tile] = fminf(tileFloor[tile],2*depth);

            g_indices[idx++] = i0;
            g_indices[idx++] = i2;
            g_indices[idx++] = i1;

            g_indices[idx++] = i1;
            g_indices[idx++] = i2;
            g_indices[idx++] = i3;
        }
    }
}

// Reject a tile only when its entire displaced box is outside one clip
// plane. The tilted projection already includes the screen rotation.
static bool visibleTile(const C3D_FVec planes[4], float x0,float z0,float x1,float z1,float floor)
{
    float pad = 0.65f*swell + 0.15f;
    float height = 1.1f*swell + 0.8f;
    for (int i=0;i<4;++i) {
        C3D_FVec p = planes[i];
        float x = p.x>0 ? x1+pad : x0-pad;
        float y = p.y>0 ? height : floor-height;
        float z = p.z>0 ? z1+pad : z0-pad;
        if (p.x*x+p.y*y+p.z*z+p.w < 0) return false;
    }
    return true;
}

static void drawTiles(bool shadow)
{
    C3D_Mtx clip;
    Mtx_Multiply(&clip,Camera_GetProjMatrix(),Camera_GetViewMatrix());
    C3D_FVec planes[4];
    for (int i=0;i<2;++i) {
        planes[2*i] = FVec4_Add(clip.r[3],clip.r[i]);
        planes[2*i+1] = FVec4_Subtract(clip.r[3],clip.r[i]);
    }
    int start = 0, offset = 0;
    for (int z = 0; z < WATER_GRID_CELLS; z += TILE_CELLS) {
        float z0 = gradeCoord(z), z1 = gradeCoord(z + TILE_CELLS);
        if (shadow && z0 > 6.0f) break; // dry beach
        for (int x = 0; x < WATER_GRID_CELLS; x += TILE_CELLS) {
            float x0 = gradeCoord(x), x1 = gradeCoord(x+TILE_CELLS);
            if (!visibleTile(planes,x0,z0,x1,z1,tileFloor[offset/TILE_INDICES]) ||
                (shadow && !Shadow_CoversWater(x0,z0,x1,z1))) {
                if (offset > start)
                    C3D_DrawElements(GPU_TRIANGLES, offset-start, C3D_UNSIGNED_SHORT, g_indices+start);
                start = offset + TILE_INDICES;
            }
            offset += TILE_INDICES;
        }
    }
    if (offset > start)
        C3D_DrawElements(GPU_TRIANGLES, offset-start, C3D_UNSIGNED_SHORT, g_indices+start);
}

//--- Fragment lighting setup ----------------------------------------------------
// One directional sun light. Material has zero ambient/diffuse so the fragment
// PRIMARY color stays black (unused); all lighting comes from the SECONDARY
// color combines sharp D0 glitter with a wide D1 reflection lobe.

// Low three bits of each coordinate interleave within a PICA 8x8 tile.
static unsigned spread3(unsigned n)
{
    return (n & 1) | ((n & 2) << 1) | ((n & 4) << 2);
}

// Keep silhouettes readable in a half-resolution reflection, and leave
// some crest colour even at grazing incidence.
static float waterReflectance(float nv, float unused)
{
    (void)unused;
    float x = 1.0f-nv, x2 = x*x;
    return 0.095f + 0.735f*x2*x2*x;
}

static bool initDetail(void)
{
    enum { N = 128 };
    if (!C3D_TexInitMipmap(&g_detail, N, N, GPU_RGBA8)) return false;
    u32* pixels = g_detail.data;
    for (unsigned y = 0; y < N; ++y) {
        float v = y * (2.0f * M_PI / N);
        for (unsigned x = 0; x < N; ++x) {
            float u = x * (2.0f * M_PI / N);
            // Integer harmonics wrap seamlessly. Bend the short crests with
            // longer swells. Alpha carries signed luminance around 0.5.
            float bend = sinf(2*u + v) + 0.6f*sinf(3*v - u);
            float a = sinf(4*u + 9*v + 2*bend);
            float b = sinf(7*u - 5*v + bend);
            float c = sinf(3*u + 19*v + 3*bend + b);
            float d = sinf(13*u - 16*v + 2*a);
            // Alternating smooth patches and short, wind-combed ripples.
            // All frequencies are periodic, including the roughness envelope.
            float rough = .93f+.27f*sinf(u-2*v+b)+.16f*sinf(3*u+v);
            float fine = sinf(8*u+31*v+2*bend+1.6f*c);
            float cross = sinf(23*u-11*v+1.8f*a+b);
            u32 r = 128 + 6*a + rough*(9*b+4*d+5*cross+2*fine);
            u32 g = 128 + 12*a + rough*(-6*b+7*c-4*d+6*fine-2*cross);
            u32 l = 128 + 5*a - 4*b + rough*(6*c+3*d+4*fine+3*cross);
            unsigned tile = (y/8 * (N/8) + x/8) * 64;
            pixels[tile + spread3(x) + 2*spread3(y)] =
                (r << 24) | (g << 16) | (255u << 8) | l;
        }
    }
    C3D_TexGenerateMipmap(&g_detail, GPU_TEXFACE_2D);
    C3D_TexSetWrap(&g_detail, GPU_REPEAT, GPU_REPEAT);
    C3D_TexSetFilter(&g_detail, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetFilterMipmap(&g_detail, GPU_LINEAR);
    C3D_TexFlush(&g_detail);
    return true;
}

static void initFragmentLighting(void)
{
    C3D_LightEnvInit(&g_lightEnv);
    C3D_LightEnvBind(&g_lightEnv);

    static const C3D_Material material = {
        { 0.0f, 0.0f, 0.0f },   // ambient
        { 0.0f, 0.0f, 0.0f },   // diffuse
        { 0.88f, 0.88f, 0.88f }, // specular0
        { 0.18f, 0.18f, 0.18f }, // specular1
        { 0.0f, 0.0f, 0.0f },   // emission
    };
    C3D_LightEnvMaterial(&g_lightEnv, &material);

    // A tighter highlight avoids a large saturated white blob on the water.
    LightLut_Phong(&g_lutPhong, 284.0f);
    LightLut_Phong(&g_lutSheen, 32.0f);
    g_detailReady = initDetail();
    if (g_detailReady) {
        C3D_LightEnvBumpSel(&g_lightEnv, 1);
        C3D_LightEnvBumpNormalZ(&g_lightEnv, true);
    }
    C3D_LightEnvLut(&g_lightEnv, GPU_LUT_D0, GPU_LUTINPUT_NH, false, &g_lutPhong);
    C3D_LightEnvLut(&g_lightEnv, GPU_LUT_D1, GPU_LUTINPUT_NH, false, &g_lutSheen);
    LightLut_FromFunc(&g_lutFresnel, waterReflectance, 0, false);
    C3D_LightEnvLut(&g_lightEnv, GPU_LUT_FR, GPU_LUTINPUT_NV, false, &g_lutFresnel);
    C3D_LightEnvFresnel(&g_lightEnv, GPU_SEC_ALPHA_FRESNEL);

    C3D_LightInit(&g_sunLight, &g_lightEnv);
    C3D_LightAmbient(&g_sunLight, 0.0f, 0.0f, 0.0f);
    C3D_LightDiffuse(&g_sunLight, 0.0f, 0.0f, 0.0f);

    // Fragment lighting is only for the water draw.  Leaving it bound while
    // the pos+color sky shader draws terrain/character gives those passes
    // undefined normal input on PICA200.
    C3D_LightEnvBind(NULL);
}

//--- TEV configuration ----------------------------------------------------------
// With reflection:  stage0 = reflection texture (RGB) + vertex alpha
//                   stage1 = reflection*k + waterColor*(1-k), k from N.V LUT
//                   stage2 = + per-pixel sun specular (fragment secondary)
// Without:          stage0 = vertex water color, stage1 = + specular
// Stages 3-4: passthrough. Vertex alpha (depth transparency) is preserved.

static void setupWaterTexEnv(void)
{
    if (g_reflTexReady) {
        C3D_TexEnv* env0 = C3D_GetTexEnv(0);
        C3D_TexEnvInit(env0);
        C3D_TexEnvSrc(env0, C3D_RGB, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(env0, C3D_RGB, GPU_REPLACE);
        C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, 0, 0);
        C3D_TexEnvFunc(env0, C3D_Alpha, GPU_REPLACE);

        C3D_TexEnv* env1 = C3D_GetTexEnv(1);
        C3D_TexEnvInit(env1);
        C3D_TexEnvSrc(env1, C3D_RGB, GPU_PREVIOUS, GPU_PRIMARY_COLOR,
                      opticalWater ? GPU_FRAGMENT_SECONDARY_COLOR : GPU_CONSTANT);
        C3D_TexEnvOpRgb(env1, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR,
                        GPU_TEVOP_RGB_SRC_ALPHA);
        C3D_TexEnvFunc(env1, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvSrc(env1, C3D_Alpha, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(env1, C3D_Alpha, GPU_REPLACE);
        // Optical-water comparison: constant 1/3 reflection.
        C3D_TexEnvColor(env1, 0x55555555);

        C3D_TexEnv* env2 = C3D_GetTexEnv(2);
        C3D_TexEnvInit(env2);
        C3D_TexEnvSrc(env2, C3D_RGB, GPU_PREVIOUS, GPU_FRAGMENT_SECONDARY_COLOR, 0);
        C3D_TexEnvFunc(env2, C3D_RGB, GPU_ADD);
        C3D_TexEnvSrc(env2, C3D_Alpha, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(env2, C3D_Alpha, GPU_REPLACE);

        for (int s = 3; s < 5; s++) {
            C3D_TexEnv* env = C3D_GetTexEnv(s);
            C3D_TexEnvInit(env);
            C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS, 0, 0);
            C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
        }
        return;
    }

    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env0);
    C3D_TexEnvSrc(env0, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Both, GPU_REPLACE);

    C3D_TexEnv* env1 = C3D_GetTexEnv(1);
    C3D_TexEnvInit(env1);
    C3D_TexEnvSrc(env1, C3D_RGB, GPU_PREVIOUS, GPU_FRAGMENT_SECONDARY_COLOR, 0);
    C3D_TexEnvFunc(env1, C3D_RGB, GPU_ADD);
    // Keep the vertex alpha untouched — specular must not corrupt transparency.
    C3D_TexEnvSrc(env1, C3D_Alpha, GPU_PREVIOUS, 0, 0);
    C3D_TexEnvFunc(env1, C3D_Alpha, GPU_REPLACE);

    for (int s = 2; s < 5; s++) {
        C3D_TexEnv* env = C3D_GetTexEnv(s);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    }
}

//--- Public API -----------------------------------------------------------------

// Wrap a reflection render target's VRAM color buffer as a sampleable texture.
// Sampler parameters (wrap/filter/LOD) are copied from a normally initialized
// dummy texture so the manual wrap behaves identically.
void Water_SetReflectionSource(C3D_RenderTarget* target)
{
    if (!target || !target->frameBuf.colorBuf) return;

    C3D_Tex dummy;
    if (!C3D_TexInit(&dummy, 8, 8, GPU_RGBA8)) return;

    memset(&g_reflTex, 0, sizeof(g_reflTex));
    g_reflTex.data   = target->frameBuf.colorBuf;
    g_reflTex.fmt    = GPU_RGBA8;
    g_reflTex.width  = target->frameBuf.width;
    g_reflTex.height = target->frameBuf.height;
    g_reflTex.size   = C3D_CalcColorBufSize(target->frameBuf.width,
                                            target->frameBuf.height, GPU_RB_RGBA8);
    g_reflTex.param    = dummy.param;
    // The vertex shader supplies raw clip coordinates and texcoord0w.
    // Projection2D performs the perspective divide per fragment on PICA200.
    g_reflTex.param   &= ~GPU_TEXTURE_MODE(7);
    g_reflTex.param   |=  GPU_TEXTURE_MODE(GPU_TEX_PROJECTION);
    // Linear filtering: the reflection is half-res, bilinear upscale looks
    // far better than nearest and hides the low resolution.  Clamp wrapping
    // is essential for projective UVs at the edge of the reflection target.
    C3D_TexSetFilter(&g_reflTex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&g_reflTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    g_reflTex.border   = dummy.border;
    g_reflTex.lodParam = dummy.lodParam;

    C3D_TexDelete(&dummy);
    g_reflTexReady = true;
}

bool Water_Init(void)
{
    initWaves();
    buildWaterMesh();
    memset(&g_charState, 0, sizeof(g_charState));
    memset(&g_ripple, 0, sizeof(g_ripple));
    g_wakeX = g_wakeZ = g_wakeStrength = 0;

    // Load vertex shader
    g_waterDVLB = DVLB_ParseFile((u32*)water_shbin, water_shbin_size);
    if (!g_waterDVLB) return false;

    shaderProgramInit(&g_waterProgram);
    shaderProgramSetVsh(&g_waterProgram, &g_waterDVLB->DVLE[0]);
    C3D_BindProgram(&g_waterProgram);

    uLoc_projection = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "projection");
    uLoc_view       = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "view");
    uLoc_reflectProjView = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "reflectProjView");
    uLoc_waveParams = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "waveParams");
    uLoc_waveState  = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "waveState");
    uLoc_breakers = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader,"breakers");
    uLoc_backlight = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader,"backlight");
    uLoc_timeConst  = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "timeConst");
    uLoc_cameraPos  = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "cameraPos");
    uLoc_charData   = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "charData");
    uLoc_rippleData = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "rippleData");
    uLoc_wakeDir = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "wakeDir");
    uLoc_detailUV   = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "detailUV");
    uLoc_skyColor = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "skyColor");
    uLoc_tint = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "tint");
    uLoc_cloud = shaderInstanceGetUniformLocation(g_waterProgram.vertexShader, "cloudUV");

    // Copy vertex data to linear memory (VBO)
    g_waterVboData = linearAlloc(g_vertexCount * sizeof(WaterVertex));
    memcpy(g_waterVboData, g_vertices, g_vertexCount * sizeof(WaterVertex));
    GSPGPU_FlushDataCache((u32*)g_waterVboData, g_vertexCount * sizeof(WaterVertex));

    // Indices must be in GPU-accessible linear memory
    u16* linearIndices = (u16*)linearAlloc(g_indexCount * sizeof(u16));
    memcpy(linearIndices, g_indices, g_indexCount * sizeof(u16));
    GSPGPU_FlushDataCache((u32*)linearIndices, g_indexCount * sizeof(u16));
    free(g_indices);
    g_indices = linearIndices;

    initFragmentLighting();

    return true;
}

static float rippleStrength(void)
{
    if (!g_ripple.active) return g_wakeStrength;
    float t = g_ripple.age / g_ripple.life;
    return g_ripple.strength * fminf(1.0f, 10.0f*t) * (1.0f-t);
}

static void spawnRipple(float x, float z, float strength, float life)
{
    g_ripple.x = x;
    g_ripple.z = z;
    g_ripple.age = 0.0f;
    g_ripple.strength = strength;
    g_ripple.life = life;
    g_ripple.active = true;
}

void Water_ToggleOptical(void)
{
    opticalWater = !opticalWater;
}

void Water_Update(float deltaTime)
{
    // Integrate speed rather than rescaling elapsed time: no phase jump when
    // the storm starts or stops. Both the CPU and GPU use this same swell.
    float gale = Storm_Gust();
    swell = 1+1.45f*Storm_Strength();
    g_time += deltaTime*(1+0.78f*gale);
    detailTime += deltaTime*(1+1.9f*Rain_Intensity()+1.65f*gale);

    if (g_ripple.active) {
        g_ripple.age += deltaTime;
        if (g_ripple.age >= g_ripple.life)
            g_ripple.active = false;
    }

    const float vx = g_charState.velocity[0];
    const float vz = g_charState.velocity[2];
    const float speed = sqrtf(vx * vx + vz * vz);
    if (g_charState.waterImpact)
        spawnRipple(g_charState.position[0], g_charState.position[2], 1.5f, 0.82f);

    // The impact temporarily owns the displacement slot. Otherwise a steady
    // bow wave travels with the swimmer and decays in place when they stop.
    if (g_ripple.active) {
        g_wakeX = g_wakeZ = g_wakeStrength = 0;
        return;
    }
    float target = 0;
    if (g_charState.inWater && speed > 0.12f) {
        g_wakeX = 0.71f * vx / speed;
        g_wakeZ = 0.71f * vz / speed;
        g_ripple.x = g_charState.position[0];
        g_ripple.z = g_charState.position[2];
        float depth = -Scene_TerrainHeight(g_ripple.x,g_ripple.z);
        float immersion = fminf(1,fmaxf(0,depth));
        target = fminf(speed / 3.5f, 1.0f)*(.84f+.46f*immersion);
    }
    g_ripple.age = 0;
    g_wakeStrength += (target - g_wakeStrength) * fminf(1, deltaTime * (target>0 ? 9 : 4));
    if (g_wakeStrength < 0.001f) g_wakeStrength = 0;
}

void Water_SetCharacterState(const CharacterState* state)
{
    memcpy(&g_charState, state, sizeof(CharacterState));
}

const CharacterState* Water_GetCharacterState(void)
{
    return &g_charState;
}

static float waveSin(float phase)
{
    const float pi = (float)M_PI;
    phase -= 2*pi * floorf(phase/(2*pi) + 0.5f);
    return (4/(pi*pi)) * phase * (pi - fabsf(phase));
}

// CPU-side wave height, matching the vertex shader (including depth attenuation).
float Water_GetHeight(float x, float z)
{
    return Water_GetHeightAtDepth(x,z,WATER_LEVEL - Scene_TerrainHeight(x,z));
}

float Water_GetHeightAtDepth(float x, float z, float depth)
{
    float att = depth * 0.25f + 0.10f;
    if (att < 0.10f) att = 0.10f;

    float height = 0.0f;

    for (int i = 0; i < NUM_WAVES; i++) {
        float dot = g_waves[i].direction[0] * x + g_waves[i].direction[1] * z;
        float phase = g_waves[i].frequency * dot
                    + g_waves[i].speed * g_waves[i].frequency * g_time
                    + g_waves[i].phase;
        height += g_waves[i].amplitude * swell * att * waveSin(phase);
    }

    if (g_ripple.active || g_wakeStrength > 0) {
        const float dx = x - g_ripple.x;
        const float dz = z - g_ripple.z;
        float distSq = dx*dx + dz*dz;
        if (distSq < MIN_RIPPLE_DIST_SQ) distSq = MIN_RIPPLE_DIST_SQ;
        const float dist = sqrtf(distSq);

        const float along = dx*g_wakeX + dz*g_wakeZ;
        const float phase = (dist + along) * RIPPLE_FREQUENCY - g_ripple.age * RIPPLE_SPEED;
        const float front = fmaxf(0, along);
        const float spatialAtten = 1.0f / (1.0f + distSq * RIPPLE_DECAY + 3*front*front);
        height += RIPPLE_AMPLITUDE * rippleStrength() * spatialAtten * waveSin(phase);
    }

    return height;
}

void Water_Render(void)
{
    C3D_BindProgram(&g_waterProgram);

    // --- Configure GLOBAL attribute state ---
    C3D_AttrInfo* attrInfo = C3D_GetAttrInfo();
    AttrInfo_Init(attrInfo);
    AttrInfo_AddLoader(attrInfo, 0, GPU_FLOAT, 3); // v0 = position
    AttrInfo_AddLoader(attrInfo, 1, GPU_FLOAT, 1); // v1 = depth

    C3D_BufInfo* bufInfo = C3D_GetBufInfo();
    BufInfo_Init(bufInfo);
    BufInfo_Add(bufInfo, g_waterVboData, sizeof(WaterVertex), 2, 0x10);

    // --- Uniforms ---
    const C3D_Mtx* view = Camera_GetViewMatrix();
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_projection, Camera_GetProjMatrix());
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, view);
    if (uLoc_reflectProjView >= 0) {
        static C3D_Mtx previousClip;
        static bool captured;
        C3D_Mtx reflectProjView;
        Mtx_Multiply(&reflectProjView, Camera_GetProjMatrix(),
                     Camera_GetReflectViewMatrix());
        // The RTT is written after this draw. Project with the camera that
        // actually produced its pixels, even while orbiting the player.
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_reflectProjView,
                         opticalWater && captured ? &previousClip : &reflectProjView);
        previousClip = reflectProjView;
        captured = true;
    }

    for (int i = 0; i < NUM_WAVES; i++) {
        float w = g_waves[i].speed * g_waves[i].frequency;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_waveParams + i,
            g_waves[i].direction[0], g_waves[i].direction[1],
            g_waves[i].amplitude*swell, g_waves[i].frequency);
        C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_waveState + i,
            w, 0.5f, g_waves[i].phase, 0.0f);
    }

    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_breakers,0.235f,0.094f,1.56f*Storm_Strength(),
                  opticalWater ? 1 : 0);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_timeConst, g_time, 1.0f, 0.5f, 0.0f);

    const float* camPos = Camera_GetPosition();
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_cameraPos,
        camPos[0], camPos[1], camPos[2], 0.0f);

    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_charData,
        g_ripple.x, g_ripple.z,
        rippleStrength(), g_ripple.age);
    // Keep the playable area on the positive side of ProcTex's absolute
    // coordinates. Its noise repeats after 16 tiles at integer frequencies.
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_detailUV, 0.14f, 0.14f,
                  6+fmodf(detailTime*.031f,16), 22-fmodf(detailTime*.084f,16));

    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_rippleData,
        RIPPLE_AMPLITUDE, RIPPLE_FREQUENCY, RIPPLE_SPEED, RIPPLE_DECAY);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_wakeDir, g_wakeX, 0, g_wakeZ, 3.0f);

    const DayLight* light = DayCycle_Get();
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_skyColor,
        light->horizon[0], light->horizon[1], light->horizon[2], 1);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_tint,
        light->tint[0], light->tint[1], light->tint[2],
        opticalWater && g_reflTexReady ? 0.18f : 1);
    C3D_LightSpecular0(&g_sunLight, light->specular[0], light->specular[1], light->specular[2]);
    C3D_LightSpecular1(&g_sunLight, light->specular[0], light->specular[1], light->specular[2]);
    const float* dir = light->direction;
    C3D_FVUnifSet(GPU_VERTEX_SHADER,uLoc_backlight,dir[0],dir[1],dir[2],
                  Scene_DetailsEnabled() ? light->shadowStrength : 0);
    C3D_FVec sunWorld = FVec4_New(dir[0], dir[1], dir[2], 0.0f);
    C3D_FVec sunView = Mtx_MultiplyFVec4(view, sunWorld);
    C3D_LightPosition(&g_sunLight, &sunView);

    // --- TEV: vertex color + reflection + per-pixel specular ---
    if (g_reflTexReady) {
        // The reflection target was rendered last frame — invalidate
        // the texture cache for its VRAM range, then bind as texture unit 0.
        C3D_TexFlush(&g_reflTex);
        C3D_TexBind(0, &g_reflTex);
    }
    setupWaterTexEnv();
    if (g_detailReady) {
        C3D_TexBind(1, &g_detail);
        C3D_TexEnv* env = C3D_GetTexEnv(3);
        C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE1, 0);
        C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA, 0);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_ADD_SIGNED);
    }

    Clouds_Receive(uLoc_cloud, 4);
    SurfaceNoise_BindWater(detailTime);
    // --- Render state ---
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);

    // --- Alpha blending: depth-based transparency from the vertex shader ---
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);

    // --- Draw ---
    // Reapply the environment after the character's positional light.
    C3D_LightEnvBumpMode(&g_lightEnv,g_detailReady ? GPU_BUMP_AS_BUMP : GPU_BUMP_NOT_USED);
    C3D_LightEnvBind(&g_lightEnv);
    drawTiles(false);
    SurfaceNoise_End();
    C3D_TexEnvInit(C3D_GetTexEnv(5));
    C3D_LightEnvBind(NULL);
    Rain_Fog(false); // Shadow pass multiplies visibility, not radiance.
    if (Shadow_BeginWater(uLoc_reflectProjView)) {
        C3D_FVUnifSet(GPU_VERTEX_SHADER, uLoc_timeConst, g_time, 1, 0.5f, 1);
        drawTiles(true);
        C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
    }

    // Restore opaque blending for the other passes (global citro3d state).
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                   GPU_ONE, GPU_ZERO,
                   GPU_ONE, GPU_ZERO);
}

void Water_Destroy(void)
{
    if (g_detailReady) C3D_TexDelete(&g_detail);
    if (g_vertices)    { free(g_vertices); g_vertices = NULL; }
    if (g_indices)     { linearFree(g_indices);  g_indices  = NULL; }
    if (g_waterVboData) { linearFree(g_waterVboData); g_waterVboData = NULL; }

    shaderProgramFree(&g_waterProgram);
    if (g_waterDVLB) { DVLB_Free(g_waterDVLB); g_waterDVLB = NULL; }
}
