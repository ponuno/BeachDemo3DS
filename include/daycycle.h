#ifndef DAYCYCLE_H
#define DAYCYCLE_H

#include <3ds/types.h>

typedef struct {
    float direction[3]; // toward the sun by day, moon by night
    float horizon[3], zenith[3], tint[3], disc[3], specular[3];
    float discVisibility, shadowStrength, stars;
    u32 clearColor; // RGBA for framebuffer clears
} DayLight;

const DayLight* DayCycle_Get(void);
void DayCycle_Init(u64 ticks);
void DayCycle_Update(u64 ticks, bool advanceHour);
void DayCycle_TintStage(int stage);
u32 DayCycle_ShadowColor(float red, float green, float blue);

#endif
