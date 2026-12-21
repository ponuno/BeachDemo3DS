#ifndef SHADOW_H
#define SHADOW_H

#include <citro3d.h>

void Shadow_Init(void);
void Shadow_Render(void);
bool Shadow_IsEnabled(void);
void Shadow_Destroy(void);
void Shadow_DrawCaster(void* vbo, int stride, int count);
bool Shadow_Receive(int matrixLoc);
bool Shadow_BeginWater(int matrixLoc);
bool Shadow_CoversWater(float x0, float z0, float x1, float z1);

#endif
