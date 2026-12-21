#pragma once

#include <3ds/types.h>

void SurfaceNoise_Init(void);
void SurfaceNoise_Toggle(void);
bool SurfaceNoise_Enabled(void);
bool SurfaceNoise_BindSand(void);
void SurfaceNoise_BindWater(float time);
void SurfaceNoise_End(void);
