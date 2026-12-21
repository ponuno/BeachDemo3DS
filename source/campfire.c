#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <string.h>
#include "campfire.h"
#include "camera.h"
#include "character.h"
#include "daycycle.h"
#include "fx.h"
#include "rain.h"
#include "shadow.h"
#include "storm.h"

#define RADIUS 5.6f
#define SIZE 128
#define FLAMES 7
#define SIDES 5
#define SPARKS 12

static C3D_Tex falloff, groundLight;
static u8 staticLight[SIZE*SIZE];
static FXVertex *lit, *fire;
static int groundCount, litCount, fireCount;
static float base, power, flameTime;
static C3D_LightEnv fireEnv;
static C3D_Light point;
static C3D_LightLutDA attenuation;
static bool pointEnabled=true;

void Campfire_TogglePointLight(void) { pointEnabled=!pointEnabled; }
bool Campfire_PointLightEnabled(void) { return pointEnabled; }

static float fireFalloff(float distance,float radius,float unused)
{
    (void)unused;
    float d=distance*distance/(radius*radius);
    return (1-d)*(1-d)/(1+5*d);
}

static int pixel(int x,int y)
{
    static const int bits[]={0,1,4,5,16,17,20,21};
    int tile=(y/8*(SIZE/8)+x/8)*64;
    return tile+bits[x&7]+2*bits[y&7];
}

// Project triangles away from a low point light onto the local sand plane.
// Only the additive firelight is occluded; moonlight remains in the shadow.
static void project(u8* mask,const SceneVertex* mesh,int count,float dx,float dz,float height)
{
    const float scale=SIZE/(2*RADIUS);
    for (int i=0;i<count;i+=3) {
        float x[3], y[3];
        int outside=15;
        bool below=false;
        for (int j=0;j<3;++j) {
            const float* p=mesh[i+j].pos;
            float h=fmaxf(0,p[1]-base);
            below |= h<height;
            // Bound the projection near the light's horizontal plane.
            float s=height/fmaxf(.035f,height-h);
            x[j]=SIZE*.5f+scale*(dx+(p[0]-FIRE_X-dx)*s);
            y[j]=SIZE*.5f-scale*(dz+(p[2]-FIRE_Z-dz)*s);
            outside &= (x[j]<0) | ((x[j]>=SIZE)<<1) | ((y[j]<0)<<2) | ((y[j]>=SIZE)<<3);
        }
        if (outside || !below) continue;
        int first=fmaxf(0,fminf(y[0],fminf(y[1],y[2])));
        int last=fminf(SIZE-1,fmaxf(y[0],fmaxf(y[1],y[2])));
        for (int row=first;row<=last;++row) {
            float scan=row+.5f, left=SIZE, right=0;
            for (int a=0,b=2;a<3;b=a++) {
                if ((y[a]>scan)==(y[b]>scan)) continue;
                float t=(scan-y[a])/(y[b]-y[a]);
                float u=x[a]+t*(x[b]-x[a]);
                left=fminf(left,u);
                right=fmaxf(right,u);
            }
            int end=fminf(SIZE,right+.5f);
            for (int col=fmaxf(0,left+.5f);col<end;++col) {
                int k=pixel(col,row);
                mask[k]=((u8*)falloff.data)[k]/10;
            }
        }
    }
}

void Campfire_ProjectLegs(const SceneVertex* legs,int count)
{
    if (!fire || !Shadow_IsEnabled()) return;
    const float* p=Character_GetPosition();
    float x=p[0]-FIRE_X, z=p[2]-FIRE_Z;
    static bool hadShadow;
    bool nearFire=x*x+z*z<(RADIUS+1)*(RADIUS+1);
    if (!nearFire && !hadShadow) return;
    memcpy(groundLight.data,staticLight,sizeof(staticLight));
    if (nearFire) {
        float t=flameTime;
        project(groundLight.data,legs,count,.045f*sinf(t*8)+.18f*Storm_Gust(),
                .025f*cosf(t*6),.48f+.035f*sinf(t*13));
    }
    hadShadow=nearFire;
    C3D_TexFlush(&groundLight);
}

// Keep only triangles inside or crossing the light's bounding square.
// Copy positions verbatim for a depth-equal pass, including wet sand.
static int receivers(FXVertex* dst, const SceneVertex* mesh, const u16* idx, int count)
{
    int n=0;
    for (int i=0;i<count;i+=3) {
        int outside=15;
        for (int k=i;k<i+3;++k) {
            const float* p=mesh[idx ? idx[k] : k].pos;
            float x=p[0]-FIRE_X, z=p[2]-FIRE_Z;
            outside &= (x<-RADIUS) | ((x>RADIUS)<<1) | ((z<-RADIUS)<<2) | ((z>RADIUS)<<3);
        }
        if (outside) continue;
        if (dst) for (int k=i;k<i+3;++k) {
            const SceneVertex* v=&mesh[idx ? idx[k] : k];
            const float* p=v->pos;
            float y=p[1]-base-.42f;
            float light=1/(1+y*y);
            *dst++=(FXVertex){{p[0],p[1],p[2]},
                {light*v->color[0],light*v->color[1],light*v->color[2],1},
                {.5f+(p[0]-FIRE_X)/(2*RADIUS),.5f+(p[2]-FIRE_Z)/(2*RADIUS)}};
        }
        n+=3;
    }
    return n;
}

void Campfire_Init(const SceneVertex* terrain,const u16* indices,int count,
                   const SceneVertex* props,int propCount)
{
    base=Scene_MeshHeight(FIRE_X,FIRE_Z);
    if (!C3D_TexInit(&falloff,SIZE,SIZE,GPU_L8)) return;
    if (!C3D_TexInit(&groundLight,SIZE,SIZE,GPU_L8)) {
        Campfire_Destroy();
        return;
    }
    u8* pixels=falloff.data;
    for (int j=0;j<SIZE;++j) for (int i=0;i<SIZE;++i) {
        float u=(2*i+1-SIZE)/(float)SIZE, v=(2*j+1-SIZE)/(float)SIZE;
        float d=u*u+v*v, f=fmaxf(0,1-d);
        pixels[pixel(i,j)]=(u8)(255*f*f/(1+5*d));
    }
    C3D_TexSetFilter(&falloff,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&falloff,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    C3D_TexFlush(&falloff);
    C3D_TexSetFilter(&groundLight,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&groundLight,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    memcpy(staticLight,pixels,sizeof(staticLight));
    // Average several points across the flame once, so the stone ring
    // casts softer shadows than a single pin-point emitter would.
    u8* sample=groundLight.data;
    for (int i=0;i<6;++i) {
        float a=i*(float)M_PI/3;
        memcpy(sample,pixels,sizeof(staticLight));
        project(sample,props,propCount,.13f*cosf(a),.13f*sinf(a),.48f+.08f*cosf(3*a));
        for (int k=0;k<SIZE*SIZE;++k)
            staticLight[k]=(staticLight[k]*i+sample[k]+i/2)/(i+1);
    }
    memcpy(groundLight.data,staticLight,sizeof(staticLight));
    C3D_TexFlush(&groundLight);
    groundCount=receivers(NULL,terrain,indices,count);
    litCount=groundCount+receivers(NULL,props,NULL,propCount);
    lit=linearAlloc(litCount*sizeof(*lit));
    fire=linearAlloc((FLAMES*SIDES*9+SPARKS*3)*sizeof(*fire));
    if (!lit || !fire) {
        Campfire_Destroy();
        return;
    }
    receivers(lit,terrain,indices,count);
    receivers(lit+groundCount,props,NULL,propCount);
    GSPGPU_FlushDataCache(lit,litCount*sizeof(*lit));

    // Keep the fire in its own lighting environment. The material tint
    // comes from the character's vertex colour in TEV, after sky shadows.
    static const C3D_Material material={
        .diffuse={1,1,1}, .ambient={.24f,.24f,.24f}
    };
    C3D_LightEnvInit(&fireEnv);
    C3D_LightEnvAmbient(&fireEnv,0,0,0);
    C3D_LightEnvMaterial(&fireEnv,&material);
    C3D_LightInit(&point,&fireEnv);
    LightLutDA_Create(&attenuation,fireFalloff,0,RADIUS,RADIUS,0);
    C3D_LightDistAttn(&point,&attenuation);
}

static FXVertex ember(float x,float y,float z,float green,float blue)
{
    return (FXVertex){{FIRE_X+x,base+y,FIRE_Z+z},{1,green,blue,1},{0,0}};
}

void Campfire_Update(float dt)
{
    if (!fire) return;
    flameTime=fmodf(flameTime+dt,100);
    float time=flameTime;
    float gust=Storm_Gust(), rain=Rain_Intensity();
    float flicker=.88f+.07f*sinf(13*time)+.05f*sinf(23*time);
    power=flicker*(1-.45f*rain)*(1-.72f*DayCycle_Get()->tint[0]);
    fireCount=0;
    for (int i=0;i<FLAMES;++i) {
        float a=i*2.4f, wave=sinf(10*time+3*a);
        float x=.22f*cosf(a), z=.22f*sinf(a);
        if (!i) x=z=0;
        float h=(i ? .53f : .89f)*(flicker+.19f*wave)*(1-.42f*rain);
        float bend=.07f*sinf(8*time+a)+.43f*gust;
        FXVertex tip=ember(x+bend,.15f+h,z+.08f*wave,.19f,.025f);
        FXVertex low[SIDES], mid[SIDES];
        for (int j=0;j<SIDES;++j) {
            float b=j*2*M_PI/SIDES+a, dx=.165f*cosf(b), dz=.165f*sinf(b);
            low[j]=ember(x+dx,.09f,z+dz,.42f,.035f);
            mid[j]=ember(x+.24f*bend+.76f*dx,.15f+.31f*h,z+.76f*dz,.96f,.37f);
        }
        for (int j=0;j<SIDES;++j) {
            int k=(j+1)%SIDES;
            fire[fireCount++]=low[j]; fire[fireCount++]=low[k]; fire[fireCount++]=mid[k];
            fire[fireCount++]=low[j]; fire[fireCount++]=mid[k]; fire[fireCount++]=mid[j];
            fire[fireCount++]=mid[j]; fire[fireCount++]=mid[k]; fire[fireCount++]=tip;
        }
    }
    for (int i=0;i<SPARKS;++i) {
        float t=fmodf(time*(.7f+.04f*i)+.618f*i,1);
        float x=.25f*cosf(i*4+t*3)+gust*t, z=.24f*sinf(i*7+t*2);
        float y=.43f+t*(1.12f-.55f*rain), w=.031f*(1-t);
        fire[fireCount++]=ember(x-w,y,z,.78f,.15f);
        fire[fireCount++]=ember(x+w,y,z+w,.78f,.15f);
        fire[fireCount++]=ember(x,y+3*w,z-w,.31f,.04f);
    }
    GSPGPU_FlushDataCache(fire,fireCount*sizeof(*fire));
}

static u32 warmth(float strength)
{
    return 0xff000000u | ((u32)(38*strength)<<16) | ((u32)(124*strength)<<8)
                       | (u32)(255*strength);
}

void Campfire_LightCharacter(const float* pos,bool hasNormals)
{
    if (!fire) return;
    float x=pos[0]-FIRE_X, z=pos[2]-FIRE_Z, y=pos[1]-base-.42f;
    float distSq=x*x+y*y+z*z;
    if (distSq>(RADIUS+1)*(RADIUS+1)) return;
    C3D_TexEnv* e=C3D_GetTexEnv(4);
    if (pointEnabled && hasNormals) {
        C3D_FVec world=FVec4_New(FIRE_X+.045f*sinf(8*flameTime)+.18f*Storm_Gust(),
                                 base+.48f+.035f*sinf(13*flameTime),
                                 FIRE_Z+.025f*cosf(6*flameTime),1);
        C3D_FVec view=Mtx_MultiplyFVec4(Camera_GetViewMatrix(),world);
        C3D_LightPosition(&point,&view);
        C3D_LightDiffuse(&point,power,.49f*power,.15f*power);
        C3D_LightAmbient(&point,power,.49f*power,.15f*power);
        // Binding alone does not dirty the shared lighting registers.
        // Restore positional attenuation and disable the ocean bump map.
        C3D_LightEnvBumpMode(&fireEnv,GPU_BUMP_NOT_USED);
        C3D_LightEnvBind(&fireEnv);
        C3D_TexEnvSrc(e,C3D_RGB,GPU_PRIMARY_COLOR,GPU_FRAGMENT_PRIMARY_COLOR,GPU_PREVIOUS);
    } else {
        if (distSq>=RADIUS*RADIUS) return;
        C3D_TexEnvColor(e,warmth(power*fireFalloff(sqrtf(distSq),RADIUS,0)));
        C3D_TexEnvSrc(e,C3D_RGB,GPU_PRIMARY_COLOR,GPU_CONSTANT,GPU_PREVIOUS);
    }
    C3D_TexEnvFunc(e,C3D_RGB,GPU_MULTIPLY_ADD);
}

void Campfire_Draw(bool reflection)
{
    if (!fire) return;
    Rain_Fog(false);
    FX_Bind(lit);
    C3D_TexBind(0,&falloff);
    C3D_TexEnv* e=C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e,C3D_RGB,GPU_PRIMARY_COLOR,GPU_TEXTURE0,0);
    C3D_TexEnvFunc(e,C3D_RGB,GPU_MODULATE);
    e=C3D_GetTexEnv(1);
    C3D_TexEnvColor(e,warmth(power));
    C3D_TexEnvSrc(e,C3D_RGB,GPU_PREVIOUS,GPU_CONSTANT,0);
    C3D_TexEnvFunc(e,C3D_RGB,GPU_MODULATE);
    C3D_DepthTest(true,GPU_EQUAL,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ONE,GPU_ZERO,GPU_ONE);
    if (!reflection) {
        if (Shadow_IsEnabled()) C3D_TexBind(0,&groundLight);
        C3D_DrawArrays(GPU_TRIANGLES,0,groundCount);
        C3D_TexBind(0,&falloff);
    }
    C3D_DrawArrays(GPU_TRIANGLES,groundCount,litCount-groundCount);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
    FX_Bind(fire);
    C3D_TexEnvSrc(C3D_GetTexEnv(0),C3D_Both,GPU_PRIMARY_COLOR,0,0);
    C3D_DrawArrays(GPU_TRIANGLES,0,fireCount);
    FX_Glow(FIRE_X+.12f*Storm_Gust(),base+.48f,FIRE_Z,.98f,
            .68f*power,.29f*power,.055f*power);
    Rain_Fog(true);
}

void Campfire_Destroy(void)
{
    if (lit) linearFree(lit);
    if (fire) linearFree(fire);
    lit=fire=NULL;
    if (groundLight.data) {
        C3D_TexDelete(&groundLight);
        groundLight.data=NULL;
    }
    if (falloff.data) {
        C3D_TexDelete(&falloff);
        falloff.data=NULL;
    }
}
