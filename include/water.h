#ifndef WATER_H
#define WATER_H

#include <3ds/types.h>
#include <citro3d.h>

typedef struct {
    float direction[2];
    float amplitude;
    float frequency;
    float speed;
    float phase;
} GerstnerWave;

typedef struct {
    float position[3];
    float velocity[3];  // world-space velocity, units/second
    bool   inWater;
    bool   waterImpact; // one frame: descending jump crosses the surface
} CharacterState;

bool  Water_Init(void);
void  Water_Update(float deltaTime);
void  Water_Render(void);
void  Water_SetReflectionSource(C3D_RenderTarget* target);
void  Water_ToggleOptical(void);
bool  Water_OpticalEnabled(void);
void  Water_Destroy(void);
void  Water_SetCharacterState(const CharacterState* state);
const CharacterState* Water_GetCharacterState(void);
float Water_GetHeight(float x, float z);
float Water_GetHeightAtDepth(float x, float z, float depth);

#endif // WATER_H
