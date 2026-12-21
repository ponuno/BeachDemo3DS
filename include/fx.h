#pragma once

typedef struct {
    float pos[3];
    float color[4];
    float uv[2];
} FXVertex;

// World-space textured triangles; program owned by WaterFX.
void FX_Bind(FXVertex* vertices);
void FX_BindScreen(FXVertex* vertices);
void FX_Glow(float x,float y,float z,float radius,float red,float green,float blue);
