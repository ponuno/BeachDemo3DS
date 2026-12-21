#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "clouds.h"
#include "camera.h"
#include "daycycle.h"
#include "fx.h"
#include "shadow.h"
#include "rain.h"
#include "storm.h"

#define SPAN 176.0f
#define BASE 26.0f
#define MAP 128
#define GROUPS 13
#define LOBES 10
#define LIMIT 384

typedef struct {
    float x,y,z,r,aspect,alpha,tone;
    int tile;
} Puff;
typedef struct {
    Puff lobes[LOBES];
    int size;
    float x,z,age,life,drift,stretch;
} Cloud;
typedef struct { Puff p; float depth, fade; } Visible;
static Cloud groups[GROUPS];
static Puff field[GROUPS*LOBES];
static int fieldCount;
static float shadowTimer;
static u32 state;
static Visible visible[LIMIT];
static u8 opacity[MAP*MAP];
static C3D_Tex mask, transmission, density;
static C3D_RenderTarget* target;
static C3D_GasLut lut;
static FXVertex* vertices;
static int count, strength = -1;
static float windX,windZ;
static bool enabled, gas;

bool Clouds_Enabled(void) { return enabled; }
bool Clouds_UsingGas(void) { return gas; }

static float clamp01(float a) { return fminf(1,fmaxf(0,a)); }

static float randomUnit(void)
{
    state = state*1664525u+1013904223u;
    return (state>>8)*(1.0f/16777216);
}

static int tiled(int x,int y,int size)
{
    static const int bits[] = {0,1,4,5,16,17,20,21};
    return (y/8*(size/8)+x/8)*64 + bits[x&7]+2*bits[y&7];
}

static void spawnGroup(int index)
{
    Cloud* g = &groups[index];
    // Keep some open sky even across the seams of the repeating field.
    for (int attempt=0;attempt<16;++attempt) {
        g->x = SPAN*randomUnit();
        g->z = SPAN*randomUnit();
        bool clear = true;
        for (int i=0;i<GROUPS;++i) {
            if (i==index || !groups[i].size) continue;
            float dx = remainderf(g->x-groups[i].x,SPAN);
            float dz = remainderf(g->z-groups[i].z,SPAN);
            if (dx*dx+dz*dz<29*29) { clear=false; break; }
        }
        if (clear) break;
    }

    // Mix towering cumulus, elongated banks and small detached wisps.
    int kind = index%3;
    float angle = randomUnit()*3.141593f;
    float ax = cosf(angle), az = sinf(angle);
    float scale = 0.78f+0.52f*randomUnit();
    float base = (kind==2 ? 17 : 21)+randomUnit()*10;
    float length = (kind==0 ? 14 : kind==1 ? 25 : 11)*scale;
    float tone = randomUnit()*0.22f-0.11f;
    g->size = (kind==2 ? 4 : 7)+(int)(4*randomUnit());
    g->age = 0;
    g->life = 48+54*randomUnit();
    g->drift = (randomUnit()-0.5f)*0.46f;
    g->stretch = 0.8f+0.56f*randomUnit();
    for (int i=0;i<g->size;++i) {
        Puff* p = &g->lobes[i];
        float u = 2*(i+randomUnit())/g->size-1;
        float cross = (randomUnit()-0.5f)*13*scale;
        float core = 1-u*u;
        p->x = ax*u*length-az*cross;
        p->z = az*u*length+ax*cross;
        p->r = (5+5*core+4*randomUnit())*scale*(kind==2 ? 0.66f : 1);
        p->aspect = (kind==0 ? 0.78f : kind==1 ? 0.35f : 0.24f)+0.29f*randomUnit();
        float lift = kind==0 ? 12*core*randomUnit() : 3*randomUnit();
        p->y = base+lift+0.45f*p->r*p->aspect;
        p->alpha = (kind==2 ? 0.33f : 0.59f)+0.23f*randomUnit();
        p->tone = tone+0.021f*lift+0.12f*(randomUnit()-0.5f);
        p->tile = (int)(4*randomUnit());
    }
}

static void newSky(void)
{
    memset(groups,0,sizeof(groups));
    for (int i=0;i<GROUPS;++i) {
        spawnGroup(i);
        groups[i].age = groups[i].life*(0.1f+0.88f*randomUnit());
    }
    shadowTimer = 0;
}

static void evolve(float dt,float cover)
{
    fieldCount=0;
    for (int i=0;i<GROUPS;++i) {
        Cloud* g = &groups[i];
        g->age += dt;
        if (g->age>=g->life) spawnGroup(i);
        // Birth and dissipation are continuous; never randomize visible lobes.
        float fade = clamp01(fminf(g->age,g->life-g->age)/7);
        float growth = sinf(g->age*0.095f+i);
        float shear = g->age*g->drift;
        for (int j=0;j<g->size;++j) {
            Puff p = g->lobes[j];
            p.x += g->x+shear+growth*(p.y-BASE)*0.21f;
            p.z += g->z+0.31f*shear;
            p.r *= (0.78f+0.22f*fade+0.1f*growth)*(1+0.42f*cover*g->stretch);
            p.alpha *= fade;
            field[fieldCount++] = p;
        }
    }
}

static void buildOpacity(void)
{
    memset(opacity,0,sizeof(opacity));
    for (int i=0;i<fieldCount;++i) {
        const Puff* p = &field[i];
        // Integrate a soft column of extinction per lobe, wrapping all edges.
        float x = p->x*MAP/SPAN, z = p->z*MAP/SPAN, r = p->r*MAP/SPAN;
        float invR2 = 1/(r*r);
        int left = floorf(x-r);
        for (int j=floorf(z-r);j<=z+r;++j) {
            float dz = j+0.5f-z;
            for (int k=left;k<=x+r;++k) {
                float dx = k+0.5f-x;
                float a = 1-(dx*dx+dz*dz)*invR2;
                if (a<=0) continue;
                int idx = tiled(k&(MAP-1),j&(MAP-1),MAP);
                opacity[idx] += (u8)((255-opacity[idx])*a*a*p->alpha);
            }
        }
    }

}

// Four independent noise masks, baked once. Two mip levels and a transparent
// gutter keep the neighbouring silhouettes out of minified samples.
static void buildMasks(void)
{
    u32* data = mask.data;
    static float noise[64][64];
    for (int tile=0;tile<4;++tile) {
        memset(noise,0,sizeof(noise));
        float weight = 0.41f;
        for (int step=16;step>=2;step/=2) {
            float grid[33][33];
            for (int j=0;j<=64/step;++j) for (int i=0;i<=64/step;++i)
                grid[j][i] = 2*randomUnit()-1;
            for (int j=0;j<64;++j) for (int i=0;i<64;++i) {
                int x=i/step, y=j/step;
                float u=(float)(i%step)/step, v=(float)(j%step)/step;
                u *= u*(3-2*u);
                v *= v*(3-2*v);
                float a = grid[y][x]*(1-u)+grid[y][x+1]*u;
                float b = grid[y+1][x]*(1-u)+grid[y+1][x+1]*u;
                noise[j][i] += weight*(a+(b-a)*v);
            }
            weight *= 0.56f;
        }
        for (int j=0;j<64;++j) for (int i=0;i<64;++i) {
            float u=(i-31.5f)/29, v=(j-31.5f)/29;
            float edge = 1-u*u-v*v, n = noise[j][i];
            float a = clamp01(1.78f*(edge+n)-0.25f)*clamp01(edge*5);
            u32 value = (u32)(255*a*a*(3-2*a));
            u32 shade = (u32)(255*clamp01(0.94f+0.26f*n));
            int x = i+(tile&1)*64, y = j+(tile>>1)*64;
            data[tiled(x,y,128)] = shade*0x01010100u|value;
        }
    }
    C3D_TexGenerateMipmap(&mask,GPU_TEXFACE_2D);
    C3D_TexSetFilterMipmap(&mask,GPU_LINEAR);
    C3D_TexSetFilter(&mask,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&mask,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    C3D_TexFlush(&mask);
}

void Clouds_Init(void)
{
    C3D_TexInitParams params = {128,128,2,GPU_RGBA8,GPU_TEX_2D,false};
    if (!C3D_TexInitWithParams(&mask,NULL,params)) return;
    if (!C3D_TexInit(&transmission,MAP,MAP,GPU_L8)) {
        C3D_TexDelete(&mask);
        return;
    }
    vertices = linearAlloc((LIMIT+1)*6*sizeof(FXVertex));
    if (!vertices) {
        C3D_TexDelete(&mask);
        C3D_TexDelete(&transmission);
        return;
    }
    state = (u32)osGetTime()^(u32)svcGetSystemTick();
    buildMasks();
    newSky();
    C3D_TexSetFilter(&transmission,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&transmission,GPU_REPEAT,GPU_REPEAT);
    enabled = true;
    strength = -1;
}

static bool initGas(void)
{
    if (target) return true;
    target = C3D_RenderTargetCreate(128,256,GPU_RB_RGBA8,-1);
    if (!target) return false;
    density.data = target->frameBuf.colorBuf;
    density.width = 128;
    density.height = 256;
    density.fmt = GPU_RGBA8;
    density.size = 128*256*4;
    C3D_TexSetWrap(&density,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    // The accumulation buffer contains packed half floats, not RGBA colors.
    C3D_TexSetFilter(&density,GPU_NEAREST,GPU_NEAREST);
    return true;
}

static int backToFront(const void* a,const void* b)
{
    float d = ((const Visible*)b)->depth-((const Visible*)a)->depth;
    return (d>0)-(d<0);
}

static void gather(const float* eye,const C3D_Mtx* view)
{
    for (int i=0;i<fieldCount;++i) {
        Puff p = field[i];
        float x = remainderf(p.x+windX-eye[0],SPAN);
        float z = remainderf(p.z+windZ-eye[2],SPAN);
        float dy = p.y-eye[1];
        // remainderf centers the nearest copy. The next ring starts at
        // 1.5*SPAN = 264, beyond the 254-unit visibility radius.
        for (int j=-1;j<=1;++j) for (int k=-1;k<=1;++k) {
            float dx = x+j*SPAN, dz = z+k*SPAN;
            float dist2 = dx*dx+dz*dz;
            if (dist2>=254*254) continue;
            float depth = -(dx*view->r[2].x+dy*view->r[2].y+dz*view->r[2].z);
            float right = dx*view->r[0].x+dz*view->r[0].z;
            float up = dx*view->r[1].x+dy*view->r[1].y+dz*view->r[1].z;
            if (depth<=0 || fabsf(right)>0.88f*depth+1.5f*p.r ||
                fabsf(up)>0.53f*depth+p.r*p.aspect) continue;
            p.x = eye[0]+dx;
            p.z = eye[2]+dz;
            visible[count++] = (Visible){p,depth,clamp01((254-sqrtf(dist2))/72)};
            if (count==LIMIT) return;
        }
    }
}

static void emit(int index,const C3D_Mtx* view)
{
    const DayLight* light = DayCycle_Get();
    const float* l = light->direction;
    Puff p = visible[index].p;
    C3D_FVec right = view->r[0], up = view->r[1];
    float side = right.x*l[0]+right.z*l[2];
    float high = up.x*l[0]+up.y*l[1]+up.z*l[2];
    float cover = Rain_Cover();
    float haze = (0.38f+0.28f*cover)*clamp01((visible[index].depth-65)/155);
    static const int corners[] = {0,1,2,2,1,3};
    for (int j=0;j<6;++j) {
        FXVertex* out = vertices+index*6+j;
        if (j==3 || j==4) {
            *out = vertices[index*6+5-j];
            continue;
        }
        int u = corners[j]&1, v = corners[j]>>1;
        float x = 2*u-1, y = 2*v-1;
        float shade = clamp01(0.50f+p.tone+0.39f*y+0.26f*(x*side+y*high)*light->discVisibility);
        out->pos[0] = p.x+p.r*(x*right.x+y*up.x*p.aspect);
        out->pos[1] = p.y+p.r*y*up.y*p.aspect;
        out->pos[2] = p.z+p.r*(x*right.z+y*up.z*p.aspect);
        for (int c=0;c<3;++c) {
            float base = light->horizon[c]*0.55f+light->tint[c]*0.26f;
            float top = light->tint[c]*(1-0.49f*light->stars);
            float lit = base+(top-base)*shade;
            lit += cover*(light->horizon[c]*(0.38f+0.74f*shade)-lit);
            out->color[c] = lit+haze*(light->horizon[c]-lit);
        }
        out->color[3] = p.alpha*(1+0.18f*cover)*visible[index].fade;
        out->uv[0] = ((p.tile&1)*64+2+60*u)/128.0f;
        out->uv[1] = 1-((p.tile>>1)*64+2+60*v)/128.0f;
    }
}

void Clouds_Update(float dt)
{
    count = 0;
    if (!vertices) return;
    if (hidKeysDown()&KEY_B) enabled = !enabled;
    if (hidKeysDown()&KEY_DDOWN) newSky();
    if (hidKeysDown()&KEY_SELECT) gas = !gas && initGas();
    float wind = 1+1.6f*Rain_Cover()+4.5f*Storm_Gust();
    windX = fmodf(windX+dt*1.35f*wind,SPAN);
    windZ = fmodf(windZ+dt*0.42f*wind,SPAN);
    if (!enabled) return;
    evolve(dt,Rain_Cover());
    shadowTimer -= dt;
    int amount = (int)(89*DayCycle_Get()->shadowStrength+0.5f);
    if ((!Shadow_IsEnabled() && !(hidKeysDown()&KEY_Y)) || !amount) {
        strength = 0;
        shadowTimer = 0;
    } else if (shadowTimer<=0) {
        buildOpacity();
        strength = -1;
        shadowTimer = 0.25f;
    }
    if (strength && amount!=strength) {
        strength = amount;
        u8* dst = transmission.data;
        for (int i=0;i<MAP*MAP;++i)
            dst[i] = 255-((opacity[i]*strength+127)>>8);
        C3D_TexFlush(&transmission);
    }
    const C3D_Mtx* view = Camera_GetViewMatrix();
    gather(Camera_GetPosition(),view);
    if (!gas) qsort(visible,count,sizeof(Visible),backToFront);
    for (int i=0;i<count;++i) emit(i,view);
    if (count) GSPGPU_FlushDataCache((u32*)vertices,count*6*sizeof(FXVertex));
}

void Clouds_Receive(int location,int stage)
{
    if (!enabled || !Shadow_IsEnabled() || strength<=0 || location<0) return;
    const float* l = DayCycle_Get()->direction;
    float dx = l[0]/l[1], dz = l[2]/l[1];
    // Ray from the displaced world vertex to the mean cloud altitude.
    C3D_FVUnifSet(GPU_VERTEX_SHADER,location,1/SPAN,-dx/SPAN,0,(BASE*dx-windX)/SPAN);
    C3D_FVUnifSet(GPU_VERTEX_SHADER,location+1,0,dz/SPAN,-1/SPAN,(windZ-BASE*dz)/SPAN);
    C3D_TexBind(2,&transmission);
    C3D_TexEnv* env = C3D_GetTexEnv(stage);
    C3D_TexEnvSrc(env,C3D_RGB,GPU_PREVIOUS,GPU_TEXTURE2,0);
    C3D_TexEnvFunc(env,C3D_RGB,GPU_MODULATE);
}

static void bindPuffs(void)
{
    FX_Bind(vertices);
    C3D_LightEnvBind(NULL);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);
    C3D_TexBind(0,&mask);
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env,C3D_Both,GPU_PRIMARY_COLOR,GPU_TEXTURE0,0);
    C3D_TexEnvFunc(env,C3D_Both,GPU_MODULATE);
}

void Clouds_Accumulate(void)
{
    if (!gas || !count) return;
    C3D_RenderTargetClear(target,C3D_CLEAR_COLOR,0,0);
    C3D_FrameDrawOn(target);
    bindPuffs();
    C3D_FragOpMode(GPU_FRAGOPMODE_GAS_ACC);
    // citro3d only submits pending gas registers while GPU_GAS is selected.
    C3D_FogGasMode(GPU_GAS,GPU_PLAIN_DENSITY,false);
    C3D_GasBeginAcc();
    C3D_GasDeltaZ(1.0f);
    C3D_DrawArrays(GPU_TRIANGLES,0,count*6);
    C3D_FogGasMode(GPU_FOG,GPU_PLAIN_DENSITY,false);
    C3D_FragOpMode(GPU_FRAGOPMODE_GL);
    C3D_FrameSplit(GX_CMDLIST_FLUSH|GX_CMDLIST_UPDATE_GAS_ACC);
}

static void bindGas(void)
{
    FXVertex* quad = vertices+LIMIT*6;
    static const int corners[] = {0,1,2,2,1,3};
    for (int i=0;i<6;++i) {
        float u = corners[i]&1, v = corners[i]>>1;
        quad[i] = (FXVertex){{2*u-1,2*v-1,-0.5f},{1,1,1,1},{u,v}};
    }
    GSPGPU_FlushDataCache((u32*)quad,6*sizeof(FXVertex));
    FX_BindScreen(quad);
    C3D_TexBind(0,&density);
    C3D_TexEnvSrc(C3D_GetTexEnv(0),C3D_Both,GPU_TEXTURE0,0,0);
    const DayLight* light = DayCycle_Get();
    u32 ramp[9] = {0};
    for (int i=0;i<=8;++i) for (int c=0;c<3;++c) {
        float col = light->tint[c]*(1-0.49f*light->stars);
        col += Rain_Cover()*(light->horizon[c]*0.64f-col);
        col += (light->horizon[c]-col)*0.065f*i;
        ramp[i] |= (u32)(255*clamp01(col))<<(8*c);
    }
    GasLut_FromArray(&lut,ramp);
    C3D_GasLutBind(&lut);
    C3D_GasLutInput(GPU_GAS_DENSITY);
    C3D_GasAccMax(4.0f);
    C3D_GasAttn(1.0f);
    C3D_GasLightPlanar(0,1,1);
    C3D_GasLightView(0,1,1);
    C3D_GasLightDirection(light->direction[1]);
    C3D_FogGasMode(GPU_GAS,GPU_PLAIN_DENSITY,false);
}

void Clouds_Draw(void)
{
    if (!count) return;
    if (gas) bindGas();
    else bindPuffs();
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
    C3D_DrawArrays(GPU_TRIANGLES,0,gas ? 6 : count*6);
    if (gas) C3D_FogGasMode(GPU_FOG,GPU_PLAIN_DENSITY,false);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
}

void Clouds_Destroy(void)
{
    if (!vertices) return;
    if (target) C3D_RenderTargetDelete(target);
    C3D_TexDelete(&transmission);
    C3D_TexDelete(&mask);
    linearFree(vertices);
}
