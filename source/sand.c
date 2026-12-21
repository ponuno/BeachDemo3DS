#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include "sand.h"
#include "surface_noise.h"
#include "camera.h"
#include "clouds.h"
#include "daycycle.h"
#include "shadow.h"
#include "rain.h"
#include "sand_shbin.h"
#include "shore_shbin.h"

#define SIZE 128
#define PATCH_SCALE 0.085f

typedef struct { float nx, ny, nz, retention; } Surface;
static Surface* surface;
static C3D_Tex mask;
static C3D_Tex mirror;
static C3D_Mtx mirrorUV;
static DVLB_s* binary;
static shaderProgram_s program;
static int projection, view, eye, light, damp, lightUV, cloudUV;
static bool ready;
static float puddleWet, gridScale;
static int gridSide;
static DVLB_s* shoreBinary;
static shaderProgram_s shoreProgram;
static int shoreProj, shoreView, driftLoc, strengthLoc, scaleLoc;
static C3D_Tex detail;

static float clamp01(float x) { return fminf(1,fmaxf(0,x)); }

// Periodic value noise. The low frequencies define damp patches; fine
// variations break up their edges without crawling as the camera moves.
static float sample(int x,int y)
{
    u32 n = (u32)x*1597334677u + (u32)y*3812015801u + 17u;
    n = (n^(n>>16))*2246822519u;
    return (n>>8)*(1.0f/16777216);
}

static float noise(int x,int y,int step)
{
    int period = SIZE/step;
    int i=x/step, j=y/step, ii=(i+1)%period, jj=(j+1)%period;
    float u=(float)(x%step)/step, v=(float)(y%step)/step;
    u *= u*(3-2*u);
    v *= v*(3-2*v);
    float a = sample(i,j)*(1-u)+sample(ii,j)*u;
    float b = sample(i,jj)*(1-u)+sample(ii,jj)*u;
    return a+(b-a)*v;
}

static int maskIndex(int i,int j)
{
    static const int bits[] = {0,1,4,5,16,17,20,21};
    return (j/8*(SIZE/8)+i/8)*64 + bits[i&7]+2*bits[j&7];
}

static void buildMask(void)
{
    u32* data = mask.data;
    for (int j=0;j<SIZE;++j) for (int i=0;i<SIZE;++i) {
        float pool = 0.52f*noise(i,j,32)+0.27f*noise(i,j,16)
                   + 0.14f*noise(i,j,8)+0.07f*noise(i,j,4);
        float t = clamp01((pool-0.36f)*3.9f);
        float grain = sample(i,j);
        float gloss = (0.14f+0.86f*t*t*(3-2*t))*(0.86f+0.14f*grain);
        // Offset the fine octaves to avoid aligning their extrema. A narrow
        // transition creates a waterline instead of a soft patch of fog.
        float fine = noise((i+23)%SIZE,(j+51)%SIZE,4);
        float edge = 0.63f*pool+0.21f*fine+0.11f*noise(i,j,2)+0.05f*grain;
        float film = clamp01((edge-0.515f)*13);
        film = film*film*(3-2*film);
        float shine = (0.035f+0.965f*film)*(0.86f+0.14f*grain);
        int k = maskIndex(i,j);
        // R = sand grain, G = reflection coverage, B = original comparison,
        // A = new sky reflection. Leave a weak sheen around the deeper pools.
        float coverage = clamp01(0.13f+0.87f*film+0.24f*(edge-0.5f));
        data[k] = ((u32)(255*grain)<<24)|((u32)(255*coverage)<<16)
                | ((u32)(255*gloss)<<8)|(u32)(255*shine);
    }
    C3D_TexGenerateMipmap(&mask,GPU_TEXFACE_2D);
    C3D_TexSetWrap(&mask,GPU_REPEAT,GPU_REPEAT);
    C3D_TexSetFilter(&mask,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetFilterMipmap(&mask,GPU_LINEAR);
    C3D_TexFlush(&mask);
}

// Distance between the two closest jittered cell centres gives a seamless
// network of light ridges. Warp it before sampling to soften straight edges.
static float caustic(int x,int y)
{
    float u = x*(8.0f/SIZE)+0.65f*noise(x,y,16);
    float v = y*(8.0f/SIZE)+0.65f*noise(y,x,16);
    float first=10, second=10;
    for (int j=(int)v-1;j<=(int)v+1;++j)
        for (int i=(int)u-1;i<=(int)u+1;++i) {
            float dx = u-i-0.15f-0.7f*sample(i&7,j&7);
            float dy = v-j-0.15f-0.7f*sample((i&7)+8,j&7);
            float d = dx*dx+dy*dy;
            if (d<first) { second=first; first=d; }
            else if (d<second) second=d;
        }
    float edge = clamp01(1-5*(sqrtf(second)-sqrtf(first)));
    return edge*edge;
}

static void initDetail(void)
{
    shoreBinary = DVLB_ParseFile((u32*)shore_shbin,shore_shbin_size);
    if (!shoreBinary) return;
    shaderProgramInit(&shoreProgram);
    if (shaderProgramSetVsh(&shoreProgram,&shoreBinary->DVLE[0])!=0) return;
    shaderInstance_s* vs = shoreProgram.vertexShader;
    shoreProj = shaderInstanceGetUniformLocation(vs,"projection");
    shoreView = shaderInstanceGetUniformLocation(vs,"view");
    driftLoc = shaderInstanceGetUniformLocation(vs,"drift");
    strengthLoc = shaderInstanceGetUniformLocation(vs,"strength");
    scaleLoc = shaderInstanceGetUniformLocation(vs,"scale");
    if (!C3D_TexInitMipmap(&detail,SIZE,SIZE,GPU_RGBA8)) return;
    u32* data = detail.data;
    for (int y=0;y<SIZE;++y) for (int x=0;x<SIZE;++x) {
        float grain = 0.75f*sample(x,y)+0.25f*noise(x,y,4);
        data[maskIndex(x,y)] = (u32)(255*caustic(x,y))*0x01010100u | (u32)(255*grain);
    }
    C3D_TexGenerateMipmap(&detail,GPU_TEXFACE_2D);
    C3D_TexSetWrap(&detail,GPU_REPEAT,GPU_REPEAT);
    C3D_TexSetFilter(&detail,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetFilterMipmap(&detail,GPU_LINEAR);
    C3D_TexFlush(&detail);
}

void Sand_DrawDetail(float wet,u16* indices,int count)
{
    if (!detail.data) return;
    const DayLight* sun = DayCycle_Get();
    float power = sun->shadowStrength*sun->direction[1];
    float t = (svcGetSystemTick()%(100ULL*SYSCLOCK_ARM11))/(float)SYSCLOCK_ARM11;
    C3D_BindProgram(&shoreProgram);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,shoreProj,Camera_GetProjMatrix());
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,shoreView,Camera_GetViewMatrix());
    C3D_FVUnifSet(GPU_VERTEX_SHADER,driftLoc,0.03f*t,0.05f*t,-0.04f*t,0.02f*t);
    C3D_FVUnifSet(GPU_VERTEX_SHADER,scaleLoc,0.42f,0.19f,0.28f,2);
    C3D_FVUnifSet(GPU_VERTEX_SHADER,strengthLoc,0.24f*power,0.38f*power,0.42f*power,0.19f-0.13f*wet);
    for (int i=0;i<3;++i) C3D_TexBind(i,&detail);
    // Double modulation preserves the underlying shadows. Grey is neutral.
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvColor(e,0xff808080);
    bool ridges=SurfaceNoise_BindSand();
    C3D_TexEnvSrc(e,C3D_RGB,GPU_TEXTURE0,ridges ? GPU_TEXTURE3 : GPU_CONSTANT,GPU_PRIMARY_COLOR);
    C3D_TexEnvOpRgb(e,GPU_TEVOP_RGB_SRC_ALPHA,GPU_TEVOP_RGB_SRC_COLOR,GPU_TEVOP_RGB_SRC_ALPHA);
    C3D_TexEnvFunc(e,C3D_RGB,GPU_INTERPOLATE);
    for (int i=1;i<=2;++i) {
        e = C3D_GetTexEnv(i);
        C3D_TexEnvSrc(e,C3D_RGB,i==1 ? GPU_TEXTURE1 : GPU_TEXTURE2,GPU_PRIMARY_COLOR,GPU_PREVIOUS);
        C3D_TexEnvFunc(e,C3D_RGB,GPU_MULTIPLY_ADD);
    }
    Rain_Fog(false);
    C3D_DepthTest(true,GPU_EQUAL,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_DST_COLOR,GPU_SRC_COLOR,GPU_ZERO,GPU_ONE);
    C3D_DrawElements(GPU_TRIANGLES,count,C3D_UNSIGNED_SHORT,indices);
    SurfaceNoise_End();
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
    Rain_Fog(true);
}

void Sand_Init(const SceneVertex* terrain,int side)
{
    initDetail();
    binary = DVLB_ParseFile((u32*)sand_shbin,sand_shbin_size);
    if (!binary) return;
    shaderProgramInit(&program);
    if (shaderProgramSetVsh(&program,&binary->DVLE[0])!=0) return;
    projection = shaderInstanceGetUniformLocation(program.vertexShader,"projection");
    view = shaderInstanceGetUniformLocation(program.vertexShader,"view");
    eye = shaderInstanceGetUniformLocation(program.vertexShader,"eye");
    light = shaderInstanceGetUniformLocation(program.vertexShader,"light");
    damp = shaderInstanceGetUniformLocation(program.vertexShader,"damp");
    lightUV = shaderInstanceGetUniformLocation(program.vertexShader,"lightUV");
    cloudUV = shaderInstanceGetUniformLocation(program.vertexShader,"cloudUV");
    surface = linearAlloc(side*side*sizeof(Surface));
    if (!surface || !C3D_TexInitMipmap(&mask,SIZE,SIZE,GPU_RGBA8)) return;
    buildMask();

    // Sample the mesh actually drawn, not the continuous terrain function.
    float spacing = terrain[1].pos[0]-terrain[0].pos[0];
    gridScale = 1/spacing;
    gridSide = side;
    for (int z=0;z<side;++z) for (int x=0;x<side;++x) {
        int i = z*side+x;
        const SceneVertex* p = &terrain[i];
        float left = p[x ? -1 : 0].pos[1], right = p[x+1<side ? 1 : 0].pos[1];
        float back = p[z ? -side : 0].pos[1], front = p[z+1<side ? side : 0].pos[1];
        float dx = (left-right)/(2*spacing), dz = (back-front)/(2*spacing);
        float slope = dx*dx+dz*dz;
        float inv = 1/sqrtf(1+slope);
        float basin = left+right+back+front-4*p->pos[1];
        float retention = clamp01(0.90f+1.6f*basin-4.0f*slope);
        float sand = clamp01((p->color[2]-0.24f)*3.2f);
        float shore = clamp01((p->pos[1]+0.22f)*4);
        surface[i] = (Surface){dx*inv,inv,dz*inv,retention*sand*shore};
    }
    GSPGPU_FlushDataCache((u32*)surface,side*side*sizeof(Surface));
    ready = true;
}

// The terrain's existing position/color stream and neutral TEV state are
// already bound. Unit 1 is free between Shadow2D (0) and cloud cover (2).
bool Sand_Bind(float wet,bool puddles)
{
    puddleWet = ready && puddles ? wet : 0;
    if (!ready || wet<=0) return false;
    const DayLight* sun = DayCycle_Get();
    const float* cam = Camera_GetPosition();
    const float* dir = sun->direction;
    C3D_BindProgram(&program);
    AttrInfo_AddLoader(C3D_GetAttrInfo(),2,GPU_FLOAT,4);
    BufInfo_Add(C3D_GetBufInfo(),surface,sizeof(Surface),1,0x2);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,projection,Camera_GetProjMatrix());
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,view,Camera_GetViewMatrix());
    C3D_FVUnifSet(GPU_VERTEX_SHADER,eye,cam[0],cam[1],cam[2],PATCH_SCALE);
    C3D_FVUnifSet(GPU_VERTEX_SHADER,light,dir[0],dir[1],dir[2],0.87f*sun->shadowStrength);
    if (puddles)
        C3D_FVUnifSet(GPU_VERTEX_SHADER,damp,0.47f*wet,0.53f*wet,0.56f*wet,fminf(1.0f,sqrtf(wet)*1.22f));
    else
        C3D_FVUnifSet(GPU_VERTEX_SHADER,damp,0.38f*wet,0.34f*wet,0.27f*wet,sqrtf(wet));
    bool shadows = Shadow_Receive(lightUV);
    Clouds_Receive(cloudUV,3);
    C3D_TexBind(1,&mask);

    // Carry film reflectance in the unused TEV alpha path. In direct shadow
    // retain some diffuse skylight; overcast skies barely attenuate it.
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    if (shadows) {
        u32 sky = (u32)(255*(1-0.79f*sun->shadowStrength));
        C3D_TexEnvColor(e,(e->color&0xffffffu)|(sky<<24));
        C3D_TexEnvSrc(e,C3D_Alpha,GPU_TEXTURE0,GPU_CONSTANT,0);
        C3D_TexEnvOpAlpha(e,GPU_TEVOP_A_SRC_R,0,0);
        C3D_TexEnvFunc(e,C3D_Alpha,GPU_ADD);
    } else {
        C3D_TexEnvSrc(e,C3D_Alpha,GPU_CONSTANT,0,0);
    }
    e = C3D_GetTexEnv(1);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PREVIOUS,GPU_PRIMARY_COLOR,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_MODULATE);
    e = C3D_GetTexEnv(2);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PREVIOUS,GPU_TEXTURE1,0);
    if (!puddles) C3D_TexEnvOpAlpha(e,GPU_TEVOP_A_SRC_ALPHA,GPU_TEVOP_A_SRC_B,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_MODULATE);
    // Thin patches disappear first as the beach dries.
    e = C3D_GetTexEnv(3);
    C3D_TexEnvColor(e,0xffffffu|((u32)(47*(1-wet))<<24));
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PREVIOUS,GPU_CONSTANT,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_SUBTRACT);

    u32 reflection = 0xff000000u;
    for (int c=0;c<3;++c) {
        float col = sun->horizon[c]*1.18f+0.32f*sun->specular[c];
        reflection |= (u32)(255*clamp01(col))<<(8*c);
    }
    e = C3D_GetTexEnv(4);
    C3D_TexEnvColor(e,reflection);
    C3D_TexEnvSrc(e,C3D_RGB,GPU_CONSTANT,GPU_PREVIOUS,GPU_PREVIOUS);
    C3D_TexEnvOpRgb(e,GPU_TEVOP_RGB_SRC_COLOR,GPU_TEVOP_RGB_SRC_COLOR,GPU_TEVOP_RGB_SRC_ALPHA);
    C3D_TexEnvFunc(e,C3D_RGB,GPU_INTERPOLATE);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_CONSTANT,0,0);
    if (puddles) {
        u32 sparkle = 0xff000000u;
        for (int c=0;c<3;++c)
            sparkle |= (u32)(21*wet*sun->tint[c])<<(8*c);
        e = C3D_GetTexEnv(5);
        C3D_TexEnvColor(e,sparkle);
        C3D_TexEnvSrc(e,C3D_RGB,GPU_TEXTURE1,GPU_CONSTANT,GPU_PREVIOUS);
        C3D_TexEnvOpRgb(e,GPU_TEVOP_RGB_SRC_R,GPU_TEVOP_RGB_SRC_COLOR,GPU_TEVOP_RGB_SRC_COLOR);
        C3D_TexEnvFunc(e,C3D_RGB,GPU_MULTIPLY_ADD);
    }
    return true;
}

bool Sand_HasPuddle(float x,float z)
{
    if (puddleWet<0.44f) return false;
    int gx = (int)floorf(x*gridScale+gridSide*0.5f);
    int gz = (int)floorf(z*gridScale+gridSide*0.5f);
    if (gx<0 || gz<0 || gx>=gridSide || gz>=gridSide) return false;
    // PICA texture rows run opposite to V. Read the original tiled mask
    // directly, only at raindrop contacts, without a GPU readback.
    int i = (int)floorf(x*PATCH_SCALE*SIZE)&(SIZE-1);
    int j = (SIZE-1)-((int)floorf(z*PATCH_SCALE*SIZE)&(SIZE-1));
    u32 pixel = ((const u32*)mask.data)[maskIndex(i,j)];
    float coverage = ((pixel>>16)&255)/255.0f;
    return coverage*surface[gz*gridSide+gx].retention*puddleWet>0.42f;
}

// Borrow the ocean's previous-frame RTT. Store the matching camera transform
// so orbiting the camera does not slide stationary reflections over the sand.
void Sand_CaptureReflection(const C3D_RenderTarget* target)
{
    if (!ready) return;
    if (!mirror.data) {
        mirror.data = target->frameBuf.colorBuf;
        mirror.width = target->frameBuf.width;
        mirror.height = target->frameBuf.height;
        mirror.size = mirror.width*mirror.height*4;
        mirror.fmt = GPU_RGBA8;
        mirror.param = GPU_TEXTURE_MODE(GPU_TEX_PROJECTION);
        C3D_TexSetFilter(&mirror,GPU_LINEAR,GPU_LINEAR);
        C3D_TexSetWrap(&mirror,GPU_CLAMP_TO_BORDER,GPU_CLAMP_TO_BORDER);
    }
    C3D_Mtx clip;
    Mtx_Multiply(&clip,Camera_GetProjMatrix(),Camera_GetReflectViewMatrix());
    // Same homogeneous coordinates as water.v.pica, without wave distortion.
    for (int i=0;i<2;++i)
        mirrorUV.r[i] = FVec4_Scale(FVec4_Add(clip.r[i],clip.r[3]),0.5f);
    mirrorUV.r[2] = clip.r[3];
    mirrorUV.r[3] = clip.r[3];
}

void Sand_DrawReflections(float wet,u16* indices,int count)
{
    if (!mirror.data || wet<=0.20f) return;
    // Reuse the terrain shader, attributes and exact Z. Projection and
    // Shadow2D both need unit 0, so switch only after the diffuse draw.
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,lightUV,&mirrorUV);
    C3D_TexBind(0,&mirror);
    for (int i=0;i<6;++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnv* e = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(e,C3D_RGB,GPU_TEXTURE0,0,0);
    C3D_TexEnvScale(e,C3D_RGB,GPU_TEVSCALE_2);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PRIMARY_COLOR,GPU_TEXTURE1,0);
    C3D_TexEnvOpAlpha(e,GPU_TEVOP_A_SRC_ALPHA,GPU_TEVOP_A_SRC_G,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_MODULATE);
    e = C3D_GetTexEnv(1);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PREVIOUS,GPU_TEXTURE0,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_MODULATE);
    e = C3D_GetTexEnv(2);
    float reach = fminf(1.0f,fmaxf(0.0f,(wet-0.17f)/0.38f));
    C3D_TexEnvColor(e,(u32)(255*reach)<<24);
    C3D_TexEnvSrc(e,C3D_Alpha,GPU_PREVIOUS,GPU_CONSTANT,0);
    C3D_TexEnvFunc(e,C3D_Alpha,GPU_MODULATE);
    Rain_Fog(false); // The reflected models already contain distance fog.
    C3D_DepthTest(true,GPU_EQUAL,GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
    C3D_DrawElements(GPU_TRIANGLES,count,C3D_UNSIGNED_SHORT,indices);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_DepthTest(true,GPU_GREATER,GPU_WRITE_ALL);
    Rain_Fog(true);
}

void Sand_Destroy(void)
{
    if (detail.data) C3D_TexDelete(&detail);
    if (shoreProgram.vertexShader) shaderProgramFree(&shoreProgram);
    if (shoreBinary) DVLB_Free(shoreBinary);
    if (ready) C3D_TexDelete(&mask);
    if (surface) linearFree(surface);
    if (program.vertexShader) shaderProgramFree(&program);
    if (binary) DVLB_Free(binary);
}
