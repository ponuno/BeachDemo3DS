#include <3ds.h>
#include <math.h>
#include "shadow.h"
#include "daycycle.h"
#include "scene.h"
#include "character.h"
#include "shadow_shbin.h"

#define MAP_SIZE 512
#define MAP_SPAN 32.0f
#define DEPTH_SPAN 160.0f

static C3D_RenderTarget* target;
static C3D_Tex map;
static C3D_Mtx lightClip, lightUV;
static DVLB_s* binary;
static shaderProgram_s program;
static int clipLoc = -1;
static bool enabled = true;
static bool active;

static void updateMatrices(void)
{
    const float* p = Character_GetPosition();
    const float* dir = DayCycle_Get()->direction;
    C3D_FVec direction = FVec3_New(dir[0], dir[1], dir[2]);
    Mtx_LookAt(&lightClip, direction, FVec3_New(0,0,0), FVec3_New(0,1,0), false);
    // Snap translation in the rotating light basis to avoid crawling edges.
    for (int i = 0; i < 2; ++i) {
        C3D_FVec* row = &lightClip.r[i];
        float center = row->x*p[0] + row->z*p[2];
        row->w = -roundf(center * (MAP_SIZE / MAP_SPAN)) * (MAP_SPAN / MAP_SIZE);
        *row = FVec4_Scale(*row, 2.0f / MAP_SPAN);
        lightUV.r[i] = FVec4_Scale(*row, 0.5f);
        lightUV.r[i].w += 0.5f;
    }
    // PICA clip Z is [-1,0] and the default depth scale is -1. Shadow
    // comparison needs smaller depths toward the sun, unlike the main pass.
    lightClip.r[2] = FVec4_Scale(lightClip.r[2], 1.0f / DEPTH_SPAN);
    lightClip.r[2].w = -0.5f;
    lightUV.r[2] = FVec4_Scale(lightClip.r[2], -1);
    lightUV.r[3] = lightClip.r[3];
}

void Shadow_Init(void)
{
    Mtx_Identity(&lightUV);
    // Packed D24 + intensity lives in the color attachment. No depth buffer.
    target = C3D_RenderTargetCreate(MAP_SIZE, MAP_SIZE, GPU_RB_RGBA8, -1);
    if (!target) return;
    map.data = target->frameBuf.colorBuf;
    map.width = map.height = MAP_SIZE;
    map.size = MAP_SIZE * MAP_SIZE * 4;
    map.fmt = GPU_RGBA8;
    map.param = GPU_TEXTURE_MODE(GPU_TEX_SHADOW_2D) | GPU_TEXTURE_SHADOW_PARAM;
    map.border = 0xffffffff;
    C3D_TexSetFilter(&map, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&map, GPU_CLAMP_TO_BORDER, GPU_CLAMP_TO_BORDER);
    binary = DVLB_ParseFile((u32*)shadow_shbin, shadow_shbin_size);
    if (!binary) return;
    shaderProgramInit(&program);
    if (shaderProgramSetVsh(&program, &binary->DVLE[0]) != 0) return;
    clipLoc = shaderInstanceGetUniformLocation(program.vertexShader, "lightClip");
    if (clipLoc < 0) return;

    enabled = true;
}

void Shadow_DrawCaster(void* vbo, int stride, int count)
{
    C3D_BufInfo* buf = C3D_GetBufInfo();
    BufInfo_Init(buf);
    BufInfo_Add(buf, vbo, stride, 2, 0x10);
    C3D_DrawArrays(GPU_TRIANGLES, 0, count);
}

bool Shadow_IsEnabled(void)
{
    return enabled;
}

void Shadow_Render(void)
{
    if (hidKeysDown() & KEY_Y) enabled = !enabled;
    if (clipLoc < 0) return;
    active = enabled && DayCycle_Get()->shadowStrength > 0;
    if (!active) return;
    updateMatrices();
    C3D_RenderTargetClear(target, C3D_CLEAR_COLOR, 0xffffffff, 0);
    C3D_FrameDrawOn(target);
    C3D_TexBind(0, NULL);
    C3D_LightEnvBind(NULL);
    C3D_BindProgram(&program);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, clipLoc, &lightClip);
    C3D_AttrInfo* attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 3);
    for (int i = 0; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnvSrc(C3D_GetTexEnv(0), C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_FragOpMode(GPU_FRAGOPMODE_SHADOW);
    C3D_FragOpShadow(0, 1);
    Scene_RenderCasters();
    Character_RenderCaster();
    C3D_FragOpMode(GPU_FRAGOPMODE_GL);
    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
}

static void bindMap(int matrixLoc)
{
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, matrixLoc, &lightUV);
    C3D_TexBind(0, &map);
    C3D_TexShadowParams(false, 0.085f / DEPTH_SPAN);
}

bool Shadow_Receive(int matrixLoc)
{
    // Time of day still affects models when Y disables the shadow map.
    DayCycle_TintStage(2);
    if (!active) return false;
    bindMap(matrixLoc);
    // Models carry pre-lit RGB, with no normals. Keep both endpoints of the
    // shadow blend in vertex color space, independent of fragment lighting.
    C3D_LightEnvBind(NULL);
    C3D_TexEnv* shade = C3D_GetTexEnv(0);
    C3D_TexEnvColor(shade, DayCycle_ShadowColor(0.53f, 0.60f, 0.70f));
    C3D_TexEnvSrc(shade, C3D_RGB, GPU_PRIMARY_COLOR, GPU_CONSTANT, 0);
    C3D_TexEnvFunc(shade, C3D_RGB, GPU_MODULATE);

    // Hardware Shadow2D returns visibility: 1 = original RGB, 0 = shaded RGB.
    C3D_TexEnv* mix = C3D_GetTexEnv(1);
    C3D_TexEnvSrc(mix, C3D_RGB, GPU_PRIMARY_COLOR, GPU_PREVIOUS, GPU_TEXTURE0);
    C3D_TexEnvFunc(mix, C3D_RGB, GPU_INTERPOLATE);
    return true;
}

bool Shadow_BeginWater(int matrixLoc)
{
    if (!active) return false;
    bindMap(matrixLoc);
    // Unit 0 is also required for projected reflections. Multiply the
    // finished surface by lerp(shadow tint, white, visibility) at equal Z.
    for (int i = 0; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnv* stage = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(stage, C3D_RGB, GPU_PRIMARY_COLOR, GPU_CONSTANT, GPU_TEXTURE0);
    C3D_TexEnvColor(stage, DayCycle_ShadowColor(0.57f, 0.67f, 0.78f));
    C3D_TexEnvFunc(stage, C3D_RGB, GPU_INTERPOLATE);
    C3D_DepthTest(true, GPU_EQUAL, GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_DST_COLOR, GPU_ZERO, GPU_ZERO, GPU_ONE);
    return true;
}

bool Shadow_CoversWater(float x0, float z0, float x1, float z1)
{
    // Conservative box vs. the two orthographic map axes. Include horizontal
    // Gerstner drift and the combined swell and impact height.
    for (int i = 0; i < 2; ++i) {
        const C3D_FVec* r = &lightClip.r[i];
        float center = r->w + 0.5f * (r->x*(x0+x1) + r->z*(z0+z1));
        float radius = fabsf(r->x)*(0.5f*(x1-x0)+0.5f) +
                       fabsf(r->z)*(0.5f*(z1-z0)+0.5f) + fabsf(r->y)*1.2f;
        if (fabsf(center) > 1.0f + radius) return false;
    }
    return true;
}

void Shadow_Destroy(void)
{
    if (program.vertexShader) shaderProgramFree(&program);
    if (binary) DVLB_Free(binary);
    if (target) C3D_RenderTargetDelete(target);
}
