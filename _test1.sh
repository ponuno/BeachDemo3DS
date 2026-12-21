#!/bin/bash
export DEVKITPRO="$HOME/dkp-root/opt/devkitpro"
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"
rm -rf /tmp/tc3 && cp -r /tmp/tc2 /tmp/tc3
# Test: add C3D_BindProgram call inside sceneRender (like my code does)
python3 - << 'PYEOF'
p = '/tmp/tc3/source/main.c'
src = open(p).read()
old = '''static void sceneRender(void)
{
	// FIXED camera:'''
new = '''static void sceneRender(void)
{
	C3D_BindProgram(&program); // TEST: bind in render like my code
	// FIXED camera:'''
assert old in src
src = src.replace(old, new)
open(p,'w').write(src)
print("patched: bind in render")
PYEOF
cd /tmp/tc3 && make 2>&1 | tail -2
cp /tmp/tc3/tc3.3dsx /mnt/c/WaterDemo/test_bindinrender.3dsx 2>/dev/null && echo "OK test_bindinrender.3dsx"
