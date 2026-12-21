#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "character.h"
#include "campfire.h"
#include "water.h"
#include "shadow.h"
#include "footprints.h"
#include "clouds.h"
#include "daycycle.h"

#include "camera.h"
#include "scene.h"

//---------------------------------------------------------------------------------
// Joint-local meshes with CPU skinning. Each frame bone matrices are computed
// procedurally (walk cycle), vertices are transformed on CPU and uploaded
// to dynamic position/colour and normal streams for one draw.
//---------------------------------------------------------------------------------

typedef SceneVertex CharacterVertex;

//--- Bone definitions -----------------------------------------------------------
typedef struct {
    float offset[3];
    int parent;
} Bone;

enum {
    BONE_ROOT = 0,
    BONE_TORSO,
    BONE_HEAD,
    BONE_ARM_L_UP, BONE_ARM_L_LO,
    BONE_ARM_R_UP, BONE_ARM_R_LO,
    BONE_LEG_L_UP, BONE_LEG_L_LO,
    BONE_LEG_R_UP, BONE_LEG_R_LO,
    BONE_COUNT
};

static const Bone g_bones[BONE_COUNT] = {
    [BONE_ROOT]     = {{0,0,0}, -1},
    [BONE_TORSO]    = {{0,0,0}, BONE_ROOT},
    [BONE_HEAD]     = {{0,.58f,0}, BONE_TORSO},
    [BONE_ARM_L_UP] = {{-.215f,.46f,0}, BONE_TORSO},
    [BONE_ARM_L_LO] = {{0,-.29f,0}, BONE_ARM_L_UP},
    [BONE_ARM_R_UP] = {{ .215f,.46f,0}, BONE_TORSO},
    [BONE_ARM_R_LO] = {{0,-.29f,0}, BONE_ARM_R_UP},
    [BONE_LEG_L_UP] = {{-.108f,0,0}, BONE_ROOT},
    [BONE_LEG_L_LO] = {{0,-.42f,0}, BONE_LEG_L_UP},
    [BONE_LEG_R_UP] = {{ .108f,0,0}, BONE_ROOT},
    [BONE_LEG_R_LO] = {{0,-.42f,0}, BONE_LEG_R_UP},
};

static int firstVertex[BONE_COUNT+1];
static float (*faceNormal)[3];

//--- State ----------------------------------------------------------------------

static CharacterVertex* g_bindVerts  = NULL;  // bind pose vertices (CPU)
static void*        g_vboData    = NULL;  // linearAlloc'd dynamic VBO
static float (*g_normals)[3];
static int          g_vertCount  = 0;

static DVLB_s* g_litDvlb = NULL;
static shaderProgram_s g_litProgram;
static int uLit_projection = -1;
static int uLit_view = -1;
static int uLit_lightUV = -1;
static int uLit_cloud = -1;
static DVLB_s* g_colorDvlb = NULL;
static shaderProgram_s g_colorProgram;
static int uColor_projection = -1;
static int uColor_view = -1;
static int uColor_lightUV = -1;
static int uColor_cloud = -1;

#include "sky_shbin.h"
#include "character_shbin.h"

static bool litCharacter(void)
{
    if (!g_normals || !g_litProgram.vertexShader) return false;
    return Campfire_PointLightEnabled() || !g_colorProgram.vertexShader;
}

// Character state
static float g_pos[3]     = { 0.0f, 1.32f, 10.0f };  // 0.5 (ground) + 0.82 (leg length)
static float g_facing     = (float)M_PI; // face the ocean
static float g_walkPhase  = 0.0f;
static float g_moveAmount = 0.0f;    // 0=idle, 1=full walk (smoothed)
static bool  g_inWater    = false;
static bool  g_jumping;
static float g_jumpSpeed;
static float g_velX, g_velZ;
static float g_jumpBuffer;
static bool  g_jumpCut;

// Camera-relative platformer movement. Ground control is responsive; air
// control steers momentum instead of replacing it.
#define MOVE_SPEED        3.6f
#define GROUND_ACCEL     23.0f
#define GROUND_DECEL     28.0f
#define AIR_ACCEL         9.0f
#define AIR_DECEL         1.8f
#define TURN_SPEED       15.0f
#define AIR_TURN_SPEED    9.0f
#define JUMP_SPEED        6.1f
#define WATER_JUMP_SPEED  5.5f
#define GRAVITY          18.0f
#define JUMP_BUFFER       0.13f

static CharacterState g_waterState;

// Bone world matrices (row-major 4x4)
static float g_boneMat[BONE_COUNT][16];
static float g_boneRot[BONE_COUNT][3]; // per-bone euler angles (x=pitch, y=yaw, z=roll)

//--- Math helpers ---------------------------------------------------------------

static void matIdentity(float* m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

// Row-major multiply: out = a * b
static void matMul(float* out, const float* a, const float* b)
{
    float r[16];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++)
                s += a[i*4+k] * b[k*4+j];
            r[i*4+j] = s;
        }
    }
    memcpy(out, r, sizeof(r));
}

static void matTranslate(float* m, float x, float y, float z)
{
    matIdentity(m);
    m[3] = x; m[7] = y; m[11] = z;
}

// Row-major rotation around X axis
static void matRotX(float* m, float a)
{
    matIdentity(m);
    float c = cosf(a), s = sinf(a);
    m[5] = c;  m[6] = -s;
    m[9] = s;  m[10] = c;
}

static void matRotY(float* m, float a)
{
    matIdentity(m);
    float c = cosf(a), s = sinf(a);
    m[0] = c;  m[2] = s;
    m[8] = -s; m[10] = c;
}

static void matRotZ(float* m, float a)
{
    matIdentity(m);
    float c = cosf(a), s = sinf(a);
    m[0] = c;  m[1] = -s;
    m[4] = s;  m[5] = c;
}

// Transform a point by a row-major matrix
static void matTransformPoint(const float* m, const float* in, float* out)
{
    out[0] = m[0]*in[0] + m[1]*in[1] + m[2]*in[2]  + m[3];
    out[1] = m[4]*in[0] + m[5]*in[1] + m[6]*in[2]  + m[7];
    out[2] = m[8]*in[0] + m[9]*in[1] + m[10]*in[2] + m[11];
}

//--- Bind pose mesh generation --------------------------------------------------

// Horizontal elliptical sections in joint-local millimetres. Each section
// names the material of the strip leading up to it. Zero radius caps a mesh.
enum { SKIN, LINEN, SEA, TRIM, HAIR, STRAW, BAND };
static const float palette[][3] = {
    { .91f,.62f,.42f }, { .99f,.94f,.79f }, { .12f,.46f,.49f },
    { .38f,.76f,.70f }, { .26f,.15f,.10f }, { .98f,.77f,.40f },
    { .67f,.27f,.16f }
};
typedef struct { int y, rx, rz, z, material; } Ring;
static const Ring shirt[] = {
    {-35,0,0,0,0}, {-35,218,148,0,SEA}, {5,220,150,0,TRIM},
    {160,183,123,0,LINEN}, {440,238,140,0,LINEN},
    {515,182,105,0,LINEN}, {540,90,90,0,TRIM}, {620,80,78,0,SKIN}
};
static const Ring head[] = {
    {0,0,0,22,0}, {18,105,115,22,SKIN}, {100,154,158,5,SKIN},
    {199,155,162,0,SKIN}, {220,172,174,0,HAIR},
    {204,333,318,0,STRAW}, {230,338,320,0,STRAW},
    {260,190,185,0,STRAW}, {309,183,178,0,BAND},
    {375,161,155,0,STRAW}, {388,0,0,0,STRAW}
};
static const Ring sleeve[] = {
    {-320,0,0,0,0}, {-290,65,66,0,SKIN}, {-151,70,75,0,SKIN},
    {-151,96,98,0,TRIM}, {-116,96,98,0,TRIM}, {8,94,97,0,LINEN},
    {65,0,0,0,LINEN}
};
static const Ring forearm[] = {
    {-337,0,0,18,0}, {-309,51,60,15,SKIN}, {-227,43,44,0,SKIN},
    {-72,66,67,0,SKIN}, {21,59,59,0,SKIN}, {37,0,0,0,SKIN}
};
static const Ring shorts[] = {
    {-458,0,0,0,0}, {-420,76,80,0,SKIN}, {-302,84,86,0,SKIN},
    {-302,108,116,0,TRIM}, {-270,109,118,0,TRIM},
    {-36,118,140,0,SEA}, {58,92,98,0,SEA}, {65,0,0,0,SEA}
};
static const Ring calf[] = {
    {-400,0,0,53,0}, {-400,75,133,53,SKIN}, {-353,75,130,53,SKIN},
    {-317,53,60,0,SKIN}, {-143,80,85,-10,SKIN},
    {7,72,78,0,SKIN}, {35,0,0,0,SKIN}
};

static void profile(const Ring* rings, int count, int sides)
{
    for (int j=1; j<count; ++j) {
        const Ring *lo=&rings[j-1], *hi=&rings[j];
        for (int i=0; i<sides; ++i) {
            float angle = (i+.5f)*2*M_PI/sides;
            float x=cosf(angle), z=sinf(angle);
            float dy=hi->y-lo->y;
            float ny=(lo->rx-hi->rx)*x*x+(lo->rz-hi->rz)*z*z+(lo->z-hi->z)*z;
            float inv=1/sqrtf(dy*dy+ny*ny);
            float normal[3]={x*dy*inv,ny*inv,z*dy*inv};
            int mat=hi->material;
            if (rings==head && j<=3 && z<-.1f) mat=HAIR;
            float shade=.86f+.14f*normal[1]+.07f*normal[0];
            static const int order[]={0,2,1,1,2,3};
            for (int k=lo->rx ? 0 : 3; k<(hi->rx ? 6 : 3); ++k) {
                int corner=order[k];
                const Ring* r=corner<2 ? lo : hi;
                float a=((i+(corner&1))%sides)*2*M_PI/sides;
                CharacterVertex* v=&g_bindVerts[g_vertCount];
                v->pos[0]=.001f*r->rx*cosf(a);
                v->pos[1]=.001f*r->y;
                v->pos[2]=.001f*(r->z+r->rz*sinf(a));
                // Bake occlusion into the bind pose, strongest below the brim,
                // collar, sleeve cuffs and shorts. No per-frame AO work.
                float ao=1;
                if (rings==head && r->y<=220) ao=1-.23f*r->y/220;
                if (rings==shirt && r->y>=515) ao=.82f;
                if (rings==sleeve && mat==SKIN && r->y==-151) ao=.76f;
                if (rings==shorts && mat==SKIN && r->y==-302) ao=.76f;
                if (rings==shorts && r->y>=-36) ao=.84f;
                for (int c=0;c<3;++c) v->color[c]=palette[mat][c]*shade*ao;
                if (k%3==0) memcpy(faceNormal[g_vertCount/3],normal,sizeof(normal));
                ++g_vertCount;
            }
        }
    }
}

// Two small eyes on the front facets, just clear of the face.
static void addEyes(void)
{
    static const int corners[]={0,1,2,2,1,3};
    for (int side=-1;side<=1;side+=2) {
        for (int i=0;i<6;++i) {
            float x=(corners[i]&1) ? .069f : .039f;
            CharacterVertex* v=&g_bindVerts[g_vertCount];
            v->pos[0]=side*x;
            v->pos[1]=(corners[i]&2) ? .158f : .116f;
            v->pos[2]=.165f-.275f*x;
            memcpy(v->color,palette[HAIR],sizeof(v->color));
            if (i%3==0)
                memcpy(faceNormal[g_vertCount/3],(float[]){.265f*side,0,.964f},sizeof(v->pos));
            ++g_vertCount;
        }
    }
}

#define PROFILE(mesh,n) {mesh, sizeof(mesh)/sizeof(Ring), n}
static void buildBindPose(void)
{
    static const struct { const Ring* rings; int count, sides; } parts[BONE_COUNT] = {
        {NULL,0,0}, PROFILE(shirt,8), PROFILE(head,12),
        PROFILE(sleeve,6), PROFILE(forearm,6), PROFILE(sleeve,6), PROFILE(forearm,6),
        PROFILE(shorts,8), PROFILE(calf,6), PROFILE(shorts,8), PROFILE(calf,6)
    };
    int capacity=12; // eyes
    for (int b=1;b<BONE_COUNT;++b)
        capacity+=(parts[b].count-1)*parts[b].sides*6;
    g_bindVerts=malloc(capacity*sizeof(*g_bindVerts));
    faceNormal=malloc(capacity/3*sizeof(*faceNormal));
    g_vertCount=0;
    for (int b=1;b<BONE_COUNT;++b) {
        firstVertex[b]=g_vertCount;
        profile(parts[b].rings,parts[b].count,parts[b].sides);
        if (b==BONE_HEAD) addEyes();
    }
    firstVertex[BONE_COUNT]=g_vertCount;
}

//--- Animation ------------------------------------------------------------------

static void computeBoneMatrices(void)
{
    // Root transform: position + facing
    float rootMat[16], tmp[16], rotY[16];
    matTranslate(rootMat, g_pos[0], g_pos[1], g_pos[2]);
    matRotY(rotY, g_facing);
    matMul(g_boneMat[BONE_ROOT], rootMat, rotY);

    // Compute local transform for each bone, then world = parentWorld * local
    for (int b = 1; b < BONE_COUNT; b++) {
        const Bone* bone = &g_bones[b];

        // Local translation (offset from parent joint)
        float trans[16];
        matTranslate(trans, bone->offset[0], bone->offset[1], bone->offset[2]);

        // Local rotation from animation angles
        float rx[16], ry[16], rz[16], rot[16], tmp2[16];
        matRotX(rx, g_boneRot[b][0]);
        matRotY(ry, g_boneRot[b][1]);
        matRotZ(rz, g_boneRot[b][2]);
        matMul(tmp2, ry, rx);
        matMul(rot, tmp2, rz);

        // local = trans * rot
        matMul(tmp, trans, rot);

        // world = parentWorld * local
        int p = bone->parent;
        if (p >= 0)
            matMul(g_boneMat[b], g_boneMat[p], tmp);
        else
            memcpy(g_boneMat[b], tmp, sizeof(tmp));
    }
}

static void updateAnimation(float deltaTime, float moveSpeed)
{
    // Smooth walk blend follows analog stick strength as well as speed.
    float target = fminf(moveSpeed / 0.90f, 1.0f);
    g_moveAmount += (target - g_moveAmount) * fminf(deltaTime * 8.0f, 1.0f);

    if (moveSpeed > 0.01f)
        g_walkPhase += deltaTime * (5.2f + moveSpeed * 2.2f)
                     * fminf(moveSpeed / 1.1f, 1.0f);

    static float airAmount;
    airAmount += ((g_jumping ? 1.0f : 0.0f) - airAmount)
               * fminf(deltaTime * 12.0f, 1.0f);
    float phase = g_walkPhase;
    float walk = g_moveAmount;
    float air = airAmount;
    float idle = 1.0f - walk;

    // Breathing idle motion
    static float idlePhase;
    idlePhase = fmodf(idlePhase+deltaTime*1.6f,2*(float)M_PI);
    float breath = sinf(idlePhase) * 0.02f * idle;

    // Reset all rotations
    memset(g_boneRot, 0, sizeof(g_boneRot));

    // Torso: slight lean forward when walking + breathing
    g_boneRot[BONE_TORSO][0] = 0.08f * walk * (1.0f - 0.5f * air) + breath;

    // Head: counter-rotate slightly to look forward
    g_boneRot[BONE_HEAD][0] = -0.05f * walk * (1.0f - air);

    // Walk cycle: legs swing opposite, arms swing opposite to legs
    float swing = sinf(phase);
    float swing2 = sinf(phase + (float)M_PI);

    // Left leg forward when right arm forward
    g_boneRot[BONE_LEG_L_UP][0] = swing * 0.55f * walk * (1.0f - 0.65f * air)
                                 - 0.20f * air;
    g_boneRot[BONE_LEG_R_UP][0] = swing2 * 0.55f * walk * (1.0f - 0.65f * air)
                                 - 0.11f * air;

    // Knee bend: only bends backward (negative X rotation)
    float kneeL = fmaxf(0.0f, -sinf(phase - 0.5f)) * 0.7f * walk;
    float kneeR = fmaxf(0.0f, -sinf(phase + (float)M_PI - 0.5f)) * 0.7f * walk;
    g_boneRot[BONE_LEG_L_LO][0] = -kneeL * (1.0f - 0.4f * air) + 0.38f * air;
    g_boneRot[BONE_LEG_R_LO][0] = -kneeR * (1.0f - 0.4f * air) + 0.28f * air;

    // Arms swing opposite to legs
    g_boneRot[BONE_ARM_L_UP][0] = swing2 * 0.45f * walk * (1.0f - 0.55f * air);
    g_boneRot[BONE_ARM_R_UP][0] = swing * 0.45f * walk * (1.0f - 0.55f * air);

    // Elbow slight bend
    g_boneRot[BONE_ARM_L_LO][0] = -0.2f - 0.15f * walk * (1.0f - air);
    g_boneRot[BONE_ARM_R_LO][0] = -0.2f - 0.15f * walk * (1.0f - air);

    // Arms out to sides slightly (Z rotation) for natural pose; spread them
    // in the air for a readable, balanced jump silhouette.
    g_boneRot[BONE_ARM_L_UP][2] = -0.12f - 0.46f * air;
    g_boneRot[BONE_ARM_R_UP][2] =  0.12f + 0.46f * air;

    // Idle: arms hang with slight sway
    g_boneRot[BONE_ARM_L_UP][0] += sinf(idlePhase) * 0.03f * idle;
    g_boneRot[BONE_ARM_R_UP][0] += sinf(idlePhase + 1.0f) * 0.03f * idle;
}

//--- Skinning -------------------------------------------------------------------

static void skinVertices(void)
{
    CharacterVertex* posed = g_vboData;
    const DayLight* sun = DayCycle_Get();
    const float* eye = Camera_GetPosition();
    bool details = Scene_DetailsEnabled();
    bool point = litCharacter();
    for (int b=1; b<BONE_COUNT; ++b) {
        const float* mat = g_boneMat[b];
        float rim = 0;
        float x = eye[0]-mat[3], y = eye[1]-mat[7], z = eye[2]-mat[11];
        float invDist = 1/sqrtf(x*x+y*y+z*z+0.0001f);

        for (int idx=firstVertex[b];idx<firstVertex[b+1];idx+=3) {
            if (point || details) {
                const float* n=faceNormal[idx/3];
                float nx=mat[0]*n[0]+mat[1]*n[1]+mat[2]*n[2];
                float ny=mat[4]*n[0]+mat[5]*n[1]+mat[6]*n[2];
                float nz=mat[8]*n[0]+mat[9]*n[1]+mat[10]*n[2];
                if (point) for (int j=idx;j<idx+3;++j) {
                    g_normals[j][0]=nx;
                    g_normals[j][1]=ny;
                    g_normals[j][2]=nz;
                }
                if (details) {
                    float edge = 1-fabsf(nx*x+ny*y+nz*z)*invDist;
                    const float* l = sun->direction;
                    rim = 0.42f*edge*edge*sun->shadowStrength*fmaxf(0,nx*l[0]+ny*l[1]+nz*l[2]);
                }
            }
            for (int j=idx;j<idx+3;++j) {
                matTransformPoint(mat,g_bindVerts[j].pos,posed[j].pos);
                for (int c=0;c<3;++c)
                    posed[j].color[c] = g_bindVerts[j].color[c]+rim*sun->specular[c];
            }
        }
    }

    // The low fire can only project the legs onto the beach.
    int start=firstVertex[BONE_LEG_L_UP];
    Campfire_ProjectLegs(posed+start,g_vertCount-start);

    // Upload to VBO and flush cache so GPU sees the data
    if (point) GSPGPU_FlushDataCache(g_normals,g_vertCount*sizeof(*g_normals));
    GSPGPU_FlushDataCache((u32*)g_vboData, g_vertCount * sizeof(CharacterVertex));
}

//--- Public API -----------------------------------------------------------------

void Character_Init(void)
{
    buildBindPose();
    g_vboData = linearAlloc(g_vertCount * sizeof(CharacterVertex));
    memcpy(g_vboData, g_bindVerts, g_vertCount * sizeof(CharacterVertex));
    GSPGPU_FlushDataCache((u32*)g_vboData, g_vertCount * sizeof(CharacterVertex));

    g_normals=linearAlloc(g_vertCount*sizeof(*g_normals));
    if (g_normals) {
        g_litDvlb = DVLB_ParseFile((u32*)character_shbin,character_shbin_size);
        if (g_litDvlb) {
            shaderProgramInit(&g_litProgram);
            if (shaderProgramSetVsh(&g_litProgram,&g_litDvlb->DVLE[0])==0) {
                uLit_projection = shaderInstanceGetUniformLocation(g_litProgram.vertexShader,"projection");
                uLit_view = shaderInstanceGetUniformLocation(g_litProgram.vertexShader,"view");
                uLit_lightUV = shaderInstanceGetUniformLocation(g_litProgram.vertexShader,"lightUV");
                uLit_cloud = shaderInstanceGetUniformLocation(g_litProgram.vertexShader,"cloudUV");
            }
        }
    }
    g_colorDvlb = DVLB_ParseFile((u32*)sky_shbin,sky_shbin_size);
    if (g_colorDvlb) {
        shaderProgramInit(&g_colorProgram);
        if (shaderProgramSetVsh(&g_colorProgram,&g_colorDvlb->DVLE[0])==0) {
            uColor_projection = shaderInstanceGetUniformLocation(g_colorProgram.vertexShader,"projection");
            uColor_view = shaderInstanceGetUniformLocation(g_colorProgram.vertexShader,"view");
            uColor_lightUV = shaderInstanceGetUniformLocation(g_colorProgram.vertexShader,"lightUV");
            uColor_cloud = shaderInstanceGetUniformLocation(g_colorProgram.vertexShader,"cloudUV");
        }
    }

    memset(g_boneRot, 0, sizeof(g_boneRot));
    memset(&g_waterState, 0, sizeof(g_waterState));
    g_inWater = g_jumping = false;
}

void Character_Update(float deltaTime)
{
    const float dt = fmaxf(deltaTime, 0.0001f);
    const float oldX = g_pos[0];
    const float oldY = g_pos[1];
    const float oldZ = g_pos[2];
    const float invDt = 1.0f / dt;
    const u32 down = hidKeysDown();
    const u32 held = hidKeysHeld();

    // Read the left stick as a direction and an analog speed. Rotate that
    // direction by camera yaw so pushing up always moves toward the view.
    circlePosition cpos;
    hidCircleRead(&cpos);
    float sx = (float)cpos.dx / 156.0f;
    float sy = (float)cpos.dy / 156.0f;
    float rawLen = sqrtf(sx * sx + sy * sy);
    float inputMag = 0.0f;
    if (rawLen > 0.15f) {
        inputMag = (fminf(rawLen, 1.0f) - 0.15f) / 0.85f;
        sx /= rawLen;
        sy /= rawLen;
    } else {
        sx = sy = 0.0f;
    }
    const float yaw = Camera_GetYaw();
    const float cyaw = cosf(yaw), syaw = sinf(yaw);
    // Screen right = (cos yaw, -sin yaw), screen up = (-sin yaw, -cos yaw).
    const float dirX = cyaw * sx - syaw * sy;
    const float dirZ = -syaw * sx - cyaw * sy;

    // Accelerate toward the requested velocity. Releasing the stick brakes on
    // sand, while airborne movement keeps its momentum with limited steering.
    const bool grounded = !g_jumping;
    const float desiredX = dirX * MOVE_SPEED * inputMag;
    const float desiredZ = dirZ * MOVE_SPEED * inputMag;
    float dvx = desiredX - g_velX;
    float dvz = desiredZ - g_velZ;
    float dvLen = sqrtf(dvx * dvx + dvz * dvz);
    float maxDelta = (inputMag > 0.0f ? (grounded ? GROUND_ACCEL : AIR_ACCEL)
                                      : (grounded ? GROUND_DECEL : AIR_DECEL)) * dt;
    if (dvLen > maxDelta && dvLen > 0.00001f) {
        float scale = maxDelta / dvLen;
        dvx *= scale;
        dvz *= scale;
    }
    g_velX += dvx;
    g_velZ += dvz;
    if (inputMag == 0.0f && sqrtf(g_velX * g_velX + g_velZ * g_velZ) < 0.04f)
        g_velX = g_velZ = 0.0f;

    // Turn toward the stick rather than the old velocity, so reversing input
    // turns the character immediately even while momentum catches up.
    if (inputMag > 0.0f) {
        float targetFacing = atan2f(dirX, dirZ);
        float diff = targetFacing - g_facing;
        while (diff >  (float)M_PI) diff -= 2.0f * (float)M_PI;
        while (diff < -(float)M_PI) diff += 2.0f * (float)M_PI;
        g_facing += diff * fminf(1.0f, (grounded ? TURN_SPEED : AIR_TURN_SPEED) * dt);
    }

    // Integrate horizontal movement and stop at the scene boundary.
    g_pos[0] += g_velX * dt;
    g_pos[2] += g_velZ * dt;
    if (g_pos[0] < -25.0f) { g_pos[0] = -25.0f; g_velX = 0.0f; }
    if (g_pos[0] >  25.0f) { g_pos[0] =  25.0f; g_velX = 0.0f; }
    if (g_pos[2] < -25.0f) { g_pos[2] = -25.0f; g_velZ = 0.0f; }
    if (g_pos[2] >  25.0f) { g_pos[2] =  25.0f; g_velZ = 0.0f; }
    const float moveSpeed = sqrtf(g_velX * g_velX + g_velZ * g_velZ);

    // Ground height from the shared terrain function (dunes, hill, sandbars).
    float groundY = Scene_TerrainHeight(g_pos[0], g_pos[2]);
    float shoreZ = 6.0f;

    // LEG_LENGTH: hip height above ground so feet touch the surface.
    // Legs extend downward from root: ULEG_L + LLEG_L = 0.42 + 0.40 = 0.82
    const float LEG_LENGTH = 0.82f;

    float waterY = Water_GetHeight(g_pos[0], g_pos[2]);
    // Hysteresis prevents an entry splash from triggering another at the shore.
    float contactDepth = fminf(waterY, 0.04f) - groundY;
    bool wet = (g_pos[2] < shoreZ + 1.0f) &&
               (g_inWater ? groundY < -0.02f : contactDepth > 0.10f);
    float restingY = groundY + LEG_LENGTH;
    if (wet) restingY = fmaxf(restingY, waterY - 0.9f + LEG_LENGTH);
    bool airborne = g_jumping;

    // A press shortly before landing is remembered and used on touchdown.
    if (down & KEY_A) g_jumpBuffer = JUMP_BUFFER;
    else if (g_jumpBuffer > 0.0f) g_jumpBuffer = fmaxf(0.0f, g_jumpBuffer - dt);
    if (!g_jumping && g_jumpBuffer > 0.0f) {
        g_jumping = true;
        g_jumpCut = false;
        g_jumpSpeed = wet ? WATER_JUMP_SPEED : JUMP_SPEED;
        g_jumpBuffer = 0.0f;
    }

    g_waterState.waterImpact = false;
    if (g_jumping) {
        // Releasing A during the rise cuts upward speed for a short hop.
        if (!(held & KEY_A) && !g_jumpCut && g_jumpSpeed > 0.0f) {
            g_jumpSpeed *= 0.5f;
            g_jumpCut = true;
        }
        g_jumpSpeed -= GRAVITY * dt;
        g_pos[1] += g_jumpSpeed * dt;
        // Check feet, not hips. Continue sinking to the buoyant rest height
        // after impact, without generating a second splash.
        bool touching = wet && g_pos[1] - LEG_LENGTH <= waterY;
        g_waterState.waterImpact = touching && !g_inWater && g_jumpSpeed < -1.0f;
        g_inWater = touching;
        if (g_pos[1] <= restingY && g_jumpSpeed < 0.0f)
            g_jumping = false;
    }
    if (!g_jumping) {
        g_pos[1] = restingY;
        g_inWater = wet;
    }

    g_waterState.position[0] = g_pos[0];
    g_waterState.position[1] = g_pos[1];
    g_waterState.position[2] = g_pos[2];
    g_waterState.velocity[0] = (g_pos[0] - oldX) * invDt;
    g_waterState.velocity[1] = (g_pos[1] - oldY) * invDt;
    g_waterState.velocity[2] = (g_pos[2] - oldZ) * invDt;
    g_waterState.inWater = g_inWater;
    Water_SetCharacterState(&g_waterState);

    // Animation + skinning
    float previousSwing = cosf(g_walkPhase);
    updateAnimation(deltaTime, moveSpeed);
    if (!g_jumping && !g_inWater) {
        if (airborne) {
            Footprints_Step(g_pos[0], g_pos[2], g_facing, -1, 0);
            Footprints_Step(g_pos[0], g_pos[2], g_facing, 1, 0);
        } else if (previousSwing * cosf(g_walkPhase) < 0 &&
                   (g_pos[0] != oldX || g_pos[2] != oldZ)) {
            Footprints_Step(g_pos[0], g_pos[2], g_facing,
                            previousSwing > 0 ? 1 : -1, 0.27f*g_moveAmount);
        }
    }
    computeBoneMatrices();
    skinVertices();
}

void Character_RenderCaster(void)
{
    Shadow_DrawCaster(g_vboData, sizeof(CharacterVertex), g_vertCount);
}

void Character_Render(void)
{
    bool lit = litCharacter();
    shaderProgram_s* program = lit ? &g_litProgram : &g_colorProgram;
    if (!program->vertexShader) return;
    C3D_BindProgram(program);

    // Configure global attribute state. The uniform tint/rim fallback uses the
    // simpler pos+color shader and skips the normal stream entirely.
    C3D_AttrInfo* attrInfo = C3D_GetAttrInfo();
    AttrInfo_Init(attrInfo);
    AttrInfo_AddLoader(attrInfo, 0, GPU_FLOAT, 3); // v0 = position
    AttrInfo_AddLoader(attrInfo, 1, GPU_FLOAT, 3); // v1 = color
    if (lit) AttrInfo_AddLoader(attrInfo, 2, GPU_FLOAT, 3);

    C3D_BufInfo* bufInfo = C3D_GetBufInfo();
    BufInfo_Init(bufInfo);
    BufInfo_Add(bufInfo, g_vboData, sizeof(CharacterVertex), 2, 0x10);
    if (lit) BufInfo_Add(bufInfo, g_normals, sizeof(*g_normals), 1, 0x2);

    // TEV: vertex color passthrough (reset all stages)
    for (int s = 0; s < 6; s++) {
        C3D_TexEnv* env = C3D_GetTexEnv(s);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    }
    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env0, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Both, GPU_REPLACE);

    // Vertices are already in world space (CPU skinning)
    C3D_LightEnvBind(NULL);
    if (lit) {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLit_projection, Camera_GetProjMatrix());
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLit_view, Camera_GetViewMatrix());
        Shadow_Receive(uLit_lightUV);
        Clouds_Receive(uLit_cloud, 3);
    } else {
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uColor_projection, Camera_GetProjMatrix());
        C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uColor_view, Camera_GetViewMatrix());
        Shadow_Receive(uColor_lightUV);
        Clouds_Receive(uColor_cloud, 3);
    }
    Campfire_LightCharacter(g_pos, lit);

    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
    C3D_CullFace(GPU_CULL_NONE);

    C3D_DrawArrays(GPU_TRIANGLES, 0, g_vertCount);
    C3D_LightEnvBind(NULL);
}

void Character_Destroy(void)
{
    free(faceNormal);
    if (g_normals) { linearFree(g_normals); g_normals=NULL; }
    if (g_bindVerts) { free(g_bindVerts); g_bindVerts = NULL; }
    if (g_vboData)   { linearFree(g_vboData); g_vboData = NULL; }
    if (g_litProgram.vertexShader) shaderProgramFree(&g_litProgram);
    if (g_colorProgram.vertexShader) shaderProgramFree(&g_colorProgram);
    if (g_litDvlb) { DVLB_Free(g_litDvlb); g_litDvlb = NULL; }
    if (g_colorDvlb) { DVLB_Free(g_colorDvlb); g_colorDvlb = NULL; }
}

const float* Character_GetPosition(void)
{
    return g_pos;
}
