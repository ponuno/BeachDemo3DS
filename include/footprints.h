#pragma once

void Footprints_Init(void);
void Footprints_Step(float x, float z, float facing, int side, float stride);
void Footprints_Render(float dt);
void Footprints_Destroy(void);
