#pragma once

#include "scene.h"
#include <citro3d.h>

void Sand_Init(const SceneVertex* terrain, int side);
bool Sand_Bind(float wetness, bool puddles);
bool Sand_HasPuddle(float x, float z);
void Sand_CaptureReflection(const C3D_RenderTarget* target);
void Sand_DrawReflections(float wetness, u16* indices, int count);
void Sand_DrawDetail(float wetness, u16* indices, int count);
void Sand_Destroy(void);
