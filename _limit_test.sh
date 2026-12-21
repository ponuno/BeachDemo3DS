#!/bin/bash
cd /tmp
N=${1:-1000}
{
  echo ".fvec projection[4]"
  echo ".out outpos position"
  echo ".alias inpos v0"
  echo ".proc main"
  echo " mov r0, inpos"
  for i in $(seq 1 $N); do echo " add r0, r0, r0"; done
  echo " mov outpos, r0"
  echo " end"
  echo ".end"
} > limit_test.v.pica
~/dkp-root/opt/devkitpro/tools/bin/picasso -o /tmp/limit_test.shbin limit_test.v.pica 2>&1 | head -5
echo "N=$N exit: $?"
ls -la /tmp/limit_test.shbin 2>/dev/null
