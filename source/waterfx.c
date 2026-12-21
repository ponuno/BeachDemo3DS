#include <3ds.h>
#include <citro3d.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "waterfx.h"
#include "fx.h"
#include "water.h"
#include "camera.h"
#include "scene.h"
#include "daycycle.h"
#include "storm.h"

//---------------------------------------------------------------------------------
// Lightweight water foam and spray for New3DS.
//
// The simulation is CPU-side and bounded.  Rendering expands each particle into
// a small triangle fan in one dynamic VBO and one draw call.  Droplets are
// camera-facing and ballistic; foam is horizontal, irregular and follows the
// same CPU wave height function as the character.  No render target, geometry
// shader or per-particle draw call is required.
//---------------------------------------------------------------------------------

#define MAX_SPRAY       128
#define MAX_FOAM        120
#define SPRAY_VERTS     12  // four triangles
#define FOAM_VERTS      18  // six triangles
#define MAX_RINGS       3
#define RING_STEPS      32
#define SHORE_STEPS     160
#define MAX_LEAVES      28
#define MAX_FX_VERTS    (MAX_SPRAY * SPRAY_VERTS + MAX_FOAM * FOAM_VERTS + MAX_RINGS * RING_STEPS * 12 + SHORE_STEPS * 18 + MAX_LEAVES*6)
#define FX_PI           3.14159265358979323846f
#define FX_TWO_PI       (2.0f * FX_PI)
#define SHORE_Z         6.0f

typedef struct {
    float pos[3];
    float vel[3];
    float age;
    float life;
    float size;
    float seed;
    bool  active;
} SprayParticle;

typedef struct {
    float x, y, z;
    float vx, vz;
    float age;
    float life;
    float size;
    float seed;
    float alpha;
    bool  active;
} FoamParticle;

static SprayParticle g_spray[MAX_SPRAY];
static FoamParticle  g_foam[MAX_FOAM];
typedef struct {
    float x, z, age, life, strength;
} Ring;
static Ring g_rings[MAX_RINGS];
static int g_nextRing;
static C3D_Tex g_foamMask;
static bool g_hasMask;
static float g_shoreZ[SHORE_STEPS+1];
static float g_circle[RING_STEPS][2];
static FXVertex*     g_vertices = NULL;
static void*         g_vboData = NULL;
static int           g_vertCount = 0;
static bool          g_ready = false;

static DVLB_s*         g_dvlb = NULL;
static shaderProgram_s g_program;
static int uLoc_projection = -1;
static int uLoc_view = -1;

static float g_time = 0.0f;
static float g_sprayAccum = 0.0f;
static float g_foamAccum = 0.0f;
static u32   g_rng = 0x6d2b79f5u;

#include "fx_shbin.h"

static float random01(void)
{
    // xorshift32: deterministic, tiny and adequate for visual particle jitter.
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return (float)(g_rng >> 8) * (1.0f / 16777216.0f);
}

static float randomRange(float a, float b)
{
    return a + (b - a) * random01();
}

static int allocSpray(void)
{
    int oldest = 0;
    float oldestT = -1.0f;
    for (int i = 0; i < MAX_SPRAY; i++) {
        if (!g_spray[i].active) return i;
        float t = g_spray[i].age / fmaxf(g_spray[i].life, 0.001f);
        if (t > oldestT) {
            oldestT = t;
            oldest = i;
        }
    }
    return oldest;
}

static int allocFoam(void)
{
    int oldest = 0;
    float oldestT = -1.0f;
    for (int i = 0; i < MAX_FOAM; i++) {
        if (!g_foam[i].active) return i;
        float t = g_foam[i].age / fmaxf(g_foam[i].life, 0.001f);
        if (t > oldestT) {
            oldestT = t;
            oldest = i;
        }
    }
    return oldest;
}

static void spawnSpray(float x, float y, float z,
                       float vx, float vy, float vz,
                       float size, float life)
{
    SprayParticle* p = &g_spray[allocSpray()];
    p->pos[0] = x;
    p->pos[1] = y;
    p->pos[2] = z;
    p->vel[0] = vx;
    p->vel[1] = vy;
    p->vel[2] = vz;
    p->age = 0.0f;
    p->life = fmaxf(life, 0.08f);
    p->size = fmaxf(size, 0.008f);
    p->seed = random01();
    p->active = true;
}

static void spawnFoam(float x, float z, float vx, float vz,
                      float size, float life, float alpha)
{
    FoamParticle* p = &g_foam[allocFoam()];
    p->x = x;
    p->z = z;
    p->y = Water_GetHeight(x, z) + 0.035f;
    p->vx = vx;
    p->vz = vz;
    p->age = 0.0f;
    p->life = fmaxf(life, 0.15f);
    p->size = fmaxf(size, 0.025f);
    p->seed = random01() * 1000.0f;
    p->alpha = alpha;
    p->active = true;
}

static void spawnEntryBurst(const CharacterState* state)
{
    const float x = state->position[0];
    const float z = state->position[2];
    const float y = Water_GetHeight(x, z) + 0.06f;

    for (int i = 0; i < 38; i++) {
        const float angle = random01() * FX_TWO_PI;
        const float radial = randomRange(0.65f, 2.25f);
        const float cs = cosf(angle), sn = sinf(angle);
        spawnSpray(x + cs * 0.12f, y, z + sn * 0.12f,
                   state->velocity[0] * 0.22f + cs * radial,
                   randomRange(1.65f, 3.65f),
                   state->velocity[2] * 0.22f + sn * radial,
                   randomRange(0.035f, 0.077f), randomRange(0.65f, 1.0f));
    }
    for (int i = 0; i < 10; i++) {
        const float angle = random01() * FX_TWO_PI;
        const float radius = randomRange(0.05f, 0.42f);
        spawnFoam(x + cosf(angle) * radius, z + sinf(angle) * radius,
                  cosf(angle) * 0.18f, sinf(angle) * 0.18f,
                  randomRange(0.10f, 0.24f), randomRange(1.1f, 2.1f), 0.55f);
    }
}

static void updateCharacterEmission(const CharacterState* state, float deltaTime)
{
    const float vx = state->velocity[0];
    const float vz = state->velocity[2];
    const float speed = sqrtf(vx * vx + vz * vz);

    for (int i = 0; i < MAX_RINGS; ++i)
        g_rings[i].age += deltaTime;
    if (state->waterImpact) {
        spawnEntryBurst(state);
        g_rings[g_nextRing] = (Ring){ state->position[0], state->position[2],
            0, 1.55f, 1.0f };
        g_nextRing = (g_nextRing + 1) % MAX_RINGS;
    }

    if (state->inWater && speed > 0.12f) {
        const float speedT = fminf(speed / 3.5f, 1.0f);
        const float nx = -vz / speed, nz = vx / speed;
        g_sprayAccum += deltaTime * speed * 24.0f;
        int count = (int)g_sprayAccum;
        if (count > 6) count = 6;
        g_sprayAccum -= (float)count;
        for (int i = 0; i < count; i++) {
            const float side = random01() < 0.5f ? -1.0f : 1.0f;
            const float kick = side * randomRange(0.65f, 1.1f + speedT);
            float x = state->position[0] + nx * side * 0.19f;
            float z = state->position[2] + nz * side * 0.19f;
            spawnSpray(x, Water_GetHeight(x,z) + 0.05f, z,
                       vx * 0.32f + nx * kick,
                       randomRange(0.7f, 1.65f) + speedT * 1.85f,
                       vz * 0.32f + nz * kick,
                       randomRange(0.025f, 0.060f), randomRange(0.55f, 0.85f));
        }

        g_foamAccum += deltaTime * speed * 7.0f;
        count = (int)g_foamAccum;
        if (count > 5) count = 5;
        g_foamAccum -= (float)count;
        for (int i = 0; i < count; i++) {
            for (int s = -1; s <= 1; s += 2) {
                float lateral = s * randomRange(0.14f, 0.28f);
                float spread = s * randomRange(0.85f, 1.65f) * speedT;
                spawnFoam(state->position[0] + nx*lateral,
                          state->position[2] + nz*lateral,
                          nx*spread, nz*spread,
                          randomRange(0.17f, 0.32f), randomRange(0.95f, 1.85f),
                          0.38f + 0.49f * speedT);
            }
        }
    } else {
        g_sprayAccum = 0.0f;
        g_foamAccum = 0.0f;
    }

}

// A repeating cellular mask. Narrow seams between neighbouring bubbles
// retain white froth while the interiors let the water show through.
static bool initFoamMask(void)
{
    if (!C3D_TexInitMipmap(&g_foamMask, 128, 128, GPU_RGBA8)) return false;
    float seed[8][8][2];
    for (int j = 0; j < 8; ++j)
        for (int i = 0; i < 8; ++i) {
            seed[j][i][0] = random01();
            seed[j][i][1] = random01();
        }
    u32* pixels = g_foamMask.data;
    static const int spread[8] = {0,1,4,5,16,17,20,21};
    for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
        float a = 10, b = 10;
        for (int j = y/16-1; j <= y/16+1; ++j)
            for (int i = x/16-1; i <= x/16+1; ++i) {
                float* s = seed[j&7][i&7];
                float dx = i + s[0] - x/16.0f, dy = j + s[1] - y/16.0f;
                float d = dx*dx + dy*dy;
                if (d < a) { b = a; a = d; }
                else if (d < b) b = d;
            }
        float opacity = fmaxf(0.12f, 1.0f - 2.2f*(b-a)) + 0.20f*random01();
        // UV (0,0) samples the four wrapped corners for solid spray and rings.
        if ((x == 0 || x == 127) && (y == 0 || y == 127)) opacity = 1;
        int index = (y/8*16+x/8)*64 + spread[x&7] + 2*spread[y&7];
        pixels[index] = 0xffffff00u | (u32)(255*fminf(1, opacity));
    }
    C3D_TexGenerateMipmap(&g_foamMask, GPU_TEXFACE_2D);
    C3D_TexSetWrap(&g_foamMask, GPU_REPEAT, GPU_REPEAT);
    C3D_TexSetFilter(&g_foamMask, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetFilterMipmap(&g_foamMask, GPU_LINEAR);
    C3D_TexFlush(&g_foamMask);
    return true;
}

static void emitVertex(float x, float y, float z,
                       float r, float g, float b, float a)
{
    if (g_vertCount >= MAX_FX_VERTS) return;
    FXVertex* v = &g_vertices[g_vertCount++];
    v->pos[0] = x; v->pos[1] = y; v->pos[2] = z;
    v->color[0] = r; v->color[1] = g; v->color[2] = b; v->color[3] = a;
    v->uv[0] = v->uv[1] = 0;
}

static void connectEdges(const FXVertex* previous, const FXVertex* edge, int bands)
{
    for (int k = 0; k < bands; ++k) {
        g_vertices[g_vertCount++] = previous[k];
        g_vertices[g_vertCount++] = edge[k];
        g_vertices[g_vertCount++] = edge[k+1];
        g_vertices[g_vertCount++] = previous[k];
        g_vertices[g_vertCount++] = edge[k+1];
        g_vertices[g_vertCount++] = previous[k+1];
    }
}

static float shoreX(int i)
{
    return (i - SHORE_STEPS/2) * 0.5f;
}

static void initShore(void)
{
    // Locate the actual sand/water contour once, including the sandbars.
    for (int i = 0; i <= SHORE_STEPS; ++i) {
        float low = SHORE_Z - 5, high = SHORE_Z;
        for (int step = 0; step < 10; ++step) {
            float mid = (low + high)*0.5f;
            if (Scene_TerrainHeight(shoreX(i), mid) < 0) low = mid;
            else high = mid;
        }
        g_shoreZ[i] = low;
    }
}

static void emitShore(void)
{
    FXVertex previous[4];
    float gale = Storm_Gust();
    const float drift = fmodf(g_time*0.055f, 1);
    for (int i = 0; i <= SHORE_STEPS; ++i) {
        float x = shoreX(i);
        float wave = Water_GetHeight(x, g_shoreZ[i]);
        float wash = sinf(1.7f*g_time + 0.65f*x + sinf(1.27f*x));
        float fringe = sinf(2.8f*x - g_time);
        float front = g_shoreZ[i] + 2.4f*wave - 0.08f + 0.12f*wash;
        float width = 0.86f + 0.24f*wash + 0.16f*fringe + 0.58f*gale;
        float strength = fminf(1, 0.8f + 0.16f*wash + wave);
        static const float fraction[] = {-0.14f, 0.14f, 0.44f, 1.0f};
        static const float alpha[] = {0, 1, 0.66f, 0};
        FXVertex edge[4];
        for (int k = 0; k < 4; ++k) {
            float z = front - width*fraction[k];
            float y = Water_GetHeight(x,z) + 0.036f;
            edge[k] = (FXVertex){{x,y,z}, {0.92f,0.99f,1,alpha[k]*strength},
                                 {x*0.48f+drift, z*0.78f+wash*0.12f}};
        }
        if (i) connectEdges(previous, edge, 3);
        memcpy(previous, edge, sizeof(edge));
    }
}

// A narrow bright ridge with a darker inside edge remains legible at the
// shallow follow-camera angle. Each ring stays where the contact occurred.
static void emitRing(const Ring* ring)
{
    if (ring->age >= ring->life) return;
    float t = ring->age / ring->life;
    float radius = 0.23f + ring->age * (0.85f + ring->strength);
    float alpha = ring->strength * (1.0f - t*t) * fminf(1, t*12);
    float width = 0.075f + 0.075f*t;
    FXVertex previous[3];
    for (int i = 0; i <= RING_STEPS; ++i) {
        int j = i % RING_STEPS;
        float dx = g_circle[j][0], dz = g_circle[j][1];
        float bend = g_circle[(3*j) % RING_STEPS][0];
        float r = radius * (1 + 0.027f*bend);
        float x = ring->x + r*dx, z = ring->z + r*dz;
        float y = Water_GetHeight(x,z) + 0.046f;
        float a = alpha * (0.82f + 0.18f*bend);
        FXVertex edge[3] = {
            {{x-width*dx, y-0.012f, z-width*dz}, {0.01f,0.22f,0.34f,a*0.52f}},
            {{x, y, z}, {0.86f,0.99f,1,a}},
            {{x+width*dx, y-0.012f, z+width*dz}, {0.57f,0.93f,1,0}}
        };
        if (i) connectEdges(previous, edge, 2);
        memcpy(previous, edge, sizeof(edge));
    }
}

static void emitSpray(const SprayParticle* p, const float right[3], const float up[3])
{
    static const float ringX[4] = { 1.0f, 0.0f, -1.0f, 0.0f };
    static const float ringY[4] = { 0.0f, 1.0f, 0.0f, -1.0f };
    const float t = p->age / p->life;
    const float alpha = 0.98f * (1.0f - t*t);
    // Orient each streak along its projected trajectory, including the fall.
    float vx = 0, vy = 0;
    for (int c = 0; c < 3; ++c) {
        vx += right[c] * p->vel[c];
        vy += up[c] * p->vel[c];
    }
    const float speed = sqrtf(vx*vx + vy*vy);
    if (speed > 0.001f) { vx /= speed; vy /= speed; }
    else { vx = 0; vy = 1; }
    const float stretch = 1.0f + fminf(speed * 0.34f, 1.25f);
    float offset[4][3];

    for (int i = 0; i < 4; i++) {
        const float w = ringX[i] * (0.55f + 0.25f*p->seed) * p->size;
        const float h = ringY[i] * stretch * p->size;
        const float rx = w*vy + h*vx;
        const float ry = h*vy - w*vx;
        for (int c = 0; c < 3; c++)
            offset[i][c] = right[c] * rx + up[c] * ry;
    }

    for (int i = 0; i < 4; i++) {
        const int next = (i + 1) & 3;
        if (g_vertCount + 3 > MAX_FX_VERTS) return;
        emitVertex(p->pos[0], p->pos[1], p->pos[2], 0.90f, 0.97f, 1.0f, alpha);
        emitVertex(p->pos[0] + offset[i][0], p->pos[1] + offset[i][1],
                   p->pos[2] + offset[i][2], 0.72f, 0.88f, 1.0f, alpha * 0.16f);
        emitVertex(p->pos[0] + offset[next][0], p->pos[1] + offset[next][1],
                   p->pos[2] + offset[next][2], 0.72f, 0.88f, 1.0f, alpha * 0.16f);
    }
}

static void emitFoam(const FoamParticle* p)
{
    static const float ringX[6] = { 1.0f, 0.5f, -0.5f, -1.0f, -0.5f, 0.5f };
    static const float ringY[6] = { 0.0f, 0.8660254f, 0.8660254f, 0.0f, -0.8660254f, -0.8660254f };
    static const float lace[8] = { 0.68f, 1.0f, 0.78f, 1.14f, 0.72f, 0.96f, 0.82f, 1.08f };
    const float t = p->age / p->life;
    const float fade = fmaxf(0.0f, 1.0f - t);
    const float alpha = p->alpha * fade * (1.0f + t);
    const float angle = p->seed * 0.17f + g_time * 0.035f;
    const float cs = cosf(angle), sn = sinf(angle);
    float ring[6][3];

    for (int i = 0; i < 6; i++) {
        const int li = ((int)p->seed + i * 3) & 7;
        const float radius = p->size * lace[li] * (1.0f + t*0.65f);
        const float x = ringX[i] * radius;
        const float z = ringY[i] * radius;
        ring[i][0] = p->x + x * cs - z * sn;
        ring[i][1] = p->z + x * sn + z * cs;
        // Broken white edges with translucent gaps in between.
        ring[i][2] = alpha * ((li & 1) ? 0.04f : 0.68f);
    }

    for (int i = 0; i < 6; i++) {
        const int next = (i + 1) % 6;
        if (g_vertCount + 3 > MAX_FX_VERTS) return;
        emitVertex(p->x, p->y, p->z, 0.93f, 0.99f, 1.0f, alpha);
        emitVertex(ring[i][0], p->y, ring[i][1], 0.83f, 0.96f, 1, ring[i][2]);
        emitVertex(ring[next][0], p->y, ring[next][1], 0.83f, 0.96f, 1, ring[next][2]);
        for (int v = g_vertCount-3; v < g_vertCount; ++v) {
            FXVertex* vertex = &g_vertices[v];
            vertex->uv[0] = (vertex->pos[0] - p->x)*0.95f + p->seed*0.01f;
            vertex->uv[1] = (vertex->pos[2] - p->z)*0.95f + 0.2f*t;
        }
    }
}

bool WaterFX_Init(void)
{
    g_ready = false;
    g_vertCount = 0;
    g_time = 0.0f;
    g_sprayAccum = g_foamAccum = 0.0f;
    g_rng = 0x6d2b79f5u;
    memset(g_spray, 0, sizeof(g_spray));
    memset(g_foam, 0, sizeof(g_foam));
    memset(g_rings, 0, sizeof(g_rings));
    g_nextRing = 0;
    initShore();
    g_hasMask = initFoamMask();
    for (int i = 0; i < RING_STEPS; ++i) {
        g_circle[i][0] = cosf(i * FX_TWO_PI / RING_STEPS);
        g_circle[i][1] = sinf(i * FX_TWO_PI / RING_STEPS);
    }

    g_vertices = (FXVertex*)malloc(MAX_FX_VERTS * sizeof(FXVertex));
    if (!g_vertices) return false;
    g_vboData = linearAlloc(MAX_FX_VERTS * sizeof(FXVertex));
    if (!g_vboData) return false;

    g_dvlb = DVLB_ParseFile((u32*)fx_shbin, (u32)fx_shbin_size);
    if (!g_dvlb) return false;
    shaderProgramInit(&g_program);
    shaderProgramSetVsh(&g_program, &g_dvlb->DVLE[0]);
    C3D_BindProgram(&g_program);
    uLoc_projection = shaderInstanceGetUniformLocation(g_program.vertexShader, "projection");
    uLoc_view = shaderInstanceGetUniformLocation(g_program.vertexShader, "view");

    g_ready = true;
    return true;
}

typedef struct { float x,y,z,spin,age,life; } Leaf;
static Leaf leaves[MAX_LEAVES];

static void updateLeaves(float dt)
{
    static float budget;
    float gale = Storm_Gust();
    budget = fminf(1.5f,budget+dt*9*gale*gale);
    for (int i=0;i<MAX_LEAVES;++i) {
        Leaf* p = &leaves[i];
        if (p->age>=p->life) {
            if (budget<1) continue;
            budget -= 1;
            const float* root = Scene_PalmCrown((int)(random01()*PALM_COUNT));
            *p = (Leaf){root[0],root[1],root[2],random01()*FX_TWO_PI,0,randomRange(2,3.8f)};
        }
        p->age += dt;
        p->spin += dt*(4+gale*5);
        p->x += dt*(0.6f+7.4f*gale+0.6f*sinf(p->spin));
        p->z += dt*(2.2f*gale+1.6f*cosf(p->spin*0.52f));
        p->y += dt*(1.9f*sinf(p->spin*0.7f)-0.58f-p->age*0.64f);
        if (p->y<=Scene_MeshHeight(p->x,p->z)) p->age=p->life;
    }
}

static void emitLeaves(void)
{
    for (int i=0;i<MAX_LEAVES;++i) {
        const Leaf* p = &leaves[i];
        if (p->age>=p->life) continue;
        float c=cosf(p->spin), s=sinf(p->spin);
        float a=fminf(1,(p->life-p->age)*3);
        for (int side=-1;side<=1;side+=2) {
            float w=0.07f*side;
            emitVertex(p->x-0.21f*c,p->y-0.21f*s,p->z-0.07f,0.12f,0.32f,0.04f,a);
            emitVertex(p->x-s*w,p->y+c*w+0.035f,p->z+w,0.29f,0.53f,0.10f,a);
            emitVertex(p->x+0.26f*c,p->y+0.26f*s,p->z+0.07f,0.48f,0.61f,0.14f,a);
        }
    }
}

static void emitBreakers(const CharacterState* state,float dt)
{
    static float budget;
    float gale = Storm_Gust();
    if (gale<=0) return;
    // Probe a bounded number of nearby crests. The existing foam/spray pools
    // handle lifetimes and splash-down without another draw call.
    budget += dt*44*gale;
    while (budget>=1) {
        budget -= 1;
        float x = state->position[0]+randomRange(-15,15);
        float z = fminf(4,state->position[2])+randomRange(-19,0);
        float y = Water_GetHeight(x,z);
        float depth = -Scene_TerrainHeight(x,z);
        if (depth<0.08f || y<0.13f*depth+0.035f) continue;
        spawnFoam(x,z,gale,0.5f,randomRange(0.26f,0.68f),0.72f,0.72f);
        for (int j=0;j<4;++j)
            spawnSpray(x+randomRange(-0.2f,0.2f),y+0.06f,z,
                       gale*randomRange(1.4f,4.2f),randomRange(1.1f,3.8f),
                       randomRange(0.1f,1.4f),randomRange(0.035f,0.085f),0.85f);
    }
}

void WaterFX_Update(float deltaTime)
{
    if (!g_ready) return;
    g_time += deltaTime;

    const CharacterState* state = Water_GetCharacterState();
    updateLeaves(deltaTime);
    emitBreakers(state,deltaTime);
    updateCharacterEmission(state, deltaTime);

    for (int i = 0; i < MAX_SPRAY; i++) {
        SprayParticle* p = &g_spray[i];
        if (!p->active) continue;
        p->age += deltaTime;
        if (p->age >= p->life) {
            p->active = false;
            continue;
        }

        p->vel[0] += 5.2f*Storm_Gust()*deltaTime;
        p->vel[1] -= 9.81f * deltaTime;
        p->pos[0] += p->vel[0] * deltaTime;
        p->pos[1] += p->vel[1] * deltaTime;
        p->pos[2] += p->vel[2] * deltaTime;

        const float surface = Water_GetHeight(p->pos[0], p->pos[2]);
        if (p->pos[1] <= surface && p->vel[1] < 0.0f) {
            // A subset of impacts leaves a small lingering foam footprint.
            if (random01() < 0.20f) {
                spawnFoam(p->pos[0], p->pos[2], p->vel[0] * 0.08f, p->vel[2] * 0.08f,
                          randomRange(0.045f, 0.11f), randomRange(0.65f, 1.35f), 0.30f);
            }
            p->active = false;
        }
    }

    for (int i = 0; i < MAX_FOAM; i++) {
        FoamParticle* p = &g_foam[i];
        if (!p->active) continue;
        p->age += deltaTime;
        if (p->age >= p->life) {
            p->active = false;
            continue;
        }
        p->x += p->vx * deltaTime;
        p->z += p->vz * deltaTime;
        const float drag = fmaxf(0.0f, 1.0f - deltaTime * 0.65f);
        p->vx *= drag;
        p->vz *= drag;
        p->y = Water_GetHeight(p->x, p->z) + 0.035f;
        // Do not leave foam floating high above dry sand after drifting ashore.
        if (Scene_TerrainHeight(p->x, p->z) > p->y + 0.12f)
            p->active = false;
    }
}

void WaterFX_Render(void)
{
    if (!g_ready) return;

    const C3D_Mtx* view = Camera_GetViewMatrix();
    float right[3] = { view->r[0].x, view->r[0].y, view->r[0].z };
    float up[3] = { view->r[1].x, view->r[1].y, view->r[1].z };
    const float rightLen = sqrtf(right[0]*right[0] + right[1]*right[1] + right[2]*right[2]);
    const float upLen = sqrtf(up[0]*up[0] + up[1]*up[1] + up[2]*up[2]);
    if (rightLen > 0.0001f) for (int c = 0; c < 3; c++) right[c] /= rightLen;
    if (upLen > 0.0001f) for (int c = 0; c < 3; c++) up[c] /= upLen;

    g_vertCount = 0;
    emitShore();
    emitLeaves();
    for (int i = 0; i < MAX_RINGS; ++i)
        emitRing(&g_rings[i]);
    // Foam first, then droplets, so the brighter spray blends over the foam.
    for (int i = 0; i < MAX_FOAM; i++)
        if (g_foam[i].active) emitFoam(&g_foam[i]);
    for (int i = 0; i < MAX_SPRAY; i++)
        if (g_spray[i].active) emitSpray(&g_spray[i], right, up);

    if (g_vertCount == 0) return;

    memcpy(g_vboData, g_vertices, g_vertCount * sizeof(FXVertex));
    GSPGPU_FlushDataCache((u32*)g_vboData, g_vertCount * sizeof(FXVertex));

    FX_Bind(g_vboData);
    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env0, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Both, GPU_REPLACE);
    if (g_hasMask) {
        C3D_TexBind(0, &g_foamMask);
        C3D_TexEnvSrc(env0, C3D_Alpha, GPU_PRIMARY_COLOR, GPU_TEXTURE0, 0);
        C3D_TexEnvFunc(env0, C3D_Alpha, GPU_MODULATE);
    }

    DayCycle_TintStage(1);
    C3D_LightEnvBind(NULL);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_COLOR);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C3D_DrawArrays(GPU_TRIANGLES, 0, g_vertCount);

    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                   GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
}

void FX_Bind(FXVertex* vertices)
{
    C3D_BindProgram(&g_program);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_projection, Camera_GetProjMatrix());
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, Camera_GetViewMatrix());
    C3D_AttrInfo* attr = C3D_GetAttrInfo();
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 4);
    AttrInfo_AddLoader(attr, 2, GPU_FLOAT, 2);
    C3D_BufInfo* buf = C3D_GetBufInfo();
    BufInfo_Init(buf);
    BufInfo_Add(buf, vertices, sizeof(FXVertex), 3, 0x210);
    for (int s = 0; s < 6; s++)
        C3D_TexEnvInit(C3D_GetTexEnv(s));
}

void FX_BindScreen(FXVertex* vertices)
{
    FX_Bind(vertices);
    C3D_Mtx identity;
    Mtx_Identity(&identity);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_projection, &identity);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, &identity);
}

void WaterFX_Destroy(void)
{
    if (g_hasMask) { C3D_TexDelete(&g_foamMask); g_hasMask = false; }
    g_ready = false;
    if (g_vertices) { free(g_vertices); g_vertices = NULL; }
    if (g_vboData) { linearFree(g_vboData); g_vboData = NULL; }
    if (g_program.vertexShader || g_program.geometryShader) shaderProgramFree(&g_program);
    if (g_dvlb) { DVLB_Free(g_dvlb); g_dvlb = NULL; }
}
