#!/bin/bash
export DEVKITPRO="$HOME/dkp-root/opt/devkitpro"
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"

# Recreate patched example from scratch
rm -rf /tmp/tc4 && cp -r "$DEVKITPRO/examples/3ds/graphics/gpu/textured_cube" /tmp/tc4

# Step 1: Replace the example's shader with MY sky shader
cp /mnt/c/WaterDemo/source/sky.v.pica /tmp/tc4/source/vshader.v.pica

# Step 2: Patch main.c to match my shader's uniforms and vertex format
python3 - << 'PYEOF'
p = '/tmp/tc4/source/main.c'
src = open(p).read()

# Change vertex format from {pos,texcoord,normal} to {pos,color}
old_vertex = 'typedef struct { float position[3]; float texcoord[2]; float normal[3]; } vertex;'
new_vertex = 'typedef struct { float position[3]; float color[3]; } vertex;'
assert old_vertex in src, "vertex typedef not found"
src = src.replace(old_vertex, new_vertex)

# Replace vertex_list with a simple colored triangle at z=-3 (in front of camera)
import re
# Find and replace the entire vertex_list definition
start = src.find('static const vertex vertex_list[] =')
end = src.find('};', start) + 2
new_list = '''static const vertex vertex_list[] =
{
	{ {-1.0f, -1.0f, -3.0f}, {1.0f, 0.0f, 0.0f} }, // red
	{ { 1.0f, -1.0f, -3.0f}, {0.0f, 1.0f, 0.0f} }, // green
	{ { 0.0f,  1.0f, -3.0f}, {0.0f, 0.0f, 1.0f} }, // blue
};'''
src = src[:start] + new_list + src[end:]

# Fix uniform names: modelView -> view, remove lighting uniforms
src = src.replace('uLoc_modelView', 'uLoc_view')
src = src.replace('"modelView"', '"view"')

# Remove lighting uniform lookups and sets
for line in ['uLoc_lightVec', 'uLoc_lightHalfVec', 'uLoc_lightClr', 'uLoc_material']:
    # Remove declaration lines
    src = re.sub(r'static int [^\n]*' + line + r'[^\n]*\n', '', src)
    # Remove lookup lines
    src = re.sub(r'[^\n]*' + line + r'\s*=\s*shaderInstanceGetUniformLocation[^\n]*\n', '', src)
    # Remove set lines
    src = re.sub(r'[^\n]*C3D_FVUnif(Set|Mtx4x4)[^\n]*' + line + r'[^\n]*\n', '', src)

# Remove material variable
src = re.sub(r'static C3D_Mtx material\s*=\s*\{[^}]*\}[^;]*;', '', src, flags=re.DOTALL)

# Fix attribute loaders: 3 attrs (pos,tex,norm) -> 2 attrs (pos,color)
old_attr = '''	AttrInfo_AddLoader(attrInfo, 0, GPU_FLOAT, 3); // v0=position
	AttrInfo_AddLoader(attrInfo, 1, GPU_FLOAT, 2); // v1=texcoord
	AttrInfo_AddLoader(attrInfo, 2, GPU_FLOAT, 3); // v2=normal'''
new_attr = '''	AttrInfo_AddLoader(attrInfo, 0, GPU_FLOAT, 3); // v0=position
	AttrInfo_AddLoader(attrInfo, 1, GPU_FLOAT, 3); // v1=color'''
assert old_attr in src, "attr loaders not found"
src = src.replace(old_attr, new_attr)

# Fix BufInfo: 3 attrs -> 2 attrs, mask 0x210 -> 0x10
src = src.replace('BufInfo_Add(bufInfo, vbo_data, sizeof(vertex), 3, 0x210);',
                  'BufInfo_Add(bufInfo, vbo_data, sizeof(vertex), 2, 0x10);')

# Fix modelView computation: use identity (triangle is already at z=-3 in "view space")
old_mv = re.search(r'\t// FIXED camera.*?\n(\t.*\n)*?\tMtx_Translate\(&modelView, 0\.0f, 1\.5f, 10\.0f, true\);', src, re.DOTALL)
# Since we recreated from original, the modelView code is the ORIGINAL example code
old_mv2 = '''	// Calculate the modelView matrix
	C3D_Mtx modelView;
	Mtx_Identity(&modelView);
	Mtx_Translate(&modelView, 0.0, 0.0, -2.0 + 0.5*sinf(angleX), true);
	Mtx_RotateX(&modelView, angleX, true);
	Mtx_RotateY(&modelView, angleY, true);

	// Rotate the cube each frame
	angleX += M_PI / 180;
	angleY += M_PI / 360;'''
new_mv2 = '''	// Identity modelView - triangle vertices are already in view space
	C3D_Mtx modelView;
	Mtx_Identity(&modelView);'''
assert old_mv2 in src, "modelView block not found"
src = src.replace(old_mv2, new_mv2)

# Remove texture loading (my shader has no texture)
src = re.sub(r'\t// Load the texture.*?\n(\t.*\n)*?\tC3D_TexBind\(0, &kitten_tex\);', '', src, flags=re.DOTALL)
src = re.sub(r'\tif \(!loadTextureFromMem.*?\n.*?\n.*?\n', '', src, flags=re.DOTALL)

# Fix TEV: my shader outputs vertex color, no texture
old_tev = '''	C3D_TexEnv* env = C3D_GetTexEnv(0);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);'''
new_tev = '''	C3D_TexEnv* env = C3D_GetTexEnv(0);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);'''
assert old_tev in src, "TEV block not found"
src = src.replace(old_tev, new_tev)

# Remove texture cleanup
src = re.sub(r'\t// Free the texture\n\tC3D_TexDelete\(&kitten_tex\);\n', '', src)

# Remove kitten_tex variable and loadTextureFromMem function
src = re.sub(r'static C3D_Tex kitten_tex;\n', '', src)
src = re.sub(r'// Helper function for loading a texture from memory.*?\n\}\n', '', src, flags=re.DOTALL)

# Remove tex3ds include and kitten_t3x include
src = src.replace('#include <tex3ds.h>\n', '')
src = re.sub(r'#include "kitten_t3x\.h"\n', '', src)

# Remove angleX/angleY variables (no longer used)
src = src.replace('static float angleX = 0.0, angleY = 0.0;\n', '')

open(p, 'w').write(src)
print("patched OK")
PYEOF

cd /tmp/tc4 && make 2>&1 | tail -5
cp /tmp/tc4/tc4.3dsx /mnt/c/WaterDemo/test_myshader.3dsx 2>/dev/null && echo "OK test_myshader.3dsx"
