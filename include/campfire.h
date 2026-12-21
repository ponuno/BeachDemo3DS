#pragma once

#include "scene.h"

#define FIRE_X (-2.45f)
#define FIRE_Z 11.65f

void Campfire_Init(const SceneVertex* terrain, const u16* indices, int count,
                   const SceneVertex* props, int propCount);
void Campfire_Update(float dt);
void Campfire_ProjectLegs(const SceneVertex* legs, int count);
void Campfire_Draw(bool reflection);
void Campfire_TogglePointLight(void);
bool Campfire_PointLightEnabled(void);
void Campfire_LightCharacter(const float* pos, bool hasNormals);
void Campfire_Destroy(void);
