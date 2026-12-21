#ifndef CHARACTER_H
#define CHARACTER_H

#include <3ds/types.h>
#include <citro3d.h>

void Character_Init(void);
void Character_Update(float deltaTime);
void Character_Render(void);
void Character_RenderCaster(void);
void Character_Destroy(void);

const float* Character_GetPosition(void);

#endif // CHARACTER_H
