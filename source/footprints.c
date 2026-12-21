#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <string.h>
#include "footprints.h"
#include "fx.h"
#include "scene.h"
#include "camera.h"
#include "daycycle.h"
#include "water.h"
#include "rain.h"

// 8 x 4 independent tiles in one linear-memory atlas.
#define COUNT 32
#define W 16
#define H 32
#define SIZE 128
#define LIFE 7.0f

typedef struct {
    float x,y,z, ux,uz, vx,vz, wet, life;
    float height[9];
    bool fresh;
} Print;

typedef struct {
    float nx,ny,nz, cavity, rim;
    int offset;
} Sample;

static Print prints[COUNT];
static Sample relief[W*H];
static int samples, head;
static unsigned frame;
static FXVertex* vertices;
static C3D_Tex atlas;

static float saturate(float x)
{
    return fminf(1, fmaxf(0,x));
}

// Right foot in texel units: heel, outer arch, ball and five toe pads.
static float depth(float x, float y)
{
    static const float pads[][4] = {
        {7.8f,6.6f,4.0f,4.8f}, {9.7f,12.5f,2.7f,7.0f},
        {7.6f,19.5f,5.9f,5.0f}, {4.0f,27.2f,2.0f,2.5f},
        {7.2f,27.4f,1.25f,1.8f}, {9.6f,26.6f,1.1f,1.6f},
        {11.7f,25.5f,1.0f,1.4f}, {13.4f,23.8f,0.9f,1.2f}
    };
    float d = 0;
    for (unsigned i=0; i<sizeof(pads)/sizeof(pads[0]); ++i) {
        float u = (x-pads[i][0])/pads[i][2], v = (y-pads[i][1])/pads[i][3];
        d = fmaxf(d, 1-u*u-v*v);
    }
    return saturate(d*1.65f);
}

static void buildRelief(void)
{
    static const int spread[8] = {0,1,4,5,16,17,20,21};
    float d[H][W];
    for (int j=0; j<H; ++j)
        for (int i=0; i<W; ++i)
            d[j][i] = depth(i+0.5f,j+0.5f);
    samples = 0;
    for (int j=1; j<H-1; ++j) for (int i=1; i<W-1; ++i) {
        float dx = d[j][i+1]-d[j][i-1], dz = d[j+1][i]-d[j-1][i];
        float slope = dx*dx+dz*dz;
        if (d[j][i]==0 && slope==0) continue;
        float inv = 1/sqrtf(1+slope);
        Sample* s = &relief[samples++];
        s->nx = dx*inv;
        s->ny = inv;
        s->nz = dz*inv;
        s->cavity = d[j][i];
        s->rim = saturate(slope)*(1-s->cavity);
        s->offset = (j/8*(SIZE/8)+i/8)*64 + spread[i&7] + 2*spread[j&7];
    }
}

void Footprints_Init(void)
{
    // Limit minification to one level so neighbouring tiles stay isolated.
    C3D_TexInitParams params = { SIZE, SIZE, 1, GPU_RGBA8, GPU_TEX_2D, false };
    if (!C3D_TexInitWithParams(&atlas,NULL,params)) return;
    vertices = linearAlloc(COUNT*24*sizeof(FXVertex));
    if (!vertices) { C3D_TexDelete(&atlas); return; }
    memset(atlas.data,0,SIZE*SIZE*4);
    C3D_TexSetFilter(&atlas,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetFilterMipmap(&atlas,GPU_LINEAR);
    C3D_TexSetWrap(&atlas,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    buildRelief();
}

void Footprints_Step(float x, float z, float facing, int side, float stride)
{
    if (!vertices) return;
    float sn = sinf(facing), cs = cosf(facing);
    x += sn*stride + cs*side*0.12f;
    z += cs*stride - sn*side*0.12f;
    float y = Scene_MeshHeight(x,z);
    if (y < -0.035f || (z>14 && y>0.9f)) return;
    Print* p = &prints[head];
    head = (head+1)%COUNT;
    p->x=x; p->y=y; p->z=z;
    // Mirror both the shape and the tangent frame on the other foot.
    p->vx = sinf(facing+side*0.09f);
    p->vz = cosf(facing+side*0.09f);
    p->ux = side*p->vz;
    p->uz = -side*p->vx;
    p->wet = fmaxf(Rain_Wetness(),saturate(1-y*2.7f));
    p->fresh = true;
    p->life = LIFE;
    for (int i=0; i<9; ++i) {
        float u = (i%3-1)*0.11f, v = (i/3-1)*0.22f;
        p->height[i] = Scene_MeshHeight(x+p->ux*u+p->vx*v,z+p->uz*u+p->vz*v)+0.006f;
    }
}

static void shade(const Print* p, int tile)
{
    const DayLight* light = DayCycle_Get();
    const float* l = light->direction;
    float lx = l[0]*p->ux + l[2]*p->uz, lz = l[0]*p->vx + l[2]*p->vz;
    const float* eye = Camera_GetPosition();
    float x = eye[0]-p->x, y = eye[1]-p->y, z = eye[2]-p->z;
    float inv = 1/sqrtf(x*x+y*y+z*z+0.0001f);
    float hx = lx+(x*p->ux+z*p->uz)*inv, hy = l[1]+y*inv;
    float hz = lz+(x*p->vx+z*p->vz)*inv;
    inv = 1/sqrtf(hx*hx+hy*hy+hz*hz+0.0001f);
    hx*=inv; hy*=inv; hz*=inv;
    float direct = light->shadowStrength;
    float rough = 0.84f-0.42f*p->wet;
    float a2 = rough*rough*rough*rough;
    u32* pixels = (u32*)atlas.data + (tile/8*4*16 + tile%8*2)*64;
    for (int i=0; i<samples; ++i) {
        const Sample* s = &relief[i];
        float nl = fmaxf(0,s->nx*lx+s->ny*l[1]+s->nz*lz);
        float nh = saturate(s->nx*hx+s->ny*hy+s->nz*hz);
        // GGX lobe with bounded peak, relative to the already lit beach.
        float denom = 1+(a2-1)*nh*nh;
        float sheen = 0.36f*nl*a2*a2/(denom*denom);
        float ao = (0.32f+0.14f*p->wet)*s->cavity;
        float gain = 1-ao+0.11f*s->rim + direct*(0.78f*(nl-l[1])+sheen);
        // Premultiplied gain: dst * (1 - alpha + rgb). Preserve terrain tint
        // and existing shadow-map visibility, including under palm trees.
        u32 value = (u32)(160*fmaxf(0.18f,fminf(1.59f,gain))+0.5f);
        pixels[s->offset] = (value*0x01010100u) | 160u;
    }
}

void Footprints_Render(float dt)
{
    if (!vertices) return;
    static const int order[24] = {0,3,1,1,3,4, 1,4,2,2,4,5,
                                  3,6,4,4,6,7, 4,7,5,5,7,8};
    int count = 0;
    bool changed = false;
    ++frame;
    for (int i=0; i<COUNT; ++i) {
        Print* p = &prints[i];
        if (p->life<=0) continue;
        p->life -= dt*(1+2.2f*Rain_Intensity());
        if (p->y<0.16f && Water_GetHeight(p->x,p->z)+0.045f>p->y)
            p->life = fminf(p->life,2.0f)-dt*5;
        if (p->life<=0) continue;
        // Spread CPU shading over four frames; a new step is always immediate.
        if (p->fresh || (i+frame)%4==0 || (hidKeysDown() & KEY_X)) {
            shade(p,i);
            changed = true;
            p->fresh = false;
        }
        float fade = saturate(p->life*0.5f);
        for (int k=0; k<24; ++k) {
            int j = order[k];
            float u = (j%3-1)*0.11f, v = (j/3-1)*0.22f;
            vertices[count++] = (FXVertex){
                {p->x+p->ux*u+p->vx*v,p->height[j],p->z+p->uz*u+p->vz*v},
                {fade,fade,fade,fade},
                {(i%8*W+1+j%3*7)/(float)SIZE,1-(i/8*H+1+j/3*15)/(float)SIZE}
            };
        }
    }
    if (!count) return;
    if (changed) {
        C3D_TexGenerateMipmap(&atlas,GPU_TEXFACE_2D);
        C3D_TexFlush(&atlas);
    }
    GSPGPU_FlushDataCache((u32*)vertices,count*sizeof(FXVertex));
    FX_Bind(vertices);
    C3D_TexBind(0,&atlas);
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env,C3D_Both,GPU_PRIMARY_COLOR,GPU_TEXTURE0,0);
    C3D_TexEnvFunc(env,C3D_Both,GPU_MODULATE);
    C3D_LightEnvBind(NULL);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_DST_COLOR,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
    C3D_DrawArrays(GPU_TRIANGLES,0,count);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
}

void Footprints_Destroy(void)
{
    if (!vertices) return;
    linearFree(vertices);
    vertices = NULL;
    C3D_TexDelete(&atlas);
}
