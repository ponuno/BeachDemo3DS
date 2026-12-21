#!/bin/bash
export DEVKITPRO="$HOME/dkp-root/opt/devkitpro"
export DEVKITARM="$DEVKITPRO/devkitARM"
export PATH="$DEVKITPRO/tools/bin:$DEVKITARM/bin:$PATH"
cd /mnt/c/WaterDemo && make 2>&1 | tail -8
