#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include "daycycle.h"
#include "rain.h"
#include "storm.h"

// Keep time in integer system ticks, independent of the animation timestep.
#define DAY_TICKS (300ULL * SYSCLOCK_ARM11)
#define HOUR_TICKS (DAY_TICKS / 24)

static u64 startTicks, offset;
static DayLight light;

static float smooth(float low, float high, float value)
{
    float t = fmaxf(0, fminf(1, (value-low)/(high-low)));
    return t*t*(3-2*t);
}

static float mix(float a, float b, float t)
{
    return a + (b-a)*t;
}

static u32 channel(float x)
{
    return (u32)(255.0f*x + 0.5f);
}

const DayLight* DayCycle_Get(void)
{
    return &light;
}

void DayCycle_Init(u64 ticks)
{
    startTicks = ticks;
    offset = 10 * HOUR_TICKS;
    DayCycle_Update(ticks, false);
}

void DayCycle_Update(u64 ticks, bool advanceHour)
{
    if (advanceHour) offset = (offset + HOUR_TICKS) % DAY_TICKS;
    u64 phase = (ticks - startTicks + offset) % DAY_TICKS;
    float angle = (float)phase * (2.0f * (float)M_PI / DAY_TICKS) - (float)M_PI*0.5f;
    float arc = sinf(angle);
    // Tilt the orbit toward the ocean. Neither light passes through the
    // zenith, where the shadow camera's up vector would become singular.
    float altitude = 0.72f * arc;
    bool night = altitude < 0;
    float sign = night ? -1 : 1;
    light.direction[0] = sign*cosf(angle);
    light.direction[1] = fabsf(altitude);
    light.direction[2] = -sign*0.693974f*arc;

    float day = smooth(-0.18f, 0.35f, altitude);
    float gold = smooth(-0.22f, 0.04f, altitude)*(1-smooth(0.04f, 0.44f, altitude));
    light.stars = 1-smooth(-0.32f, -0.07f, altitude);
    light.discVisibility = smooth(0, 0.065f, fabsf(altitude));
    // Fade to zero before switching sides of the sky at dawn and dusk.
    light.shadowStrength = smooth(0.055f, 0.26f, fabsf(altitude)) * (night ? 0.44f : 1);
    float glint = smooth(0.015f, 0.15f, fabsf(altitude));
    float cover = Rain_Cover();
    light.discVisibility *= 1-cover;
    light.stars *= 1-cover;
    light.shadowStrength *= 1-0.94f*cover;
    float storm = Storm_Strength(), flash = Storm_Flash();
    if (flash>0) {
        const float* strike = Storm_Direction();
        for (int c=0;c<3;++c) light.direction[c] = strike[c];
        light.shadowStrength = 0.98f*flash;
        light.discVisibility = 0;
    }

    static const float horizon[][3] = {{0.065f,0.115f,0.235f}, {0.55f,0.80f,0.98f}, {1,0.49f,0.25f}};
    static const float zenith[][3] = {{0.009f,0.016f,0.075f}, {0.10f,0.30f,0.75f}, {0.24f,0.14f,0.39f}};
    static const float tint[][3] = {{0.21f,0.32f,0.53f}, {1,1,1}, {1,0.64f,0.46f}};
    static const float disc[][3] = {{0.78f,0.89f,1}, {1,0.98f,0.82f}, {1,0.82f,0.48f}};
    static const float spec[][3] = {{0.19f,0.29f,0.46f}, {0.92f,0.84f,0.68f}, {1,0.46f,0.16f}};
    for (int c = 0; c < 3; ++c) {
        light.horizon[c] = mix(mix(horizon[0][c], horizon[1][c], day), horizon[2][c], gold);
        light.zenith[c] = mix(mix(zenith[0][c], zenith[1][c], day), zenith[2][c], gold);
        light.tint[c] = mix(mix(tint[0][c], tint[1][c], day), tint[2][c], gold);
        light.disc[c] = night ? disc[0][c] : mix(disc[1][c], disc[2][c], gold);
        light.specular[c] = glint*(night ? spec[0][c] : mix(spec[1][c], spec[2][c], gold));
        // Diffuse skylight survives under the cloud deck, including at night.
        float sky = mix(0.074f+0.038f*c,0.51f+0.061f*c,day);
        light.horizon[c] = mix(light.horizon[c],sky,cover);
        light.zenith[c] = mix(light.zenith[c],sky*0.49f,cover);
        light.tint[c] = mix(light.tint[c],mix(0.16f+0.085f*c,0.64f+0.076f*c,day),cover);
        light.specular[c] *= 1-0.85f*cover;
        float blue = 0.76f+0.115f*c;
        light.horizon[c] = mix(light.horizon[c]*(1-0.39f*storm),blue,flash);
        light.zenith[c] = mix(light.zenith[c]*(1-0.55f*storm),blue*0.68f,flash);
        light.tint[c] = mix(light.tint[c]*(1-0.32f*storm),0.87f+0.065f*c,flash);
        light.specular[c] = mix(light.specular[c],blue,flash);
    }
    light.clearColor = (channel(light.horizon[0]) << 24) | (channel(light.horizon[1]) << 16)
                     | (channel(light.horizon[2]) << 8) | 255;
}

// TEV constants are ABGR, unlike framebuffer clear colors.
static u32 tevColor(float r, float g, float b)
{
    return 0xff000000u | (channel(b)<<16) | (channel(g)<<8) | channel(r);
}

void DayCycle_TintStage(int stage)
{
    C3D_TexEnv* env = C3D_GetTexEnv(stage);
    C3D_TexEnvColor(env, tevColor(light.tint[0], light.tint[1], light.tint[2]));
    C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, 0);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
}

u32 DayCycle_ShadowColor(float red, float green, float blue)
{
    float s = light.shadowStrength;
    return tevColor(mix(1,red,s), mix(1,green,s), mix(1,blue,s));
}
