#!/bin/bash
# WaterDemo automated build + run + capture.
# SAFE: uses capture_wd.ps1 which never kills Azahar instances it didn't start.
export DEVKITPRO="$HOME/dkp-root/opt/devkitpro"
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"

cd /mnt/c/WaterDemo
make 2>&1 | grep -E "error|Error|built" | head -10

if [ -f /mnt/c/WaterDemo/WaterDemo.3dsx ]; then
    powershell.exe -ExecutionPolicy Bypass -File 'C:\WaterDemo\capture_wd.ps1' 2>&1 | tail -5
fi
