#ifndef WATERFX_H
#define WATERFX_H

#include <3ds/types.h>

bool WaterFX_Init(void);
void WaterFX_Update(float deltaTime);
void WaterFX_Render(void);
void WaterFX_Destroy(void);

#endif // WATERFX_H
