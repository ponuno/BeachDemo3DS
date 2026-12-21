#include <3ds.h>
#include <citro3d.h>
#include <string.h>
#include <math.h>
#include "camera.h"
#include "character.h"

// Third-person follow camera. Position follows the character (smooth lerp),
// but rotation is controlled ONLY by the C-stick (right nub, New3DS).
//   Left stick   -> moves character (camera follows position automatically)
//   C-stick X    -> orbit yaw
//   C-stick Y    -> orbit pitch
//   L / R        -> zoom distance
// View matrix is built with citro3d primitives (Mtx_Translate/Mtx_Rotate),
// matching the pattern from devkitPro textured_cube example.

static float g_camYaw   = 0.0f;
static float g_camPitch = 0.22f;
static float g_camDist  = 8.0f;

static float g_camPos[3];
static float g_camTarget[3];

static C3D_Mtx g_proj;
static C3D_Mtx g_view;
static C3D_Mtx g_skyView;
static C3D_Mtx g_reflectView;
static C3D_Mtx g_reflectSkyView;

static bool g_reflectionMode = false;

static float g_followPos[3] = { 0.0f, 1.32f, 10.0f };

void Camera_Init(void)
{
    g_camYaw   = 0.0f;
    g_camPitch = 0.22f;
    g_camDist  = 8.0f;
    g_reflectionMode = false;

    const float* charPos = Character_GetPosition();
    g_followPos[0] = charPos[0];
    g_followPos[1] = charPos[1];
    g_followPos[2] = charPos[2];

    Mtx_PerspTilt(&g_proj, C3D_AngleFromDegrees(55.0f), C3D_AspectRatioTop,
                  0.1f, 300.0f, false);
}

// Build view matrix from camera position and target using citro3d primitives.
// VERIFIED WORKING via patched textured_cube example.
// Formula: yaw = atan2(fwd.x, -fwd.z), pitch = -atan2(fwd.y, sqrt(fwd.x²+fwd.z²))
// Order: RotateX -> RotateY -> Translate (rightmost applied first to vertex:
//        T(-eye) first, then Ry(yaw), then Rx(pitch))
static void buildViewMatrix(C3D_Mtx* out, const float* eye, const float* target)
{
    float fwd[3] = { target[0]-eye[0], target[1]-eye[1], target[2]-eye[2] };
    float len = sqrtf(fwd[0]*fwd[0] + fwd[1]*fwd[1] + fwd[2]*fwd[2]);
    if (len < 0.0001f) len = 1.0f;
    fwd[0] /= len; fwd[1] /= len; fwd[2] /= len;

    float yaw   = atan2f(fwd[0], -fwd[2]);
    float pitch = -atan2f(fwd[1], sqrtf(fwd[0]*fwd[0]+fwd[2]*fwd[2]));

    Mtx_Identity(out);
    Mtx_RotateX(out, pitch, true);
    Mtx_RotateY(out, yaw, true);
    Mtx_Translate(out, -eye[0], -eye[1], -eye[2], true);
}

void Camera_Update(float deltaTime)
{
    u32 kHeld = hidKeysHeld();

    //--- C-stick (right nub) orbit control ---
    circlePosition cstick;
    hidCstickRead(&cstick);
    float cx = (float)cstick.dx / 156.0f;
    float cy = (float)cstick.dy / 156.0f;

    // Rescale from the dead zone so a slight nudge starts a slow orbit.
    float length = sqrtf(cx*cx + cy*cy);
    float scale = length > 0.15f ? (fminf(length,1.0f)-0.15f)/(0.85f*length) : 0;
    cx *= scale;
    cy *= scale;

    g_camYaw   -= cx * 2.2f * deltaTime;
    g_camPitch += cy * 1.4f * deltaTime;

    if (g_camPitch < 0.05f) g_camPitch = 0.05f;
    if (g_camPitch > 1.35f) g_camPitch = 1.35f;

    //--- L/R zoom ---
    if (kHeld & KEY_L) g_camDist -= 5.0f * deltaTime;
    if (kHeld & KEY_R) g_camDist += 5.0f * deltaTime;
    if (g_camDist < 2.5f)  g_camDist = 2.5f;
    if (g_camDist > 20.0f) g_camDist = 20.0f;

    //--- Follow character position (smooth lerp) ---
    const float* charPos = Character_GetPosition();
    float followLerp = fminf(deltaTime * 5.0f, 1.0f);
    g_followPos[0] += (charPos[0] - g_followPos[0]) * followLerp;
    g_followPos[1] += (charPos[1] - g_followPos[1]) * followLerp;
    g_followPos[2] += (charPos[2] - g_followPos[2]) * followLerp;

    g_camTarget[0] = g_followPos[0];
    g_camTarget[1] = g_followPos[1] + 0.5f;
    g_camTarget[2] = g_followPos[2];

    float horizDist = g_camDist * cosf(g_camPitch);
    g_camPos[0] = g_camTarget[0] + sinf(g_camYaw) * horizDist;
    g_camPos[1] = g_camTarget[1] + g_camDist * sinf(g_camPitch);
    g_camPos[2] = g_camTarget[2] + cosf(g_camYaw) * horizDist;

    if (g_camPos[1] < 0.8f) g_camPos[1] = 0.8f;

    buildViewMatrix(&g_view, g_camPos, g_camTarget);

    // Sky view: rotation only, no translation.
    // Sky vertices are centered at origin (relative to camera),
    // so they only need the rotational part of the view transform.
    {
        float origin[3] = { 0.0f, 0.0f, 0.0f };
        float skyTarget[3] = {
            g_camTarget[0] - g_camPos[0],
            g_camTarget[1] - g_camPos[1],
            g_camTarget[2] - g_camPos[2]
        };
        buildViewMatrix(&g_skyView, origin, skyTarget);
    }

    // True planar reflection across Y=0.
    //
    // Do not build this with lookAt(reflectedEye, reflectedTarget, +Y): that
    // produces a rotated camera, not a mirrored one, and flips the image at
    // the water plane.  With row-major matrices and column vectors:
    //     reflectView = view * mirrorY
    // so a point on Y=0 has exactly the same clip coordinates in both passes.
    // Culling is disabled for the scene, so the negative determinant is safe.
    {
        C3D_Mtx mirrorY;
        Mtx_Identity(&mirrorY);
        mirrorY.r[1].y = -1.0f;
        Mtx_Multiply(&g_reflectView, &g_view, &mirrorY);
        Mtx_Multiply(&g_reflectSkyView, &g_skyView, &mirrorY);
    }
}

void Camera_SetReflectionMode(bool enabled)
{
    g_reflectionMode = enabled;
}

float Camera_GetYaw(void)
{
    return g_camYaw;
}

const C3D_Mtx* Camera_GetViewMatrix(void)
{
    return g_reflectionMode ? &g_reflectView : &g_view;
}

const C3D_Mtx* Camera_GetSkyViewMatrix(void)
{
    return g_reflectionMode ? &g_reflectSkyView : &g_skyView;
}

// Reflection matrices are also needed OUTSIDE reflection mode (the water
// shader projects reflection UVs with the mirrored camera every frame).
const C3D_Mtx* Camera_GetReflectViewMatrix(void)
{
    return &g_reflectView;
}

const C3D_Mtx* Camera_GetProjMatrix(void)
{
    return &g_proj;
}

const float* Camera_GetPosition(void)
{
    return g_camPos;
}
