#ifndef CAMERA_H
#define CAMERA_H

#include <3ds/types.h>
#include <citro3d.h>

void Camera_Init(void);
void Camera_Update(float deltaTime);
void Camera_SetReflectionMode(bool enabled);

const C3D_Mtx* Camera_GetViewMatrix(void);
const C3D_Mtx* Camera_GetSkyViewMatrix(void);
const C3D_Mtx* Camera_GetReflectViewMatrix(void);
const C3D_Mtx* Camera_GetProjMatrix(void);
const float*   Camera_GetPosition(void);
float          Camera_GetYaw(void);

#endif // CAMERA_H
