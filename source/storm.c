#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include "storm.h"
#include "camera.h"
#include "fx.h"

#define STEPS 32
#define FORKS 5
#define BRANCH 9
#define RATE 16000
#define THUNDER 2
#define WIND 3

typedef struct { float x,y,z; } Point;
static Point flashCentre;
static FXVertex* bolt;
static int count;
static float strength, gust, phase, flash, direction[3];
static float wait, age = 1, delay, distance, pan;
static ndspWaveBuf sounds[2];
static u32 rng;

float Storm_Strength(void) { return strength; }
float Storm_Gust(void) { return gust; }
float Storm_Flash(void) { return flash; }
const float* Storm_Direction(void) { return direction; }

static float randomUnit(void)
{
    rng = rng*1664525u+1013904223u;
    return (rng>>8)*(1.0f/16777216);
}

static float jitter(void) { return 2*randomUnit()-1; }

// Generate the distant roll and wind bed once, without file I/O at strikes.
static void makeSound(int channel,int samples)
{
    s16* pcm = linearAlloc(samples*sizeof(s16));
    if (!pcm) return;
    float low=0, mid=0, bass=0, envelope=0;
    for (int i=0;i<samples;++i) {
        float noise = jitter();
        mid += 0.19f*(noise-mid);
        low += 0.047f*(mid-low);
        bass += 0.025f*(low-bass);
        float t = (float)i/samples;
        float fade = fminf(1,fminf(i,samples-1-i)/120.0f);
        float sample;
        if (channel==THUNDER) {
            if (i==0 || i==1700 || i==4800 || i==12000 || i==21000 || i==33500)
                envelope = 1;
            envelope *= 0.99973f;
            float crack = fmaxf(0,1-22*t);
            sample = (1-t)*(0.43f+envelope)*(3.1f*bass+1.35f*low+crack*(mid+0.27f*noise));
        } else {
            sample = 1.7f*low+0.22f*mid;
        }
        pcm[i] = (s16)(30000*fade*sample/(1+fabsf(sample)));
    }
    DSP_FlushDataCache(pcm,samples*sizeof(s16));
    ndspWaveBuf* s = &sounds[channel-THUNDER];
    s->data_vaddr = pcm;
    s->nsamples = samples;
    s->looping = channel==WIND;
    ndspChnReset(channel);
    ndspChnSetFormat(channel,NDSP_FORMAT_MONO_PCM16);
    ndspChnSetRate(channel,RATE);
    if (s->looping) {
        float mute[12]={0};
        ndspChnSetMix(channel,mute);
        ndspChnWaveBufAdd(channel,s);
        ndspChnSetPaused(channel,true);
    }
}

void Storm_Init(bool audio)
{
    rng = (u32)osGetTime()^(u32)svcGetSystemTick();
    bolt = linearAlloc((STEPS+FORKS*BRANCH)*18*sizeof(FXVertex));
    if (audio) {
        makeSound(THUNDER,3*RATE);
        makeSound(WIND,2*RATE);
    }
}

// Three nested ribbons: a soft halo, a blue sheath and a hot core.
static void segment(Point a,Point b,float rx,float rz,float width)
{
    static const float layers[][5] = {
        {9,0.28f,0.43f,1,0.12f},{3,0.48f,0.68f,1,0.38f},{1,1,1,1,1}
    };
    static const int order[] = {0,1,2,2,1,3};
    for (int i=0;i<3;++i) {
        const float* l=layers[i];
        for (int j=0;j<6;++j) {
            Point p = order[j]&2 ? b : a;
            float w = (order[j]&1 ? width : -width)*l[0];
            bolt[count++] = (FXVertex){{p.x+w*rx,p.y,p.z+w*rz},{l[1],l[2],l[3],l[4]},{0,0}};
        }
    }
}

static void strike(void)
{
    const float* eye = Camera_GetPosition();
    const C3D_Mtx* view = Camera_GetViewMatrix();
    float angle = 0.58f*jitter();
    float dx = -sinf(angle), dz = -cosf(angle);
    // Favour the visible ocean if the player is looking out to sea.
    if (view->r[0].x>0.45f) {
        float yaw = atan2f(-view->r[0].z,view->r[0].x);
        angle = fminf(1.05f,fmaxf(-1.05f,yaw+angle));
        dx = -sinf(angle);
        dz = -cosf(angle);
    }
    distance = 92+67*randomUnit();
    pan = dx*view->r[0].x+dz*view->r[0].z;
    float height = 30+9*randomUnit();
    float inv = 1/sqrtf(distance*distance+height*height);
    direction[0]=dx*distance*inv;
    direction[1]=height*inv;
    direction[2]=dz*distance*inv;
    // Compress several hundred metres of apparent distance into the sky dome.
    delay = distance*5/343.0f;
    age = 0;
    wait = 5.2f+6.6f*randomUnit();
    count = 0;
    if (!bolt) return;
    Point path[STEPS+1];
    float x=eye[0]+dx*distance, z=eye[2]+dz*distance;
    float drift = 7*jitter(), spread = 0;
    for (int i=0;i<=STEPS;++i) {
        float t = (float)i/STEPS;
        spread = 0.84f*spread+1.27f*jitter();
        float offset = drift*t+spread;
        path[i]=(Point){x-dz*offset,t*height,z+dx*offset};
        if (i) segment(path[i-1],path[i],-dz,dx,distance*0.00165f);
    }
    flashCentre=path[STEPS/2];
    for (int i=0;i<FORKS;++i) {
        Point a=path[11+i*4+(int)(3*randomUnit())];
        float slope = (i&1 ? -1 : 1)*(0.55f+randomUnit());
        for (int j=0;j<BRANCH;++j) {
            float step = slope+1.02f*jitter();
            Point b={a.x-dz*step,a.y-0.44f-0.61f*randomUnit(),a.z+dx*step};
            segment(a,b,-dz,dx,distance*0.0011f*(1-j*0.094f));
            a=b;
        }
    }
    GSPGPU_FlushDataCache((u32*)bolt,count*sizeof(FXVertex));
}

void Storm_Update(float dt,bool requested)
{
    strength = fminf(1,fmaxf(0,strength+dt*(requested ? 0.24f : -0.19f)));
    phase += dt;
    gust = strength*(0.71f+0.19f*sinf(1.87f*phase)+0.10f*sinf(4.21f*phase));
    static bool windy;
    if (sounds[1].data_vaddr && (strength>0 || windy)) {
        float mix[12]={0.54f*gust,0.67f*gust};
        ndspChnSetMix(WIND,mix);
        if (windy!=(strength>0)) ndspChnSetPaused(WIND,strength==0);
        windy = strength>0;
    }
    if (delay>0) {
        delay-=dt;
        if (delay<=0 && sounds[0].data_vaddr) {
            float gain = 88/distance;
            float mix[12]={gain*(1-0.35f*pan),gain*(1+0.35f*pan)};
            ndspChnSetMix(THUNDER,mix);
            ndspChnSetRate(THUNDER,RATE*(0.87f+randomUnit()*0.22f));
            ndspChnWaveBufAdd(THUNDER,&sounds[0]);
        }
    }
    age += dt;
    if (!requested) wait = 0;
    else {
        wait -= dt;
        if (strength>0.88f && delay<=0 && age>0.65f && wait<=0) strike();
    }
    // Short return stroke on the same path, then a soft afterglow.
    flash = fmaxf(0,1-age*7.5f);
    if (age>=0.15f) flash = fmaxf(0,0.72f-(age-0.15f)*2.65f);
}

void Storm_DrawBolt(void)
{
    if (!count || flash<=0) return;
    FX_Glow(flashCentre.x,flashCentre.y,flashCentre.z,distance*.25f,
            .26f*flash,.39f*flash,.68f*flash);
    FX_Bind(bolt);
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e,C3D_RGB,GPU_PRIMARY_COLOR,0,0);
    C3D_TexEnvColor(e,(u32)(255*sqrtf(flash))<<24);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PRIMARY_COLOR,GPU_CONSTANT,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_MODULATE);
    C3D_LightEnvBind(NULL);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE,GPU_ONE,GPU_ONE);
    C3D_DrawArrays(GPU_TRIANGLES,0,count);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
}

void Storm_Destroy(void)
{
    if (bolt) linearFree(bolt);
    for (int i=0;i<2;++i) if (sounds[i].data_vaddr) {
        linearFree((void*)sounds[i].data_vaddr);
    }
}
