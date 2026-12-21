#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include "rain.h"
#include "daycycle.h"
#include "camera.h"
#include "scene.h"
#include "sand.h"
#include "storm.h"
#include "water.h"
#include "fx.h"

// One triangle per streak, up to two little jets and a textured dimple per hit.
#define DROPS 896
#define HITS 96
#define HALF_BOX 10.5f
#define RATE 22050

typedef struct {
    float x,y,z,speed,size;
} Drop;

typedef struct {
    float x,y,z,age,size;
    bool sea, puddle;
} Hit;

static Drop drops[DROPS];
static Hit hits[HITS];
static int nextHit, nverts;
static FXVertex* verts;
static C3D_Tex ripple;
static C3D_FogLut mist, clearFog;
static C3D_FogLut* fogLut;
static int fogLevel;
static u64 previous;
static bool raining, started, storm;

bool Rain_Requested(void) { return raining; }
bool Rain_StormRequested(void) { return storm; }
static float dt, phase, cover, intensity, wetness, wind, clockTime;
static u32 seed = 431175;
static ndspWaveBuf sound[2];
static bool audio;

static float random01(void)
{
    seed = seed*1664525u+1013904223u;
    return (seed>>8)*(1.0f/16777216);
}

static float clamp01(float x) { return fminf(1,fmaxf(0,x)); }
static float smooth(float x)
{
    x = clamp01(x);
    return x*x*(3-2*x);
}

float Rain_Cover(void) { return cover; }
float Rain_Intensity(void) { return intensity; }
float Rain_Wetness(void) { return wetness; }

// Two different loop lengths keep the stereo patter from repeating in sync.
// Only the gains change at runtime. DSP is optional on homebrew installations.
static void initAudio(void)
{
    // A CIA can have dsp::DSP access but no DSP RAM mappings. ndspInit
    // writes to both banks internally, before it can return an error.
    for (u32 bank=0x1ff50000; bank<=0x1ff70000; bank+=0x20000) {
        MemInfo info;
        PageInfo page;
        if (R_FAILED(svcQueryMemory(&info,&page,bank)) ||
            (info.perm & MEMPERM_READWRITE)!=MEMPERM_READWRITE ||
            info.size < bank-info.base_addr+0x8000) return;
    }
    if (R_FAILED(ndspInit())) return;
    audio = true;
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    for (int ch=0;ch<2;++ch) {
        int n = RATE*2+ch*11917;
        s16* pcm = linearAlloc(n*sizeof(s16));
        if (!pcm) continue;
        float low=0, mid=0, tap=0;
        for (int i=0;i<n;++i) {
            float noise = 2*random01()-1;
            low += 0.037f*(noise-low);
            mid += 0.39f*(noise-mid);
            tap *= 0.985f;
            if (random01()<0.0028f) tap = random01();
            float edge = clamp01(fminf(i,n-1-i)/128.0f);
            pcm[i] = (s16)(edge*(6600*low+3000*mid+(950+5200*tap)*noise));
        }
        DSP_FlushDataCache(pcm,n*sizeof(s16));
        sound[ch].data_vaddr = pcm;
        sound[ch].nsamples = n;
        sound[ch].looping = true;
        ndspChnReset(ch);
        ndspChnSetRate(ch,RATE);
        ndspChnSetFormat(ch,NDSP_FORMAT_MONO_PCM16);
        float mute[12] = {0};
        ndspChnSetMix(ch,mute);
        ndspChnWaveBufAdd(ch,&sound[ch]);
        ndspChnSetPaused(ch,true);
    }
}

void Rain_Init(void)
{
    if (!C3D_TexInit(&ripple,32,32,GPU_RGBA8)) return;
    verts = linearAlloc((3*DROPS+12*HITS)*sizeof(FXVertex));
    if (!verts) { C3D_TexDelete(&ripple); return; }
    // Thin crest with a softer secondary edge. Opaque corners at UV=0
    // supply solid alpha for the streaks and splash triangles in the same draw.
    static const int bits[] = {0,1,4,5,16,17,20,21};
    u32* pixels = ripple.data;
    for (int j=0;j<32;++j) for (int i=0;i<32;++i) {
        float x = i-15.5f, y = j-15.5f, r = sqrtf(x*x+y*y);
        float a = clamp01(1-fabsf(r-11.2f)*0.46f)+0.4f*clamp01(1-fabsf(r-7)*0.65f);
        if ((i==0 || i==31) && (j==0 || j==31)) a=1;
        int k = (j/8*4+i/8)*64 + bits[i&7]+2*bits[j&7];
        pixels[k] = 0xffffff00u|(u32)(255*a);
    }
    C3D_TexSetFilter(&ripple,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&ripple,GPU_REPEAT,GPU_REPEAT);
    C3D_TexFlush(&ripple);
    // PICA200 fog corruption workaround: toggling GPU_NO_FOG/GPU_FOG between
    // draws can randomly break depth, blending or TEV state on retail units.
    // Keep GPU_FOG selected for the entire program and use an identity LUT
    // for passes that do not want fog. Same-mode LUT swaps are safe.
    float clear[256];
    for (int i=0;i<128;++i) clear[i]=1.0f;
    for (int i=128;i<256;++i) clear[i]=0.0f;
    FogLut_FromArray(&clearFog,clear);
    C3D_FogLutBind(&clearFog);
    fogLut=&clearFog;
    C3D_FogColor(0x00ffffff);
    C3D_FogGasMode(GPU_FOG,GPU_PLAIN_DENSITY,false);
    initAudio();
    Storm_Init(audio);
}

void Rain_Update(u64 ticks, bool toggle)
{
    if (!verts) return;
    if (toggle) {
        raining = storm || !raining;
        storm = false;
    } else if (hidKeysDown()&KEY_DLEFT) storm = !storm;
    dt = previous ? fminf(0.0667f,(ticks-previous)/(float)SYSCLOCK_ARM11) : 0;
    previous = ticks;
    Storm_Update(dt,storm);
    if (!raining && !storm && phase==0 && wetness==0) return;
    phase = clamp01(phase + dt*(raining || storm ? 0.29f : -0.37f));
    cover = smooth(phase*1.35f);
    clockTime += dt;
    float gust = 0.6f*sinf(clockTime*1.73f)+0.4f*sinf(clockTime*0.68f);
    wind = 3.2f+1.4f*gust+9.5f*Storm_Gust();
    intensity = smooth((phase-0.21f)/0.79f)*clamp01(0.91f+0.09f*gust+0.15f*Storm_Strength());
    wetness = clamp01(wetness+dt*(intensity*0.34f-0.052f));
    if (audio) for (int ch=0;ch<2;++ch) {
        if (!sound[ch].data_vaddr) continue;
        float mix[12]={0};
        mix[ch] = intensity*0.78f;
        mix[1-ch] = intensity*0.24f;
        ndspChnSetMix(ch,mix);
        ndspChnSetPaused(ch,intensity==0);
    }
}

void Rain_Fog(bool enabled)
{
    if (!enabled) {
        if (fogLut!=&clearFog) {
            fogLut=&clearFog;
            C3D_FogLutBind(fogLut);
        }
        return;
    }
    // Clear-air haze uses the same hardware curve as rain. Build it on
    // first use inside a frame, even when Rain_Update skips dry weather.
    int level = 8+(int)(cover*(24+8*Storm_Strength())+.5f);
    if (level!=fogLevel) {
        fogLevel=level;
        float data[256], last=0;
        for (int i=0;i<=128;++i) {
            float dist=FogLut_CalcZ(i/128.0f,.1f,300);
            float nearClear=10*(1-fminf(1,(level-8)/24.0f));
            float visibility=1-(level/32.0f)*.77f*(1-expf(-fmaxf(0,dist-nearClear)*.022f));
            if (i<128) data[i]=visibility;
            if (i) data[127+i]=visibility-last;
            last=visibility;
        }
        FogLut_FromArray(&mist,data);
    }
    if (fogLut!=&mist) {
        fogLut=&mist;
        C3D_FogLutBind(fogLut);
    }
    // Update the color register directly so citro3d does not queue a
    // mid-frame TEXENV_UPDATE_BUFFER write (same hardware erratum).
    const float* c = DayCycle_Get()->horizon;
    u32 color=(u32)(255*c[0])|((u32)(255*c[1])<<8)|((u32)(255*c[2])<<16);
    GPUCMD_AddWrite(GPUREG_FOG_COLOR, color);
}

static void resetDrop(Drop* p,float cx,float cz,float top,bool scatter)
{
    p->x = cx+(2*random01()-1)*HALF_BOX;
    p->z = cz+(2*random01()-1)*HALF_BOX;
    p->y = scatter ? random01()*top : top+random01()*0.5f;
    p->size = random01();
    p->speed = 7.8f+4.4f*p->size;
}

static void streak(float x,float y,float z,float tx,float ty,float tz,
                   float width,float alpha,const C3D_FVec* right)
{
    float dx = right->x*width, dz = right->z*width;
    verts[nverts++] = (FXVertex){{x-dx,y,z-dz},{0.73f,0.88f,1,alpha},{0,0}};
    verts[nverts++] = (FXVertex){{x+dx,y,z+dz},{0.91f,0.97f,1,alpha},{0,0}};
    verts[nverts++] = (FXVertex){{x+tx,y+ty,z+tz},{0.7f,0.83f,1,0},{0,0}};
}

static void fall(const float* eye,const C3D_Mtx* view)
{
    float cx = eye[0]-7*view->r[2].x, cz = eye[2]-7*view->r[2].z;
    float top = fmaxf(10,eye[1]+4);
    float gale = Storm_Gust();
    for (int i=0;i<DROPS;++i) {
        Drop* p = &drops[i];
        if (!started) resetDrop(p,cx,cz,top,true);
        // Wrap at the boundary, never pin the rain to a rotating camera.
        if (p->x-cx>HALF_BOX) p->x -= 2*HALF_BOX;
        if (p->x-cx<-HALF_BOX) p->x += 2*HALF_BOX;
        if (p->z-cz>HALF_BOX) p->z -= 2*HALF_BOX;
        if (p->z-cz<-HALF_BOX) p->z += 2*HALF_BOX;
        float alpha = smooth((intensity-0.78f*i/DROPS)*5);
        float oldY = p->y;
        p->y -= p->speed*dt;
        p->x += wind*dt;
        p->z += wind*0.31f*dt;
        float dx = p->x-eye[0], dy = p->y-eye[1], dz = p->z-eye[2];
        float depth = -(dx*view->r[2].x+dy*view->r[2].y+dz*view->r[2].z);
        float side = dx*view->r[0].x+dz*view->r[0].z;
        float up = dx*view->r[1].x+dy*view->r[1].y+dz*view->r[1].z;
        bool seen = depth>0.45f && fabsf(side)<0.89f*depth+0.3f && fabsf(up)<0.54f*depth+0.5f;
        if (p->y<7) {
            float ground = Scene_MeshHeight(p->x,p->z);
            float roof = Scene_UmbrellaHeight(p->x,p->z);
            float wave = ground<0.26f && p->y<0.65f+1.8f*gale ? Water_GetHeight(p->x,p->z) : -100;
            float surface = fmaxf(roof,fmaxf(ground,wave));
            if (p->y<=surface) {
                if (seen && oldY>=surface && depth<16 && alpha>0.35f) {
                    bool sea = wave>ground && wave>roof;
                    bool puddle = !sea && ground>roof && Sand_HasPuddle(p->x,p->z);
                    hits[nextHit] = (Hit){p->x,surface,p->z,0,p->size,sea,puddle};
                    nextHit = (nextHit+1)%HITS;
                }
                resetDrop(p,cx,cz,top,false);
                continue;
            }
        }
        if (!seen) continue;
        float shutter = 0.019f+0.012f*p->size+0.009f*gale;
        float w = 0.003f+depth*(0.0016f+0.0007f*p->size);
        float fade = clamp01((depth-0.45f)*1.5f)*clamp01((19-depth)/8);
        if (alpha>0) streak(p->x,p->y,p->z,-wind*shutter,p->speed*shutter,
                            -0.31f*wind*shutter,w,fade*alpha*(0.32f+0.33f*p->size+0.22f*gale),&view->r[0]);
    }
    started = true;
}

static void splash(Hit* h,const C3D_FVec* right)
{
    if (h->age<0) return;
    h->age += dt;
    float t = h->age/(h->sea ? 0.34f : h->puddle ? 0.25f : 0.13f);
    if (t>=1) { h->age = -1; return; }
    float y = (h->sea ? Water_GetHeight(h->x,h->z) : h->y)+0.028f;
    if (h->sea || h->puddle) {
        float radius = 0.032f+t*(0.14f+0.08f*h->size);
        if (h->puddle) radius *= 0.73f;
        static const int order[] = {0,1,2,2,1,3};
        for (int j=0;j<6;++j) {
            int u = order[j]&1, v = order[j]>>1;
            verts[nverts++] = (FXVertex){
                {h->x+(2*u-1)*radius,y,h->z+(2*v-1)*radius},
                {0.72f,0.93f,1,(1-t)*(h->sea ? 0.74f : 0.53f)},{0.0625f+0.875f*u,0.0625f+0.875f*v}
            };
        }
    }
    float a = h->age/0.125f;
    if (a>=1) return;
    float height = a*(1-a)*(h->sea ? 0.42f : 0.21f);
    for (int sign=-1;sign<=1;sign+=2) {
        float d = sign*(0.01f+0.081f*a);
        streak(h->x+right->x*d,y+height,h->z+right->z*d,
               -right->x*d,-height,-right->z*d,0.018f,(1-a)*0.84f,right);
    }
}

void Rain_Render(void)
{
    if (!verts) return;
    if (intensity<=0) {
        started = false;
        return;
    }
    if (!started) for (int i=0;i<HITS;++i) hits[i].age=-1;
    const C3D_Mtx* view = Camera_GetViewMatrix();
    nverts=0;
    fall(Camera_GetPosition(),view);
    for (int i=0;i<HITS;++i) splash(&hits[i],&view->r[0]);
    if (!nverts) return;
    GSPGPU_FlushDataCache((u32*)verts,nverts*sizeof(FXVertex));
    FX_Bind(verts);
    C3D_TexBind(0,&ripple);
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env,C3D_Both,GPU_PRIMARY_COLOR,GPU_TEXTURE0,0);
    C3D_TexEnvFunc(env,C3D_Both,GPU_MODULATE);
    DayCycle_TintStage(1);
    C3D_LightEnvBind(NULL);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
    C3D_DrawArrays(GPU_TRIANGLES,0,nverts);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
}

void Rain_Destroy(void)
{
    if (audio) {
        for (int ch=0;ch<4;++ch) ndspChnWaveBufClear(ch);
        ndspExit();
        for (int ch=0;ch<2;++ch)
            if (sound[ch].data_vaddr) linearFree((void*)sound[ch].data_vaddr);
    }
    Storm_Destroy();
    if (verts) {
        linearFree(verts);
        C3D_TexDelete(&ripple);
    }
}
