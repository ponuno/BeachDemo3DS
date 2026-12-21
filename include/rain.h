#pragma once

#include <3ds/types.h>

void Rain_Init(void);
bool Rain_Requested(void);
bool Rain_StormRequested(void);
void Rain_Update(u64 ticks, bool toggle);
float Rain_Cover(void);
float Rain_Intensity(void);
float Rain_Wetness(void);
void Rain_Fog(bool enabled);
void Rain_Render(void);
void Rain_Destroy(void);
