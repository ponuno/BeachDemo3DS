#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "scene.h"
#include "campfire.h"
#include "fx.h"
#include "camera.h"
#include "shadow.h"
#include "daycycle.h"
#include "clouds.h"
#include "rain.h"
#include "sand.h"
#include "storm.h"

//---------------------------------------------------------------------------------
// Sunny beach scene: sky dome with sun glow and clouds, dune terrain with a hill,
// underwater sandbars, palm trees, rocks and sea stacks, distant islands,
// beach props (umbrella, driftwood, starfish), grass tufts
// and animated seagulls. Wet terrain adds a normal/retention stream.
//---------------------------------------------------------------------------------

static bool puddles = true;

static int uLoc_lightUV;
static int uLoc_cloud;
static const float HORIZON_COLOR[3] = { 0.55f, 0.80f, 0.98f };

#define SHORE_Z 6.0f

//--- Sky dome -------------------------------------------------------------------

#define SKY_SEGMENTS 48
#define SKY_RINGS    24
#define SKY_RADIUS   180.0f
#define DOME_VERTS ((SKY_RINGS + 1) * (SKY_SEGMENTS + 1))
#define DISC_STEPS 24
#define STAR_COUNT 220
#define STAR_BASE (DOME_VERTS + DISC_STEPS + 1)

static float g_starBrightness[STAR_COUNT];

static SceneVertex* g_skyVerts = NULL;
static u16*         g_skyIndices = NULL;
static int          g_skyVertCount = 0;
static int          g_skyIndexCount = 0;
static void*        g_skyVbo = NULL;

//--- Beach terrain --------------------------------------------------------------

#define TERRAIN_CELLS  64
#define TERRAIN_SIZE   120.0f
#define TERRAIN_HALF   (TERRAIN_SIZE * 0.5f)

static SceneVertex* g_terrainVerts = NULL;
static u16*         g_terrainIndices = NULL;
static int          g_terrainVertCount = 0;
static int          g_terrainIndexCount = 0;
static void*        g_terrainVbo = NULL;

//--- Static props (rocks, palms, islands, umbrella, grass, ...) ------------------
// All merged into one VBO, drawn with a single DrawArrays call.

#define PROPS_MAX_VERTS 11000
static SceneVertex* g_propsVerts = NULL;
static int          g_propsVertCount = 0;
static void*        g_propsVbo = NULL;

//--- Seagulls (dynamic VBO, rebuilt every frame) ---------------------------------

#define GULL_COUNT 3
#define GULL_VERTS_PER_BIRD 24
static SceneVertex* g_gullVerts = NULL;
static void*        g_gullVbo = NULL;
static int          g_gullVertCount = GULL_COUNT * GULL_VERTS_PER_BIRD;
static float        g_gullTime = 0.0f;

//--- Shared shader --------------------------------------------------------------

static DVLB_s*         g_dvlb = NULL;
static shaderProgram_s g_program;
static int uLoc_projection = -1;
static int uLoc_view = -1;

#include "sky_shbin.h"
#include "dome_shbin.h"

static DVLB_s* domeBinary;
static shaderProgram_s domeProgram;
static int domeMvpLoc;

//--- Small helpers ---------------------------------------------------------------

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static unsigned g_rngState = 12345;
static float frand(void) // deterministic LCG, [0,1)
{
    g_rngState = g_rngState * 1103515245 + 12345;
    return (float)((g_rngState >> 16) & 0x7FFF) / 32768.0f;
}

static void setVert(SceneVertex* verts, int v, float x, float y, float z,
                    float r, float g, float b)
{
    verts[v].pos[0] = x; verts[v].pos[1] = y; verts[v].pos[2] = z;
    verts[v].color[0] = r; verts[v].color[1] = g; verts[v].color[2] = b;
}

// Emit one triangle (3 verts) with per-vertex colors.
static int emitTri(SceneVertex* verts, int v,
                   const float p0[3], const float c0[3],
                   const float p1[3], const float c1[3],
                   const float p2[3], const float c2[3])
{
    setVert(verts, v++, p0[0], p0[1], p0[2], c0[0], c0[1], c0[2]);
    setVert(verts, v++, p1[0], p1[1], p1[2], c1[0], c1[1], c1[2]);
    setVert(verts, v++, p2[0], p2[1], p2[2], c2[0], c2[1], c2[2]);
    return v;
}

// Emit a quad as two triangles: corners a,b,c,d (counter-clockwise).
static int emitQuad(SceneVertex* verts, int v,
                    const float a[3], const float b[3],
                    const float c[3], const float d[3],
                    const float col[3])
{
    setVert(verts, v++, a[0], a[1], a[2], col[0], col[1], col[2]);
    setVert(verts, v++, b[0], b[1], b[2], col[0], col[1], col[2]);
    setVert(verts, v++, c[0], c[1], c[2], col[0], col[1], col[2]);
    setVert(verts, v++, a[0], a[1], a[2], col[0], col[1], col[2]);
    setVert(verts, v++, c[0], c[1], c[2], col[0], col[1], col[2]);
    setVert(verts, v++, d[0], d[1], d[2], col[0], col[1], col[2]);
    return v;
}

//--- Terrain height function ----------------------------------------------------
// Beach: dunes growing with distance from shore + a Gaussian hill on the east.
// Underwater: slope down + sandbars (ridges that show through transparent water
// and trigger breaker foam on their crests).

static float terrainHeight(float x, float z)
{
    if (z > SHORE_Z) {
        float d = z - SHORE_Z;
        float duneAmp = fminf(d * 0.06f, 1.4f);
        float dunes = (sinf(x * 0.22f + z * 0.13f) * 0.6f +
                       sinf(x * 0.11f - z * 0.19f) * 0.4f) * duneAmp;
        float hx = x - 28.0f, hz = z - 38.0f;
        float hill = 4.0f * expf(-(hx*hx + hz*hz) / 220.0f);
        float detail = sinf(x * 0.5f) * 0.06f + cosf(z * 0.4f) * 0.04f;
        return 0.5f + dunes + hill + detail;
    } else {
        float t = (SHORE_Z - z) / 12.0f;
        if (t > 1.0f) t = 1.0f;
        float slope = 0.5f - t * 3.5f;
        // Sandbars: strongest mid-slope, fade at shoreline and deep water.
        float bars = sinf(z * 0.55f + sinf(x * 0.18f) * 1.5f)
                   * sinf(t * (float)M_PI) * 0.45f;
        float detail = sinf(x * 0.5f) * 0.1f * t;
        return slope + bars + detail;
    }
}

float Scene_TerrainHeight(float x, float z)
{
    return terrainHeight(x, z);
}

// Decals must sit on the actual terrain triangles, especially at the shore.
float Scene_MeshHeight(float x, float z)
{
    float u = (x + TERRAIN_HALF) * (TERRAIN_CELLS / TERRAIN_SIZE);
    float v = (z + TERRAIN_HALF) * (TERRAIN_CELLS / TERRAIN_SIZE);
    int row = TERRAIN_CELLS + 1;
    const SceneVertex* p = &g_terrainVerts[(int)v * row + (int)u];
    u -= (int)u;
    v -= (int)v;
    if (u + v <= 1)
        return (1-u-v)*p[0].pos[1] + u*p[1].pos[1] + v*p[row].pos[1];
    return (u+v-1)*p[row+1].pos[1] + (1-v)*p[1].pos[1] + (1-u)*p[row].pos[1];
}

//--- Sky mesh (with procedural clouds) -------------------------------------------

static void buildSky(void)
{
    g_skyVertCount = STAR_BASE + 3*STAR_COUNT;
    g_skyIndexCount = SKY_RINGS * SKY_SEGMENTS * 6 + 3*DISC_STEPS + 3*STAR_COUNT;

    g_skyVerts = (SceneVertex*)malloc(g_skyVertCount * sizeof(SceneVertex));
    g_skyIndices = (u16*)malloc(g_skyIndexCount * sizeof(u16));

    int v = 0;
    for (int ring = 0; ring <= SKY_RINGS; ring++) {
        float vt = (float)ring / (float)SKY_RINGS;
        float phi = vt * (float)M_PI;
        float y = cosf(phi) * SKY_RADIUS;
        float rad = sinf(phi) * SKY_RADIUS;

        for (int seg = 0; seg <= SKY_SEGMENTS; seg++) {
            float ut = (float)seg / (float)SKY_SEGMENTS;
            float theta = ut * 2.0f * (float)M_PI;

            float px = cosf(theta) * rad;
            float py = y;
            float pz = sinf(theta) * rad;

            g_skyVerts[v].pos[0] = px;
            g_skyVerts[v].pos[1] = py;
            g_skyVerts[v].pos[2] = pz;
            v++;
        }
    }

    int idx = 0;
    for (int ring = 0; ring < SKY_RINGS; ring++) {
        for (int seg = 0; seg < SKY_SEGMENTS; seg++) {
            int cur = ring * (SKY_SEGMENTS + 1) + seg;
            int next = cur + SKY_SEGMENTS + 1;
            g_skyIndices[idx++] = cur;
            g_skyIndices[idx++] = cur + 1;
            g_skyIndices[idx++] = next;
            g_skyIndices[idx++] = cur + 1;
            g_skyIndices[idx++] = next + 1;
            g_skyIndices[idx++] = next;
        }
    }

    // Stars and the moving disc share the dome draw. Keep the beach RNG intact.
    unsigned saved = g_rngState;
    for (int i = 0; i < STAR_COUNT; ++i) {
        float az = frand()*2*(float)M_PI;
        float y = 0.09f + 0.89f*frand(), r = sqrtf(1-y*y);
        float x = cosf(az), z = sinf(az);
        float size = 0.38f + 0.46f*frand();
        g_starBrightness[i] = 0.35f + 0.65f*frand();
        for (int j = 0; j < 3; ++j) {
            float h = (j == 0 ? 1 : -0.6f)*size;
            float w = (j == 0 ? 0 : j == 1 ? 1 : -1)*size;
            int k = STAR_BASE + 3*i+j;
            setVert(g_skyVerts, k, x*(r*SKY_RADIUS-y*h)-z*w,
                    y*SKY_RADIUS+r*h, z*(r*SKY_RADIUS-y*h)+x*w, 0,0,0);
        }
    }
    g_rngState = saved;
    for (int i = 0; i < DISC_STEPS; ++i) {
        g_skyIndices[idx++] = DOME_VERTS;
        g_skyIndices[idx++] = DOME_VERTS + 1 + i;
        g_skyIndices[idx++] = DOME_VERTS + 1 + (i+1)%DISC_STEPS;
    }
    for (int i = STAR_BASE; i < g_skyVertCount; ++i)
        g_skyIndices[idx++] = i;
    g_skyVbo = linearAlloc(g_skyVertCount * sizeof(SceneVertex));

    u16* linearIndices = (u16*)linearAlloc(g_skyIndexCount * sizeof(u16));
    memcpy(linearIndices, g_skyIndices, g_skyIndexCount * sizeof(u16));
    GSPGPU_FlushDataCache((u32*)linearIndices, g_skyIndexCount * sizeof(u16));
    free(g_skyIndices);
    g_skyIndices = linearIndices;
}

static void updateSky(void)
{
    const DayLight* light = DayCycle_Get();
    const float* d = light->direction;
    for (int i = 0; i < DOME_VERTS; ++i) {
        SceneVertex* v = &g_skyVerts[i];
        float y = fmaxf(0, v->pos[1]/SKY_RADIUS);
        float dot = (v->pos[0]*d[0] + v->pos[1]*d[1] + v->pos[2]*d[2])/SKY_RADIUS;
        float glow = clampf((dot-0.88f)/0.12f, 0, 1);
        glow *= glow * light->discVisibility * (0.7f - 0.48f*light->stars);
        float ion = clampf((dot-0.8f)*5,0,1);
        ion *= ion*Storm_Flash();
        for (int c = 0; c < 3; ++c) {
            float base = light->horizon[c] + y*(light->zenith[c]-light->horizon[c]);
            v->color[c] = base + glow*(light->disc[c]-base);
            v->color[c] += ion*(1-v->color[c]);
        }
    }
    // Tangent frame at the light direction keeps the disc circular on the dome.
    float r = sqrtf(d[0]*d[0] + d[2]*d[2]);
    float x = d[0]/r, z = d[2]/r;
    float radius = 0.042f*SKY_RADIUS*light->discVisibility;
    for (int i = 0; i <= DISC_STEPS; ++i) {
        float a = i*(2*(float)M_PI/DISC_STEPS);
        float w = i ? radius*cosf(a) : 0, h = i ? radius*sinf(a) : 0;
        setVert(g_skyVerts, DOME_VERTS+i, d[0]*SKY_RADIUS-z*w-x*d[1]*h,
                d[1]*SKY_RADIUS+r*h, d[2]*SKY_RADIUS+x*w-z*d[1]*h,
                light->disc[0], light->disc[1], light->disc[2]);
    }
    int count = STAR_BASE;
    if (light->stars > 0) {
        count = g_skyVertCount;
        for (int i = STAR_BASE; i < count; ++i) {
            SceneVertex* v = &g_skyVerts[i];
            float brightness = g_starBrightness[(i-STAR_BASE)/3]*light->stars;
            for (int c = 0; c < 3; ++c) {
                float base = light->horizon[c] + v->pos[1]/SKY_RADIUS*(light->zenith[c]-light->horizon[c]);
                v->color[c] = base + brightness*(1-base);
            }
        }
    }
    memcpy(g_skyVbo, g_skyVerts, count*sizeof(SceneVertex));
    GSPGPU_FlushDataCache((u32*)g_skyVbo, count*sizeof(SceneVertex));
}

//--- Terrain mesh -----------------------------------------------------------------

static void buildTerrain(void)
{
    int vertsPerRow = TERRAIN_CELLS + 1;
    g_terrainVertCount = vertsPerRow * vertsPerRow;
    g_terrainIndexCount = TERRAIN_CELLS * TERRAIN_CELLS * 6;

    g_terrainVerts = (SceneVertex*)malloc(g_terrainVertCount * sizeof(SceneVertex));
    g_terrainIndices = (u16*)malloc(g_terrainIndexCount * sizeof(u16));

    float cellSize = TERRAIN_SIZE / TERRAIN_CELLS;

    for (int z = 0; z <= TERRAIN_CELLS; z++) {
        for (int x = 0; x <= TERRAIN_CELLS; x++) {
            int i = z * vertsPerRow + x;
            float wx = (float)x * cellSize - TERRAIN_HALF;
            float wz = (float)z * cellSize - TERRAIN_HALF;
            float wy = terrainHeight(wx, wz);

            g_terrainVerts[i].pos[0] = wx;
            g_terrainVerts[i].pos[1] = wy;
            g_terrainVerts[i].pos[2] = wz;

            // Wet sand near/below waterline.
            float wetness = 0.0f;
            if (wy < 0.3f) {
                wetness = (0.3f - wy) / 3.0f;
                if (wetness > 1.0f) wetness = 1.0f;
            }

            float dr = 0.90f, dg = 0.82f, db = 0.62f;   // dry sand
            float wr = 0.55f, wg = 0.48f, wb = 0.35f;   // wet sand
            float variation = sinf(wx * 1.7f) * cosf(wz * 1.3f) * 0.04f;

            float r = dr + (wr - dr) * wetness + variation;
            float g = dg + (wg - dg) * wetness + variation;
            float b = db + (wb - db) * wetness + variation;

            // Grass on high dunes away from the shore.
            float grassT = 0.0f;
            if (wz > 14.0f && wy > 0.9f) {
                grassT = fminf((wy - 0.9f) * 0.7f, 1.0f) * fminf((wz - 14.0f) * 0.08f, 1.0f);
                grassT *= 0.75f + 0.25f * sinf(wx * 0.9f + wz * 0.7f);
            }
            if (grassT > 0.0f) {
                float gr = 0.32f, gg = 0.52f, gb = 0.22f;
                r += (gr - r) * grassT;
                g += (gg - g) * grassT;
                b += (gb - b) * grassT;
            }

            g_terrainVerts[i].color[0] = r;
            g_terrainVerts[i].color[1] = g;
            g_terrainVerts[i].color[2] = b;
        }
    }

    int idx = 0;
    for (int z = 0; z < TERRAIN_CELLS; z++) {
        for (int x = 0; x < TERRAIN_CELLS; x++) {
            int i0 = z * vertsPerRow + x;
            int i1 = i0 + 1;
            int i2 = i0 + vertsPerRow;
            int i3 = i2 + 1;

            g_terrainIndices[idx++] = i0;
            g_terrainIndices[idx++] = i2;
            g_terrainIndices[idx++] = i1;
            g_terrainIndices[idx++] = i1;
            g_terrainIndices[idx++] = i2;
            g_terrainIndices[idx++] = i3;
        }
    }

    u16* linearIndices = (u16*)linearAlloc(g_terrainIndexCount * sizeof(u16));
    memcpy(linearIndices, g_terrainIndices, g_terrainIndexCount * sizeof(u16));
    GSPGPU_FlushDataCache((u32*)linearIndices, g_terrainIndexCount * sizeof(u16));
    free(g_terrainIndices);
    g_terrainIndices = linearIndices;
}

//--- Rocks ------------------------------------------------------------------------

// Approximate the sky blocked around a prop, once before terrain upload.
static void bakeContact(float x,float z,float radius,float strength)
{
    for (int i=0;i<g_terrainVertCount;++i) {
        SceneVertex* v=&g_terrainVerts[i];
        float dx=v->pos[0]-x, dz=v->pos[2]-z;
        float f=1-(dx*dx+dz*dz)/(radius*radius);
        if (f>0) for (int c=0;c<3;++c) v->color[c]*=1-strength*f*f;
    }
}

static int addRock(SceneVertex* verts, int v, float cx, float cy, float cz,
                   float radius, float stretchY, int seed)
{
    // Broad buried base, uneven shoulders and an off-centre weathered cap.
    float base[7][3], shoulder[7][3], cap[7][3];
    float h=radius*stretchY, lean=.24f*radius*sinf(seed);
    float top[3]={cx+lean,cy+.72f*h,cz};
    for (int i=0;i<7;++i) {
        float a=i*2*M_PI/7+seed;
        float r=radius*(.91f+.16f*sinf(3*a+seed));
        float x=r*cosf(a), z=.83f*r*sinf(a);
        float rise=.15f*sinf(2*a+seed);
        memcpy(base[i],(float[]){cx+x,cy-.65f*h,cz+z},sizeof(base[i]));
        memcpy(shoulder[i],(float[]){cx+.91f*x,cy+(.13f+rise)*h,cz+.91f*z},sizeof(base[i]));
        memcpy(cap[i],(float[]){cx+lean+.54f*x,cy+(.57f+rise)*h,cz+.54f*z},sizeof(base[i]));
    }
    for (int i=0;i<7;++i) {
        int j=(i+1)%7;
        float s=.87f+.13f*cosf(i*2*M_PI/7+seed);
        float dark[]={.33f*s,.32f*s,.30f*s}, mid[]={.53f*s,.49f*s,.43f*s};
        float light[]={.67f*s,.61f*s,.51f*s};
        float foot[]={.58f*dark[0],.58f*dark[1],.58f*dark[2]};
        v=emitTri(verts,v,base[i],foot,base[j],foot,shoulder[j],dark);
        v=emitTri(verts,v,base[i],foot,shoulder[j],dark,shoulder[i],dark);
        v=emitQuad(verts,v,shoulder[i],shoulder[j],cap[j],cap[i],mid);
        v=emitTri(verts,v,cap[i],light,cap[j],light,top,light);
    }
    return v;
}

//--- Palm trees ---------------------------------------------------------------------

static int palmStart, palmEnd;
static float palmTime;
static float crowns[PALM_COUNT][3];

const float* Scene_PalmCrown(int index)
{
    return crowns[index];
}

static int addPalm(SceneVertex* verts, int v, float bx, float bz,
                   float height, float lean, float leanDir, int seed)
{
    float by = terrainHeight(bx, bz);
    float gale = Storm_Gust();
    float sway = gale*(0.25f+0.07f*sinf(3.2f*palmTime+seed))*height;

    const int NSEG = 7;
    const int NSIDE = 5;
    float px[8], py[8], pz[8], pr[8];
    for (int i = 0; i <= NSEG; i++) {
        float t = (float)i / (float)NSEG;
        float bend = lean * t * t;
        px[i] = bx + cosf(leanDir) * bend + sway*t*t;
        pz[i] = bz + sinf(leanDir) * bend + 0.31f*sway*t*t;
        py[i] = by + height*t-0.65f*sway*sway/height*t*t*t;
        pr[i] = 0.17f * (1.0f - t * 0.55f);
    }

    // Trunk: ring quads with alternating shades (palm ring texture).
    for (int i = 0; i < NSEG; i++) {
        static const float occlusion[]={.71f,1,1,1,1,.91f,.64f};
        float shade = ((i & 1) ? 0.82f : 1.0f)*occlusion[i];
        float col[3] = { 0.42f * shade, 0.30f * shade, 0.16f * shade };
        for (int s = 0; s < NSIDE; s++) {
            float a0 = (float)s / (float)NSIDE * 2.0f * (float)M_PI;
            float a1 = (float)(s + 1) / (float)NSIDE * 2.0f * (float)M_PI;
            float p0[3] = { px[i]   + cosf(a0) * pr[i],   py[i],   pz[i]   + sinf(a0) * pr[i] };
            float p1[3] = { px[i]   + cosf(a1) * pr[i],   py[i],   pz[i]   + sinf(a1) * pr[i] };
            float p2[3] = { px[i+1] + cosf(a1) * pr[i+1], py[i+1], pz[i+1] + sinf(a1) * pr[i+1] };
            float p3[3] = { px[i+1] + cosf(a0) * pr[i+1], py[i+1], pz[i+1] + sinf(a0) * pr[i+1] };
            v = emitQuad(verts, v, p0, p1, p2, p3, col);
        }
    }

    // Crown: fronds radiating from the top, drooping with distance.
    float tx = px[NSEG], ty = py[NSEG], tz = pz[NSEG];
    crowns[seed-1][0] = tx;
    crowns[seed-1][1] = ty;
    crowns[seed-1][2] = tz;
    const int NFROND = 10;
    const int FSEG = 4;
    for (int f = 0; f < NFROND; f++) {
        float ang = (float)f / (float)NFROND * 2.0f * (float)M_PI + (float)seed * 0.7f;
        float dx = cosf(ang), dz = sinf(ang);
        float sx = -dz, sz = dx; // side vector
        float flen = (f&1 ? 1.65f : 2.12f)+.14f*sinf(seed+f*3.7f);
        float flutter = gale*sinf(9.4f*palmTime+seed+f*2.7f);
        float shade = 0.85f + 0.15f * ((float)(f & 1));
        float colBase[3] = { 0.065f * shade, 0.25f * shade, 0.15f * shade };
        float colTip[3]  = { 0.47f * shade, 0.68f * shade, 0.23f * shade };

        float prevL[3], prevR[3], prevM[3];
        for (int k = 0; k <= FSEG; k++) {
            float t = (float)k / (float)FSEG;
            float dist = flen * t;
            float droop = t * t * (f&1 ? 1.22f : 1.92f);
            float sweep = (0.68f*gale+0.16f*flutter)*t*t;
            float cx = tx + dx*dist*(1-0.27f*gale*t)+sweep;
            float cy = ty+1.08f*t-droop+(0.29f*flutter-0.39f*gale*dx)*t*t;
            float cz = tz + dz*dist+0.31f*sweep;
            float w = (.09f+1.02f*t)*(1-t);
            float curL[3] = { cx + sx * w, cy - w * 0.45f, cz + sz * w };
            float curR[3] = { cx - sx * w, cy - w * 0.45f, cz - sz * w };
            float curM[3] = { cx,cy,cz };
            if (k > 0) {
                float t0 = (float)(k - 1) / (float)FSEG;
                float c0[3] = {
                    colBase[0] + (colTip[0] - colBase[0]) * t0,
                    colBase[1] + (colTip[1] - colBase[1]) * t0,
                    colBase[2] + (colTip[2] - colBase[2]) * t0
                };
                float c1[3] = {
                    colBase[0] + (colTip[0] - colBase[0]) * t,
                    colBase[1] + (colTip[1] - colBase[1]) * t,
                    colBase[2] + (colTip[2] - colBase[2]) * t
                };
                // Fold each leaf along a raised, lighter midrib.
                float edge[3]={.7f*c0[0],.78f*c0[1],.75f*c0[2]};
                v = emitTri(verts,v,prevL,edge,curM,c1,prevM,c0);
                v = emitTri(verts,v,prevR,edge,prevM,c0,curM,c1);
                if (k<FSEG) {
                    v = emitTri(verts,v,prevL,edge,curL,c0,curM,c1);
                    v = emitTri(verts,v,prevR,edge,curM,c1,curR,c0);
                }
            }
            memcpy(prevM,curM,sizeof(curM));
            prevL[0] = curL[0]; prevL[1] = curL[1]; prevL[2] = curL[2];
            prevR[0] = curR[0]; prevR[1] = curR[1]; prevR[2] = curR[2];
        }
    }

    // Coconuts: small octahedra under the crown.
    for (int c = 0; c < 3; c++) {
        float ang = (float)c * 2.1f + (float)seed;
        float cx = tx + cosf(ang) * 0.22f;
        float cz = tz + sinf(ang) * 0.22f;
        float cy = ty - 0.18f;
        const float r = 0.11f;
        const float col[3] = { 0.35f, 0.26f, 0.12f };
        float top[3] = { cx, cy + r, cz };
        float bot[3] = { cx, cy - r, cz };
        float e[4][3] = {
            { cx + r, cy, cz }, { cx, cy, cz + r },
            { cx - r, cy, cz }, { cx, cy, cz - r }
        };
        for (int k = 0; k < 4; k++) {
            int k2 = (k + 1) & 3;
            v = emitTri(verts, v, top, col, e[k], col, e[k2], col);
            v = emitTri(verts, v, bot, col, e[k2], col, e[k], col);
        }
    }
    return v;
}

//--- Beach umbrella ------------------------------------------------------------------

static const float umbrellaX = 3.0f, umbrellaZ = 12.5f, umbrellaR = 1.35f;
static float umbrellaTop;

float Scene_UmbrellaHeight(float x, float z)
{
    float dx = x-umbrellaX, dz = z-umbrellaZ;
    float d2 = dx*dx+dz*dz;
    if (d2>umbrellaR*umbrellaR) return -100;
    float t=sqrtf(d2)/umbrellaR;
    return umbrellaTop-(t<.6f ? .25f*t : .15f+.875f*(t-.6f));
}

static int addUmbrella(SceneVertex* verts, int v, float bx, float bz)
{
    float by = terrainHeight(bx, bz);
    const float poleH = 2.35f;
    const float poleR = 0.045f;
    const float poleCol[3] = { 0.65f, 0.48f, 0.30f };

    // Pole: 4-sided prism.
    for (int s = 0; s < 4; s++) {
        float a0 = (float)s / 4.0f * 2.0f * (float)M_PI;
        float a1 = (float)(s + 1) / 4.0f * 2.0f * (float)M_PI;
        float p0[3] = { bx + cosf(a0) * poleR, by, bz + sinf(a0) * poleR };
        float p1[3] = { bx + cosf(a1) * poleR, by, bz + sinf(a1) * poleR };
        float p2[3] = { bx + cosf(a1) * poleR, by + poleH, bz + sinf(a1) * poleR };
        float p3[3] = { bx + cosf(a0) * poleR, by + poleH, bz + sinf(a0) * poleR };
        v = emitQuad(verts, v, p0, p1, p2, p3, poleCol);
    }

    // Curved coral and canvas panels with a shaded fabric hem.
    const int NSEG = 20;
    const float rimR = umbrellaR;
    const float rimY = by + poleH - 0.5f;
    const float apexY = by + poleH;
    umbrellaTop = apexY;
    float apex[3] = { bx, apexY, bz };
    for (int s = 0; s < NSEG; s++) {
        float a0 = (float)s / (float)NSEG * 2.0f * (float)M_PI;
        float a1 = (float)(s + 1) / (float)NSEG * 2.0f * (float)M_PI;
        // Scalloped rim: mid-edge droops slightly.
        float r0[3] = { bx + cosf(a0) * rimR, rimY, bz + sinf(a0) * rimR };
        float r1[3] = { bx + cosf(a1) * rimR, rimY, bz + sinf(a1) * rimR };
        const float* col = (s & 2) ? (const float[]){ .99f,.94f,.79f }
                                   : (const float[]){ .91f,.44f,.31f };
        float m0[]={bx+.6f*rimR*cosf(a0),apexY-.15f,bz+.6f*rimR*sinf(a0)};
        float m1[]={bx+.6f*rimR*cosf(a1),apexY-.15f,bz+.6f*rimR*sinf(a1)};
        float h0[]={r0[0],rimY-(s&1 ? .13f : .06f),r0[2]};
        float h1[]={r1[0],rimY-(s&1 ? .06f : .13f),r1[2]};
        float hem[]={.76f*col[0],.72f*col[1],.68f*col[2]};
        v=emitTri(verts,v,apex,col,m0,col,m1,col);
        v=emitTri(verts,v,m0,col,r0,hem,r1,hem);
        v=emitTri(verts,v,m0,col,r1,hem,m1,col);
        v=emitQuad(verts,v,r0,h0,h1,r1,hem);
    }
    return v;
}

//--- Driftwood and starfish -----------------------------------------------------------

static int addDriftwood(SceneVertex* verts, int v, float bx, float bz, float rot)
{
    float by = terrainHeight(bx, bz) + 0.12f;
    const int NSEG = 5;
    const int NSIDE = 4;
    const float segLen = 0.55f;
    const float col[3] = { 0.52f, 0.44f, 0.34f };
    float cs = cosf(rot), sn = sinf(rot);

    float prev[4][3];
    for (int i = 0; i <= NSEG; i++) {
        float t = (float)i / (float)NSEG;
        float cx = bx + cs * (t - 0.5f) * segLen * NSEG;
        float cz = bz + sn * (t - 0.5f) * segLen * NSEG;
        float cy = by + sinf(t * 3.0f) * 0.06f;
        float r = 0.13f * (1.0f - t * 0.4f);
        float cur[4][3];
        for (int s = 0; s < NSIDE; s++) {
            float a = (float)s / (float)NSIDE * 2.0f * (float)M_PI;
            // cross-section in the plane perpendicular to the log axis
            cur[s][0] = cx + (-sn) * cosf(a) * r;
            cur[s][1] = cy + sinf(a) * r;
            cur[s][2] = cz + ( cs) * cosf(a) * r;
        }
        if (i > 0) {
            for (int s = 0; s < NSIDE; s++) {
                int s2 = (s + 1) & (NSIDE - 1);
                v = emitQuad(verts, v, prev[s], prev[s2], cur[s2], cur[s], col);
            }
        }
        memcpy(prev, cur, sizeof(cur));
    }
    return v;
}

static int addStarfish(SceneVertex* verts, int v, float bx, float bz, float rot)
{
    float by = terrainHeight(bx, bz) + 0.03f;
    const float col[3] = { 0.90f, 0.35f, 0.12f };
    const float colC[3] = { 0.95f, 0.50f, 0.20f };
    float center[3] = { bx, by + 0.02f, bz };
    float rim[10][3];
    for (int k = 0; k < 10; k++) {
        float a = rot + (float)k / 10.0f * 2.0f * (float)M_PI;
        float r = (k & 1) ? 0.09f : 0.24f;
        rim[k][0] = bx + cosf(a) * r;
        rim[k][1] = by;
        rim[k][2] = bz + sinf(a) * r;
    }
    for (int k = 0; k < 10; k++) {
        int k2 = (k + 1) % 10;
        v = emitTri(verts, v, center, colC, rim[k], col, rim[k2], col);
    }
    return v;
}

//--- Grass tufts ------------------------------------------------------------------------

static int addGrassTuft(SceneVertex* verts, int v, float bx, float bz, float size, int seed)
{
    float by = terrainHeight(bx, bz);
    const float colBase[3] = { 0.20f, 0.38f, 0.14f };
    const float colTip[3]  = { 0.38f, 0.58f, 0.22f };
    for (int b = 0; b < 3; b++) {
        float a = (float)(seed * 3 + b) * 1.7f;
        float dx = cosf(a) * size * 0.25f;
        float dz = sinf(a) * size * 0.25f;
        float tipx = bx + cosf(a) * size * 0.35f;
        float tipz = bz + sinf(a) * size * 0.35f;
        float p0[3] = { bx - dz, by, bz + dx };
        float p1[3] = { bx + dz, by, bz - dx };
        float p2[3] = { tipx, by + size, tipz };
        v = emitTri(verts, v, p0, colBase, p1, colBase, p2, colTip);
    }
    return v;
}

//--- Distant islands ----------------------------------------------------------------------

static int addDome(SceneVertex* verts, int v, float cx, float cz,
                   float radius, float height, int seed)
{
    const int RINGS = 3;
    const int SEG = 9;
    // Aerial perspective: blend toward horizon color.
    const float aer = 0.38f;
    const float cSand[3] = { 0.76f, 0.70f, 0.52f };
    const float cGreen[3] = { 0.28f, 0.48f, 0.24f };
    const float cTop[3] = { 0.20f, 0.38f, 0.20f };

    float ringR[4], ringY[4];
    const float* ringCol[4];
    ringR[0] = radius;       ringY[0] = -1.0f;          ringCol[0] = cSand;
    ringR[1] = radius * 0.72f; ringY[1] = height * 0.40f; ringCol[1] = cGreen;
    ringR[2] = radius * 0.38f; ringY[2] = height * 0.78f; ringCol[2] = cTop;
    ringR[3] = 0.0f;         ringY[3] = height;         ringCol[3] = cTop;

    float pts[4][10][3];
    float cols[4][3];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 3; c++)
            cols[r][c] = ringCol[r][c] + (HORIZON_COLOR[c] - ringCol[r][c]) * aer;
        for (int s = 0; s <= SEG; s++) {
            float a = (float)s / (float)SEG * 2.0f * (float)M_PI;
            float noise = 1.0f + 0.18f * sinf(a * 3.0f + (float)seed * 1.3f)
                              + 0.10f * sinf(a * 5.0f + (float)seed * 0.7f);
            pts[r][s][0] = cx + cosf(a) * ringR[r] * noise;
            pts[r][s][1] = ringY[r];
            pts[r][s][2] = cz + sinf(a) * ringR[r] * noise;
        }
    }
    for (int r = 0; r < RINGS; r++) {
        for (int s = 0; s < SEG; s++) {
            v = emitQuad(verts, v, pts[r][s], pts[r][s+1], pts[r+1][s+1], pts[r+1][s], cols[r]);
        }
    }
    // Top cap fan.
    for (int s = 0; s < SEG; s++) {
        v = emitTri(verts, v, pts[3][s], cols[3], pts[2][s], cols[2], pts[2][s+1], cols[2]);
    }
    (void)RINGS;
    return v;
}

static int addIsland(SceneVertex* verts, int v, float cx, float cz, float scale, int seed)
{
    v = addDome(verts, v, cx, cz, 16.0f * scale, 7.0f * scale, seed);
    v = addDome(verts, v, cx + 12.0f * scale, cz + 4.0f * scale, 10.0f * scale, 4.5f * scale, seed + 3);
    v = addDome(verts, v, cx - 11.0f * scale, cz - 3.0f * scale, 8.0f * scale, 3.0f * scale, seed + 7);
    return v;
}

//--- Seagulls --------------------------------------------------------------------------------

static int addGull(SceneVertex* verts, int v,
                   float gx, float gy, float gz,
                   float hx, float hz, float flap)
{
    // Local frame: forward f = (hx, 0, hz), side s = (-hz, 0, hx).
    float fx = hx, fz = hz;
    float sx = -hz, sz = hx;
    const float white[3] = { 0.95f, 0.95f, 0.93f };
    const float gray[3]  = { 0.75f, 0.77f, 0.80f };

    float nose[3]  = { gx + fx * 0.30f, gy, gz + fz * 0.30f };
    float tail[3]  = { gx - fx * 0.25f, gy, gz - fz * 0.25f };
    float top[3]   = { gx - fx * 0.05f, gy + 0.06f, gz - fz * 0.05f };
    float bot[3]   = { gx - fx * 0.05f, gy - 0.04f, gz - fz * 0.05f };
    float left[3]  = { gx + sx * 0.06f - fx * 0.05f, gy, gz + sz * 0.06f - fz * 0.05f };
    float right[3] = { gx - sx * 0.06f - fx * 0.05f, gy, gz - sz * 0.06f - fz * 0.05f };

    v = emitTri(verts, v, nose, white, left, white, top, white);
    v = emitTri(verts, v, nose, white, top, white, right, white);
    v = emitTri(verts, v, tail, white, top, white, left, white);
    v = emitTri(verts, v, tail, white, right, white, bot, gray);

    // Wings: root -> mid -> tip, flapping in Y.
    for (int side = 0; side < 2; side++) {
        float sgn = (side == 0) ? 1.0f : -1.0f;
        float root[3] = { gx + sx * 0.05f * sgn, gy + 0.02f, gz + sz * 0.05f * sgn };
        float mid[3]  = { gx + sx * 0.38f * sgn - fx * 0.06f, gy + 0.02f + flap * 0.12f,
                          gz + sz * 0.38f * sgn - fz * 0.06f };
        float tip[3]  = { gx + sx * 0.70f * sgn - fx * 0.16f, gy + 0.02f + flap * 0.30f,
                          gz + sz * 0.70f * sgn - fz * 0.16f };
        float back[3] = { gx - fx * 0.18f + sx * 0.10f * sgn, gy, gz - fz * 0.18f + sz * 0.10f * sgn };
        v = emitTri(verts, v, root, white, mid, white, tip, gray);
        v = emitTri(verts, v, root, white, tip, gray, back, white);
    }
    return v;
}

//--- Props assembly ------------------------------------------------------------------------

static int buildPalms(int v,bool bake)
{
    static const float palms[PALM_COUNT][5] = {
        { -5.5f, 11.0f, 4.5f, 0.9f, 0.4f },
        {  6.0f,  9.0f, 4.0f, 0.7f, 2.8f },
        { -12.0f, 16.0f, 5.0f, 1.1f, 1.2f },
        { 10.0f, 20.0f, 5.4f, 1.0f, 3.6f },
        { -6.0f, 26.0f, 4.6f, 0.8f, 0.9f },
        { 14.0f, 13.0f, 3.8f, 0.6f, 2.2f },
    };
    for (int i=0;i<PALM_COUNT;++i) {
        if (bake) bakeContact(palms[i][0],palms[i][1],2.35f,.22f);
        v = addPalm(g_propsVerts,v,palms[i][0],palms[i][1],
                    palms[i][2],palms[i][3],palms[i][4],i+1);
    }
    return v;
}

static int buildHearth(SceneVertex* verts,int v)
{
    float y=Scene_MeshHeight(FIRE_X,FIRE_Z);
    for (int i=0;i<9;++i) {
        float a=i*2*M_PI/9;
        float x=FIRE_X+.54f*cosf(a), z=FIRE_Z+.54f*sinf(a);
        v=addRock(verts,v,x,Scene_MeshHeight(x,z)+.055f,z,.196f,.94f,31+i);
    }
    // Charred logs, each tilted from the sand toward the centre.
    const float bark[]={.24f,.105f,.045f}, cut[]={.56f,.31f,.14f};
    for (int i=0;i<5;++i) {
        float a=i*2*M_PI/5, x=cosf(a), z=sinf(a);
        float end[]={FIRE_X+.47f*x,y+.12f,FIRE_Z+.47f*z};
        float inner[]={FIRE_X-.08f*x,y+.28f,FIRE_Z-.08f*z};
        for (int j=0;j<6;++j) {
            float b=j*M_PI/3, c=(j+1)*M_PI/3;
            float p[4][3];
            for (int k=0;k<4;++k) {
                const float* centre=k<2 ? end : inner;
                float t=k==0 || k==3 ? b : c;
                p[k][0]=centre[0]-.085f*z*cosf(t);
                p[k][1]=centre[1]+.085f*sinf(t);
                p[k][2]=centre[2]+.085f*x*cosf(t);
            }
            v=emitQuad(verts,v,p[0],p[1],p[2],p[3],bark);
            v=emitTri(verts,v,end,cut,p[0],cut,p[1],cut);
        }
    }
    return v;
}

static void buildProps(void)
{
    g_propsVerts = (SceneVertex*)malloc(PROPS_MAX_VERTS * sizeof(SceneVertex));
    int v = 0;

    //--- Beach rocks ---
    const float beachRocks[][4] = { // x, z, radius, stretchY
        { -8.0f, 12.0f, 1.1f, 1.0f },
        {  5.5f, 16.0f, 0.7f, 0.9f },
        { 12.0f,  9.0f, 1.4f, 1.1f },
        { -15.0f, 18.0f, 0.9f, 1.0f },
        {  2.0f, 21.0f, 0.55f, 0.8f },
        { -3.0f,  8.5f, 0.5f, 0.9f },
        { -10.5f, 13.5f, 0.45f, 0.8f }, // cluster near big rock
        { -6.8f, 13.2f, 0.35f, 0.7f },
        { 13.5f, 10.5f, 0.5f, 0.8f },
        { 20.0f, 22.0f, 1.2f, 1.0f },
    };
    for (int i = 0; i < 10; i++) {
        bakeContact(beachRocks[i][0],beachRocks[i][1],1.6f+beachRocks[i][2],.24f);
        float gy = terrainHeight(beachRocks[i][0], beachRocks[i][1]);
        v = addRock(g_propsVerts, v, beachRocks[i][0],
                    gy + beachRocks[i][2] * 0.25f, beachRocks[i][1],
                    beachRocks[i][2], beachRocks[i][3], i + 1);
    }

    //--- Sea stacks (rise from the seabed through the water) ---
    const float seaStacks[][4] = { // x, z, radius, stretchY
        { -6.0f, -2.0f, 1.3f, 2.6f },
        {  8.0f, -5.0f, 1.0f, 2.0f },
        { -14.0f, -8.0f, 1.6f, 3.0f },
        {  3.5f, -9.0f, 0.7f, 1.6f },
    };
    for (int i = 0; i < 4; i++) {
        float gy = terrainHeight(seaStacks[i][0], seaStacks[i][1]);
        v = addRock(g_propsVerts, v, seaStacks[i][0],
                    gy + seaStacks[i][2] * seaStacks[i][3] * 0.45f, seaStacks[i][1],
                    seaStacks[i][2], seaStacks[i][3], 20 + i);
    }

    bakeContact(FIRE_X,FIRE_Z,2,.19f);
    v=buildHearth(g_propsVerts,v);
    //--- Palm trees ---
    palmStart = v;
    palmEnd = v = buildPalms(v,true);

    //--- Beach props ---
    v = addUmbrella(g_propsVerts, v, umbrellaX, umbrellaZ);
    v = addDriftwood(g_propsVerts, v, -9.0f, 10.5f, 0.9f);
    v = addStarfish(g_propsVerts, v, 1.8f, 11.0f, 0.3f);
    v = addStarfish(g_propsVerts, v, -2.5f, 9.5f, 1.1f);

    //--- Distant islands ---
    v = addIsland(g_propsVerts, v, -40.0f, -130.0f, 1.2f, 1);
    v = addIsland(g_propsVerts, v, 30.0f, -150.0f, 1.5f, 5);
    v = addIsland(g_propsVerts, v, 75.0f, -120.0f, 0.9f, 9);

    //--- Grass tufts on the dunes ---
    g_rngState = 777;
    int placed = 0;
    for (int attempt = 0; attempt < 400 && placed < 80; attempt++) {
        float gx = (frand() - 0.5f) * 100.0f;
        float gz = 14.0f + frand() * 40.0f;
        float gy = terrainHeight(gx, gz);
        if (gy < 0.95f) continue;
        v = addGrassTuft(g_propsVerts, v, gx, gz, 0.30f + frand() * 0.25f, placed + 1);
        placed++;
    }

    g_propsVertCount = v;

    g_propsVbo = linearAlloc(g_propsVertCount * sizeof(SceneVertex));
    memcpy(g_propsVbo, g_propsVerts, g_propsVertCount * sizeof(SceneVertex));
    GSPGPU_FlushDataCache((u32*)g_propsVbo, g_propsVertCount * sizeof(SceneVertex));
}

//--- Gulls ---------------------------------------------------------------------------

static void buildGulls(void)
{
    g_gullVerts = (SceneVertex*)malloc(g_gullVertCount * sizeof(SceneVertex));
    g_gullVbo = linearAlloc(g_gullVertCount * sizeof(SceneVertex));
}

static void updateGulls(float deltaTime)
{
    g_gullTime += deltaTime;
    int v = 0;
    for (int i = 0; i < GULL_COUNT; i++) {
        float speed = 0.22f + (float)i * 0.06f;
        float ang = g_gullTime * speed + (float)i * 2.1f;
        float cx = -5.0f + (float)i * 9.0f;
        float cz = -14.0f - (float)i * 7.0f;
        float radius = 9.0f + (float)i * 3.5f;
        float gx = cx + cosf(ang) * radius;
        float gz = cz + sinf(ang) * radius;
        float gy = 9.0f + (float)i * 2.5f + sinf(g_gullTime * 0.7f + (float)i) * 0.8f;
        // Heading: tangent to the circle.
        float hx = -sinf(ang), hz = cosf(ang);
        float flap = sinf(g_gullTime * 7.0f + (float)i * 1.3f);
        v = addGull(g_gullVerts, v, gx, gy, gz, hx, hz, flap);
    }
    memcpy(g_gullVbo, g_gullVerts, g_gullVertCount * sizeof(SceneVertex));
    GSPGPU_FlushDataCache((u32*)g_gullVbo, g_gullVertCount * sizeof(SceneVertex));
}

//--- Public API -----------------------------------------------------------------

void Scene_Init(void)
{
    buildSky();
    buildTerrain();
    Sand_Init(g_terrainVerts,TERRAIN_CELLS+1);
    buildProps();
    g_terrainVbo = linearAlloc(g_terrainVertCount * sizeof(SceneVertex));
    memcpy(g_terrainVbo, g_terrainVerts, g_terrainVertCount * sizeof(SceneVertex));
    GSPGPU_FlushDataCache((u32*)g_terrainVbo, g_terrainVertCount * sizeof(SceneVertex));
    buildGulls();
    updateGulls(0.0f);

    g_dvlb = DVLB_ParseFile((u32*)sky_shbin, (u32)sky_shbin_size);
    shaderProgramInit(&g_program);
    shaderProgramSetVsh(&g_program, &g_dvlb->DVLE[0]);
    C3D_BindProgram(&g_program);
    uLoc_projection = shaderInstanceGetUniformLocation(g_program.vertexShader, "projection");
    uLoc_view = shaderInstanceGetUniformLocation(g_program.vertexShader, "view");
    uLoc_lightUV = shaderInstanceGetUniformLocation(g_program.vertexShader, "lightUV");
    uLoc_cloud = shaderInstanceGetUniformLocation(g_program.vertexShader, "cloudUV");

    domeBinary = DVLB_ParseFile((u32*)dome_shbin, dome_shbin_size);
    shaderProgramInit(&domeProgram);
    shaderProgramSetVsh(&domeProgram, &domeBinary->DVLE[0]);
    domeMvpLoc = shaderInstanceGetUniformLocation(domeProgram.vertexShader, "skyMvp");
}

void Scene_InitCampfire(void)
{
    // Only rocks and the hearth precede the dynamic palms.
    Campfire_Init(g_terrainVerts,g_terrainIndices,g_terrainIndexCount,g_propsVerts,palmStart);
}

static bool details = true;

bool Scene_DetailsEnabled(void) { return details; }
bool Scene_PuddlesEnabled(void) { return puddles; }

void Scene_Update(float deltaTime)
{
    if (hidKeysDown() & KEY_ZR) details = !details;
    if (hidKeysDown() & KEY_DRIGHT) puddles = !puddles;
    // Update once before the shadow pass so silhouettes and reflections agree.
    static bool bent;
    if (Storm_Strength()>0 || bent) {
        bent = Storm_Strength()>0;
        palmTime += deltaTime;
        buildPalms(palmStart,false);
        SceneVertex* first = (SceneVertex*)g_propsVbo+palmStart;
        size_t bytes = (palmEnd-palmStart)*sizeof(SceneVertex);
        memcpy(first,g_propsVerts+palmStart,bytes);
        GSPGPU_FlushDataCache((u32*)first,bytes);
    }
    // The dome is camera-relative and the day lasts five minutes. Keep
    // lightning, hour jumps and the first visible stars frame-accurate.
    static float skyAge;
    static bool skyReady, flashed, hadStars;
    bool flash = Storm_Flash()>0, stars = DayCycle_Get()->stars>0;
    skyAge += deltaTime;
    if (skyAge >= 0.1f || !skyReady || flash || flashed || stars != hadStars ||
        (hidKeysDown() & KEY_X)) {
        updateSky();
        skyReady = true;
        skyAge = 0;
        flashed = flash;
        hadStars = stars;
    }
    updateGulls(deltaTime);
    Campfire_Update(deltaTime);
}

static void setupVertexColorState(void* vboData)
{
    C3D_AttrInfo* attrInfo = C3D_GetAttrInfo();
    AttrInfo_Init(attrInfo);
    AttrInfo_AddLoader(attrInfo, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(attrInfo, 1, GPU_FLOAT, 3);

    C3D_BufInfo* bufInfo = C3D_GetBufInfo();
    BufInfo_Init(bufInfo);
    BufInfo_Add(bufInfo, vboData, sizeof(SceneVertex), 2, 0x10);

    for (int s = 0; s < 6; s++) {
        C3D_TexEnv* env = C3D_GetTexEnv(s);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    }
    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env0, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Both, GPU_REPLACE);
}

void Scene_RenderCasters(void)
{
    Shadow_DrawCaster(g_propsVbo, sizeof(SceneVertex), g_propsVertCount);
    Shadow_DrawCaster(g_gullVbo, sizeof(SceneVertex), g_gullVertCount);
}

void Scene_Render(void)
{
    C3D_LightEnvBind(NULL);
    C3D_BindProgram(&domeProgram);
    // citro3d dereferences the texture for units 1 and 2 even when unbinding.
    C3D_TexBind(0, NULL);

    const C3D_Mtx* proj = Camera_GetProjMatrix();
    const C3D_Mtx* view = Camera_GetViewMatrix();

    //--- Sky dome: rotation-only view (sky is centered on camera) ---
    {
        C3D_Mtx mvp;
        Mtx_Multiply(&mvp, proj, Camera_GetSkyViewMatrix());
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, domeMvpLoc, &mvp);
        setupVertexColorState(g_skyVbo);

        C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_CullFace(GPU_CULL_NONE);
        int count = g_skyIndexCount - (DayCycle_Get()->stars > 0 ? 0 : 3*STAR_COUNT);
        C3D_DrawElements(GPU_TRIANGLES, count, C3D_UNSIGNED_SHORT, g_skyIndices);
    }

    const DayLight* sun=DayCycle_Get();
    if (sun->discVisibility>0) {
        const float* eye=Camera_GetPosition();
        const float* d=sun->direction;
        float glow=sun->discVisibility*(1-.82f*sun->stars);
        FX_Glow(eye[0]+d[0]*SKY_RADIUS,eye[1]+d[1]*SKY_RADIUS,eye[2]+d[2]*SKY_RADIUS,
                .21f*SKY_RADIUS,.52f*glow,.34f*glow,.14f*glow);
    }
    Clouds_Draw();
    Storm_DrawBolt();
    Rain_Fog(true);
    C3D_BindProgram(&g_program);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_projection, proj);
    //--- Terrain ---
    {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, view);
        setupVertexColorState(g_terrainVbo);
        float wet = Rain_Wetness();
        bool film = Sand_Bind(wet,puddles);
        if (!film) {
            Shadow_Receive(uLoc_lightUV);
            Clouds_Receive(uLoc_cloud, 3);
        }
        if (!film && wet>0) {
            C3D_TexEnv* sand = C3D_GetTexEnv(4);
            u32 tint = 0xff000000u | ((u32)(255-43*wet)<<16)
                     | ((u32)(255-60*wet)<<8) | (u32)(255-68*wet);
            C3D_TexEnvColor(sand,tint);
            C3D_TexEnvSrc(sand,C3D_RGB,GPU_PREVIOUS,GPU_CONSTANT,0);
            C3D_TexEnvFunc(sand,C3D_RGB,GPU_MODULATE);
        }

        C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_DrawElements(GPU_TRIANGLES, g_terrainIndexCount, C3D_UNSIGNED_SHORT, g_terrainIndices);
        int row = TERRAIN_CELLS*6;
        if (film && puddles)
            Sand_DrawReflections(wet,g_terrainIndices+(TERRAIN_CELLS/2)*row,(TERRAIN_CELLS/4)*row);
        if (details) {
            // Cover the sandbars and playable beach, not the entire seabed.
            setupVertexColorState(g_terrainVbo);
            Sand_DrawDetail(wet,g_terrainIndices+(TERRAIN_CELLS/2-4)*row,20*row);
        }
        if (film || details) {
            C3D_BindProgram(&g_program);
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,uLoc_projection,proj);
        }
    }

    //--- All static props (rocks, palms, islands, umbrella, grass, ...) ---
    {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, view);
        setupVertexColorState(g_propsVbo);
        Shadow_Receive(uLoc_lightUV);
        Clouds_Receive(uLoc_cloud, 3);

        C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_DrawArrays(GPU_TRIANGLES, 0, g_propsVertCount);
    }

    //--- Seagulls (dynamic VBO) ---
    {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, view);
        setupVertexColorState(g_gullVbo);
        Shadow_Receive(uLoc_lightUV);
        Clouds_Receive(uLoc_cloud, 3);

        C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_DrawArrays(GPU_TRIANGLES, 0, g_gullVertCount);
    }
    Campfire_Draw(false);
}

// Reflection pass: only what lives above the water plane. Terrain is skipped
// on purpose — the underwater part would sit between the mirrored camera and
// the water plane and occlude the reflection (no oblique clipping on PICA200).
void Scene_RenderReflection(void)
{
    C3D_BindProgram(&g_program);

    const C3D_Mtx* proj = Camera_GetProjMatrix();
    const C3D_Mtx* view = Camera_GetViewMatrix(); // reflectView in reflection mode

    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_projection, proj);

    // The procedural sky already contributes to the water color/fresnel.
    // Keep the RTT background as the clear color instead of rendering a
    // second, mirrored sky dome; this avoids a bright doubled sky in water.
    //--- Static props (palms, rocks, islands, umbrella, ...) ---
    {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, view);
        setupVertexColorState(g_propsVbo);
        Shadow_Receive(uLoc_lightUV);
        Clouds_Receive(uLoc_cloud, 3);

        C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_DrawArrays(GPU_TRIANGLES, 0, g_propsVertCount);
    }
    Campfire_Draw(true);
}

void Scene_Destroy(void)
{
    Campfire_Destroy();
    Sand_Destroy();
    if (g_skyVerts)      { free(g_skyVerts); g_skyVerts = NULL; }
    if (g_skyIndices)    { linearFree(g_skyIndices); g_skyIndices = NULL; }
    if (g_skyVbo)        { linearFree(g_skyVbo); g_skyVbo = NULL; }
    if (g_terrainVerts)  { free(g_terrainVerts); g_terrainVerts = NULL; }
    if (g_terrainIndices){ linearFree(g_terrainIndices); g_terrainIndices = NULL; }
    if (g_terrainVbo)    { linearFree(g_terrainVbo); g_terrainVbo = NULL; }
    if (g_propsVerts)    { free(g_propsVerts); g_propsVerts = NULL; }
    if (g_propsVbo)      { linearFree(g_propsVbo); g_propsVbo = NULL; }
    if (g_gullVerts)     { free(g_gullVerts); g_gullVerts = NULL; }
    if (g_gullVbo)       { linearFree(g_gullVbo); g_gullVbo = NULL; }

    shaderProgramFree(&g_program);
    shaderProgramFree(&domeProgram);
    DVLB_Free(domeBinary);
    if (g_dvlb) { DVLB_Free(g_dvlb); g_dvlb = NULL; }
}
