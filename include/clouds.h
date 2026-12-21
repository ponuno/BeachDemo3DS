#pragma once

void Clouds_Init(void);
bool Clouds_Enabled(void);
bool Clouds_UsingGas(void);
void Clouds_Update(float dt);
void Clouds_Accumulate(void);
void Clouds_Draw(void);
void Clouds_Receive(int location, int stage);
void Clouds_Destroy(void);
