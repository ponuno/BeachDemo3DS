#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include "surface_noise.h"

// Texture unit 3 evaluates a warped coordinate per fragment. The two
// materials share the noise interpolation and mapping tables, but each
// selects its own half of the 256-entry colour table.
static C3D_ProcTex sea, sand;
static C3D_ProcTexLut noise, mapping;
static C3D_ProcTexColorLut colours;
static bool enabled=true, uploaded;

static void initPattern(C3D_ProcTex* pt,int offset)
{
    C3D_ProcTexInit(pt,offset,128);
    C3D_ProcTexClamp(pt,GPU_PT_REPEAT,GPU_PT_REPEAT);
    C3D_ProcTexCombiner(pt,false,GPU_PT_V,GPU_PT_V);
    C3D_ProcTexFilter(pt,GPU_PT_LINEAR);
}

void SurfaceNoise_Init(void)
{
    float values[129];
    for (int i=0;i<=128;++i) values[i]=i/128.0f;
    ProcTexLut_FromArray(&mapping,values);
    for (int i=0;i<=128;++i) {
        float t=values[i];
        values[i]=t*t*(3-2*t);
    }
    ProcTexLut_FromArray(&noise,values);

    // Both profiles wrap with matching end points. Mid-grey is neutral
    // for the ocean's double modulation and the sand detail blend.
    u32 ramp[128];
    for (int i=0;i<128;++i) {
        float a=i*(2*(float)M_PI/127);
        float f=cosf(5*a+1.3f*sinf(2*a))+.42f*cosf(9*a);
        u32 value=(u32)(128+13*f+5*(f*f-.6f));
        ramp[i]=0xff000000u|value*0x010101u;
    }
    ProcTexColorLut_Write(&colours,ramp,0,128);
    for (int i=0;i<128;++i) {
        float a=i*(2*(float)M_PI/127);
        float f=sinf(4*a+.8f*sinf(a))-.35f*sinf(8*a);
        u32 value=(u32)(128+6*f);
        ramp[i]=0xff000000u|value*0x010101u;
    }
    ProcTexColorLut_Write(&colours,ramp,128,128);
    initPattern(&sea,0);
    initPattern(&sand,128);
    C3D_ProcTexNoiseCoefs(&sand,C3D_ProcTex_U,0,.68f,0);
    C3D_ProcTexNoiseCoefs(&sand,C3D_ProcTex_V,.23f,.93f,0);
}

void SurfaceNoise_Toggle(void) { enabled=!enabled; }
bool SurfaceNoise_Enabled(void) { return enabled; }

static void bindPattern(int coord,C3D_ProcTex* pt)
{
    // citro3d only accepts bindings inside an active frame.
    if (!uploaded) {
        C3D_ProcTexLutBind(GPU_LUT_NOISE,&noise);
        C3D_ProcTexLutBind(GPU_LUT_RGBMAP,&mapping);
        C3D_ProcTexColorLutBind(&colours);
        uploaded=true;
    }
    C3D_ProcTexBind(coord,pt);
}

bool SurfaceNoise_BindSand(void)
{
    if (enabled) bindPattern(0,&sand);
    return enabled;
}

void SurfaceNoise_BindWater(float time)
{
    C3D_TexEnv* e=C3D_GetTexEnv(5);
    C3D_TexEnvInit(e);
    if (!enabled) return;
    // Move the distortion across the scrolling bump map, not in lockstep.
    C3D_ProcTexNoiseCoefs(&sea,C3D_ProcTex_U,0,1,.23f*sinf(time*.51f));
    C3D_ProcTexNoiseCoefs(&sea,C3D_ProcTex_V,.19f,2,.08f*cosf(time*.67f));
    bindPattern(1,&sea);
    C3D_TexEnvSrc(e,C3D_RGB,GPU_PREVIOUS,GPU_TEXTURE3,0);
    C3D_TexEnvFunc(e,C3D_RGB,GPU_MODULATE);
    C3D_TexEnvScale(e,C3D_RGB,GPU_TEVSCALE_2);
}

void SurfaceNoise_End(void)
{
    if (enabled) C3D_ProcTexBind(0,NULL);
}
