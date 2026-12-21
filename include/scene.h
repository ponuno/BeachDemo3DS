#ifndef SCENE_H
#define SCENE_H

#include <3ds/types.h>

typedef struct {
    float pos[3];
    float color[3];
} SceneVertex;

void Scene_Init(void);
void Scene_InitCampfire(void);
void Scene_Update(float deltaTime);
bool Scene_DetailsEnabled(void);
bool Scene_PuddlesEnabled(void);
void Scene_Render(void);
void Scene_RenderCasters(void);
void Scene_RenderReflection(void);
void Scene_Destroy(void);

// Terrain height at world (x, z) — shared with water system for depth attribute.
float Scene_TerrainHeight(float x, float z);
float Scene_MeshHeight(float x, float z);
float Scene_UmbrellaHeight(float x, float z);
#define PALM_COUNT 6
const float* Scene_PalmCrown(int index);

#endif // SCENE_H
