#pragma once

#include <3ds/types.h>

void Storm_Init(bool audio);
void Storm_Update(float dt, bool requested);
void Storm_DrawBolt(void);
void Storm_Destroy(void);
float Storm_Strength(void);
float Storm_Gust(void);
float Storm_Flash(void);
const float* Storm_Direction(void);
