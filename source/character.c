#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "character.h"
#include "water.h"
#include "shadow.h"
#include "footprints.h"
#include "clouds.h"

static int uLoc_lightUV;
static int uLoc_cloud;
#include "camera.h"
#include "scene.h"

//---------------------------------------------------------------------------------
// Animated stickman with skeletal animation (CPU skinning).
// Body parts are boxes in bind pose; each frame bone matrices are computed
// procedurally (walk cycle), vertices are transformed on CPU and uploaded
// to a dynamic VBO. Single draw call using the sky shader (pos + color).
//---------------------------------------------------------------------------------

typedef struct {
    float pos[3];
    float color[3];
} StickVertex;

//--- Bone definitions -----------------------------------------------------------
// Each bone: local offset from parent, size of the box, color, parent index

typedef struct {
    float offset[3];   // offset from parent joint (bind pose)
    float size[3];     // box dimensions
    float color[3];    // RGB
    int   parent;      // parent bone index (-1 = root)
    float pivot[3];    // rotation pivot within the box (0..1 per axis)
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

// Stickman proportions (meters) - widened for visibility on 400x240 screen
#define TORSO_W   0.28f
#define TORSO_H   0.55f
#define TORSO_D   0.22f
#define LIMB_W    0.16f
#define UARM_L    0.28f
#define LARM_L    0.26f
#define ULEG_L    0.42f
#define LLEG_L    0.40f
#define HEAD_S    0.38f

static const Bone g_bones[BONE_COUNT] = {
    // offset from parent,     size,                    color,                  parent,      pivot
    [BONE_ROOT]     = {{0,0,0},          {0.01f,0.01f,0.01f}, {0,0,0},               -1,            {0,0,0}},
    [BONE_TORSO]    = {{0,0,0},          {TORSO_W,TORSO_H,TORSO_D}, {0.95f,0.55f,0.15f}, BONE_ROOT,  {0.5f,0.0f,0.5f}},
    [BONE_HEAD]     = {{0,TORSO_H+0.04f,0}, {HEAD_S,HEAD_S,HEAD_S},  {0.95f,0.75f,0.55f}, BONE_TORSO, {0.5f,0.0f,0.5f}},
    [BONE_ARM_L_UP] = {{-0.20f,TORSO_H-0.05f,0}, {LIMB_W,UARM_L,LIMB_W}, {0.95f,0.55f,0.15f}, BONE_TORSO, {0.5f,1.0f,0.5f}},
    [BONE_ARM_L_LO] = {{0,-UARM_L,0},    {LIMB_W,LARM_L,LIMB_W}, {0.95f,0.55f,0.15f}, BONE_ARM_L_UP,{0.5f,1.0f,0.5f}},
    [BONE_ARM_R_UP] = {{ 0.20f,TORSO_H-0.05f,0}, {LIMB_W,UARM_L,LIMB_W}, {0.95f,0.55f,0.15f}, BONE_TORSO, {0.5f,1.0f,0.5f}},
    [BONE_ARM_R_LO] = {{0,-UARM_L,0},    {LIMB_W,LARM_L,LIMB_W}, {0.95f,0.55f,0.15f}, BONE_ARM_R_UP,{0.5f,1.0f,0.5f}},
    [BONE_LEG_L_UP] = {{-0.12f,0,0},     {LIMB_W,ULEG_L,LIMB_W}, {0.15f,0.25f,0.65f}, BONE_ROOT,  {0.5f,1.0f,0.5f}},
    [BONE_LEG_L_LO] = {{0,-ULEG_L,0},    {LIMB_W,LLEG_L,LIMB_W}, {0.15f,0.25f,0.65f}, BONE_LEG_L_UP,{0.5f,1.0f,0.5f}},
    [BONE_LEG_R_UP] = {{ 0.12f,0,0},     {LIMB_W,ULEG_L,LIMB_W}, {0.15f,0.25f,0.65f}, BONE_ROOT,  {0.5f,1.0f,0.5f}},
    [BONE_LEG_R_LO] = {{0,-ULEG_L,0},    {LIMB_W,LLEG_L,LIMB_W}, {0.15f,0.25f,0.65f}, BONE_LEG_R_UP,{0.5f,1.0f,0.5f}},
};

#define VERTS_PER_BOX 36
#define TOTAL_VERTS   (BONE_COUNT * VERTS_PER_BOX)

//--- State ----------------------------------------------------------------------

static StickVertex* g_bindVerts  = NULL;  // bind pose vertices (CPU)
static StickVertex* g_poseVerts  = NULL;  // posed vertices (CPU, written each frame)
static void*        g_vboData    = NULL;  // linearAlloc'd dynamic VBO
static int          g_vertCount  = 0;

static DVLB_s*         g_dvlb = NULL;
static shaderProgram_s g_program;
static int uLoc_projection = -1;
static int uLoc_view = -1;

#include "sky_shbin.h"

// Character state
static float g_pos[3]     = { 0.0f, 1.32f, 10.0f };  // 0.5 (ground) + 0.82 (leg length)
static float g_facing     = 0.0f;    // yaw
static float g_walkPhase  = 0.0f;
static float g_moveAmount = 0.0f;    // 0=idle, 1=full walk (smoothed)
static bool  g_inWater    = false;
static bool  g_jumping;
static float g_jumpSpeed;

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

// Append a box centered at (cx,cy,cz) with size (sx,sy,sz) and color
static int addBox(StickVertex* verts, int v,
                  float cx, float cy, float cz,
                  float sx, float sy, float sz,
                  float r, float g, float b)
{
    float hx = sx*0.5f, hy = sy*0.5f, hz = sz*0.5f;
    float x0 = cx-hx, x1 = cx+hx;
    float y0 = cy-hy, y1 = cy+hy;
    float z0 = cz-hz, z1 = cz+hz;

    const float faces[6][4][3] = {
        {{x1,y0,z0},{x1,y1,z0},{x1,y1,z1},{x1,y0,z1}}, // +X
        {{x0,y0,z1},{x0,y1,z1},{x0,y1,z0},{x0,y0,z0}}, // -X
        {{x0,y1,z0},{x0,y1,z1},{x1,y1,z1},{x1,y1,z0}}, // +Y
        {{x0,y0,z1},{x0,y0,z0},{x1,y0,z0},{x1,y0,z1}}, // -Y
        {{x0,y0,z1},{x1,y0,z1},{x1,y1,z1},{x0,y1,z1}}, // +Z
        {{x1,y0,z0},{x0,y0,z0},{x0,y1,z0},{x1,y1,z0}}, // -Z
    };
    const float shade[6] = {0.85f, 0.70f, 1.0f, 0.55f, 0.90f, 0.75f};
    static const int triIdx[6] = {0,1,2, 0,2,3};

    for (int f = 0; f < 6; f++) {
        for (int t = 0; t < 6; t++) {
            const float* p = faces[f][triIdx[t]];
            verts[v].pos[0] = p[0];
            verts[v].pos[1] = p[1];
            verts[v].pos[2] = p[2];
            verts[v].color[0] = r * shade[f];
            verts[v].color[1] = g * shade[f];
            verts[v].color[2] = b * shade[f];
            v++;
        }
    }
    return v;
}

// Build bind-pose vertices for each bone.
// Each bone's box is built in the bone's LOCAL space (pivot at origin),
// so that applying the bone's world matrix poses it correctly.
static void buildBindPose(void)
{
    g_vertCount = 0;

    for (int b = 0; b < BONE_COUNT; b++) {
        const Bone* bone = &g_bones[b];
        if (b == BONE_ROOT) {
            // Root has no geometry; emit degenerate box (invisible)
            for (int i = 0; i < VERTS_PER_BOX; i++) {
                g_bindVerts[g_vertCount].pos[0] = 0;
                g_bindVerts[g_vertCount].pos[1] = 0;
                g_bindVerts[g_vertCount].pos[2] = 0;
                g_bindVerts[g_vertCount].color[0] = 0;
                g_bindVerts[g_vertCount].color[1] = 0;
                g_bindVerts[g_vertCount].color[2] = 0;
                g_vertCount++;
            }
            continue;
        }

        // Box center in bone-local space.
        // The pivot is at (pivot.x, pivot.y, pivot.z) within the box [0..1].
        // We want the pivot at local origin, so center = size*(0.5 - pivot).
        float cx = bone->size[0] * (0.5f - bone->pivot[0]);
        float cy = bone->size[1] * (0.5f - bone->pivot[1]);
        float cz = bone->size[2] * (0.5f - bone->pivot[2]);

        int start = g_vertCount;
        g_vertCount = addBox(g_bindVerts, g_vertCount,
            cx, cy, cz,
            bone->size[0], bone->size[1], bone->size[2],
            bone->color[0], bone->color[1], bone->color[2]);
        (void)start;
    }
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
    // Smooth walk blend
    float target = (moveSpeed > 0.01f) ? 1.0f : 0.0f;
    g_moveAmount += (target - g_moveAmount) * fminf(deltaTime * 8.0f, 1.0f);

    if (moveSpeed > 0.01f)
        g_walkPhase += deltaTime * (6.0f + moveSpeed * 2.0f);

    float phase = g_walkPhase;
    float walk = g_moveAmount;
    float idle = 1.0f - walk;

    // Breathing idle motion
    float breath = sinf(phase * 0.3f) * 0.02f * idle;

    // Reset all rotations
    memset(g_boneRot, 0, sizeof(g_boneRot));

    // Torso: slight lean forward when walking + breathing
    g_boneRot[BONE_TORSO][0] = 0.08f * walk + breath;

    // Head: counter-rotate slightly to look forward
    g_boneRot[BONE_HEAD][0] = -0.05f * walk;

    // Walk cycle: legs swing opposite, arms swing opposite to legs
    float swing = sinf(phase);
    float swing2 = sinf(phase + (float)M_PI);

    // Left leg forward when right arm forward
    g_boneRot[BONE_LEG_L_UP][0] = swing * 0.55f * walk;
    g_boneRot[BONE_LEG_R_UP][0] = swing2 * 0.55f * walk;

    // Knee bend: only bends backward (negative X rotation)
    float kneeL = fmaxf(0.0f, -sinf(phase - 0.5f)) * 0.7f * walk;
    float kneeR = fmaxf(0.0f, -sinf(phase + (float)M_PI - 0.5f)) * 0.7f * walk;
    g_boneRot[BONE_LEG_L_LO][0] = -kneeL;
    g_boneRot[BONE_LEG_R_LO][0] = -kneeR;

    // Arms swing opposite to legs
    g_boneRot[BONE_ARM_L_UP][0] = swing2 * 0.45f * walk;
    g_boneRot[BONE_ARM_R_UP][0] = swing * 0.45f * walk;

    // Elbow slight bend
    g_boneRot[BONE_ARM_L_LO][0] = -0.2f - 0.15f * walk;
    g_boneRot[BONE_ARM_R_LO][0] = -0.2f - 0.15f * walk;

    // Arms out to sides slightly (Z rotation) for natural pose
    g_boneRot[BONE_ARM_L_UP][2] = 0.12f;
    g_boneRot[BONE_ARM_R_UP][2] = -0.12f;

    // Idle: arms hang with slight sway
    g_boneRot[BONE_ARM_L_UP][0] += sinf(phase * 0.5f) * 0.03f * idle;
    g_boneRot[BONE_ARM_R_UP][0] += sinf(phase * 0.5f + 1.0f) * 0.03f * idle;
}

//--- Skinning -------------------------------------------------------------------

static void skinVertices(void)
{
    for (int b = 0; b < BONE_COUNT; b++) {
        const float* mat = g_boneMat[b];
        int base = b * VERTS_PER_BOX;

        for (int i = 0; i < VERTS_PER_BOX; i++) {
            int idx = base + i;
            float out[3];
            matTransformPoint(mat, g_bindVerts[idx].pos, out);
            g_poseVerts[idx].pos[0] = out[0];
            g_poseVerts[idx].pos[1] = out[1];
            g_poseVerts[idx].pos[2] = out[2];
            g_poseVerts[idx].color[0] = g_bindVerts[idx].color[0];
            g_poseVerts[idx].color[1] = g_bindVerts[idx].color[1];
            g_poseVerts[idx].color[2] = g_bindVerts[idx].color[2];
        }
    }

    // Upload to VBO and flush cache so GPU sees the data
    memcpy(g_vboData, g_poseVerts, g_vertCount * sizeof(StickVertex));
    GSPGPU_FlushDataCache((u32*)g_vboData, g_vertCount * sizeof(StickVertex));
}

//--- Public API -----------------------------------------------------------------

void Character_Init(void)
{
    g_bindVerts = (StickVertex*)malloc(TOTAL_VERTS * sizeof(StickVertex));
    g_poseVerts = (StickVertex*)malloc(TOTAL_VERTS * sizeof(StickVertex));

    buildBindPose();

    g_vboData = linearAlloc(g_vertCount * sizeof(StickVertex));
    memcpy(g_vboData, g_bindVerts, g_vertCount * sizeof(StickVertex));
    GSPGPU_FlushDataCache((u32*)g_vboData, g_vertCount * sizeof(StickVertex));

    g_dvlb = DVLB_ParseFile((u32*)sky_shbin, (u32)sky_shbin_size);
    shaderProgramInit(&g_program);
    shaderProgramSetVsh(&g_program, &g_dvlb->DVLE[0]);
    C3D_BindProgram(&g_program);
    uLoc_projection = shaderInstanceGetUniformLocation(g_program.vertexShader, "projection");
    uLoc_view = shaderInstanceGetUniformLocation(g_program.vertexShader, "view");
    uLoc_lightUV = shaderInstanceGetUniformLocation(g_program.vertexShader, "lightUV");
    uLoc_cloud = shaderInstanceGetUniformLocation(g_program.vertexShader, "cloudUV");

    memset(g_boneRot, 0, sizeof(g_boneRot));
    memset(&g_waterState, 0, sizeof(g_waterState));
    g_inWater = g_jumping = false;
}

void Character_Update(float deltaTime)
{
    const float oldX = g_pos[0];
    const float oldY = g_pos[1];
    const float oldZ = g_pos[2];
    const float invDt = 1.0f / fmaxf(deltaTime, 0.0001f);

    circlePosition cpos;
    hidCircleRead(&cpos);
    float dx = (float)cpos.dx / 156.0f;
    float dy = (float)cpos.dy / 156.0f;

    // Deadzone
    if (fabsf(dx) < 0.15f) dx = 0.0f;
    if (fabsf(dy) < 0.15f) dy = 0.0f;

    float speed = 3.5f * deltaTime;
    float moveX = dx * speed;
    float moveZ = -dy * speed;
    float moveSpeed = sqrtf(moveX*moveX + moveZ*moveZ) / (deltaTime + 0.0001f);

    // Character automatically faces movement direction (world-aligned movement)
    if (moveSpeed > 0.01f) {
        float targetFacing = atan2f(moveX, moveZ);
        float diff = targetFacing - g_facing;
        while (diff >  (float)M_PI) diff -= 2.0f * (float)M_PI;
        while (diff < -(float)M_PI) diff += 2.0f * (float)M_PI;
        g_facing += diff * fminf(deltaTime * 10.0f, 1.0f);
    }

    // Apply movement in world space
    g_pos[0] += moveX;
    g_pos[2] += moveZ;

    // Clamp to scene
    if (g_pos[0] < -25.0f) g_pos[0] = -25.0f;
    if (g_pos[0] >  25.0f) g_pos[0] =  25.0f;
    if (g_pos[2] < -25.0f) g_pos[2] = -25.0f;
    if (g_pos[2] >  25.0f) g_pos[2] =  25.0f;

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
    if (!g_jumping && (hidKeysDown() & KEY_A)) {
        g_jumping = true;
        g_jumpSpeed = 5.9f;
    }

    g_waterState.waterImpact = false;
    if (g_jumping) {
        g_jumpSpeed -= 11.5f * deltaTime;
        g_pos[1] += g_jumpSpeed * deltaTime;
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
    Shadow_DrawCaster(g_vboData, sizeof(StickVertex), g_vertCount);
}

void Character_Render(void)
{
    C3D_BindProgram(&g_program);

    // Configure global attribute state
    C3D_AttrInfo* attrInfo = C3D_GetAttrInfo();
    AttrInfo_Init(attrInfo);
    AttrInfo_AddLoader(attrInfo, 0, GPU_FLOAT, 3); // v0 = position
    AttrInfo_AddLoader(attrInfo, 1, GPU_FLOAT, 3); // v1 = color

    C3D_BufInfo* bufInfo = C3D_GetBufInfo();
    BufInfo_Init(bufInfo);
    BufInfo_Add(bufInfo, g_vboData, sizeof(StickVertex), 2, 0x10);

    // TEV: vertex color passthrough (reset all stages)
    for (int s = 0; s < 5; s++) {
        C3D_TexEnv* env = C3D_GetTexEnv(s);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    }
    C3D_TexEnv* env0 = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env0, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
    C3D_TexEnvFunc(env0, C3D_Both, GPU_REPLACE);

    // Vertices are already in world space (CPU skinning)
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_projection, Camera_GetProjMatrix());
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, uLoc_view, Camera_GetViewMatrix());
    Shadow_Receive(uLoc_lightUV);
    Clouds_Receive(uLoc_cloud, 3);

    C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
    C3D_CullFace(GPU_CULL_NONE); // boxes have mixed winding; disable culling

    C3D_DrawArrays(GPU_TRIANGLES, 0, g_vertCount);
    C3D_LightEnvBind(NULL);
}

void Character_Destroy(void)
{
    if (g_bindVerts) { free(g_bindVerts); g_bindVerts = NULL; }
    if (g_poseVerts) { free(g_poseVerts); g_poseVerts = NULL; }
    if (g_vboData)   { linearFree(g_vboData); g_vboData = NULL; }
    shaderProgramFree(&g_program);
    if (g_dvlb) { DVLB_Free(g_dvlb); g_dvlb = NULL; }
}

const float* Character_GetPosition(void)
{
    return g_pos;
}
