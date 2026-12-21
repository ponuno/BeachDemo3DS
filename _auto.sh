#!/bin/bash
# DEPRECATED — use _auto_wd.sh instead.
# This wrapper now delegates to the SAFE capture script (never kills foreign Azahar).
export DEVKITPRO="$HOME/dkp-root/opt/devkitpro"
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"

cd /mnt/c/WaterDemo
make 2>&1 | grep -E "error|Error|built" | head -10

if [ -f /mnt/c/WaterDemo/WaterDemo.3dsx ]; then
    powershell.exe -ExecutionPolicy Bypass -File 'C:\WaterDemo\capture_wd.ps1' 2>&1 | tail -5
fi
