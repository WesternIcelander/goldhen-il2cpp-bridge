#!/usr/bin/env bash
# Host test for bridge/hook.c, run inside the ps4-goldhen-build image (Linux, x86-64):
# hooks real prologues from the game's IL2CPP PRX in memory and checks the trampolines.
# Usage, from a project whose docker/build.sh mounts the PS4 folder at /work:
#   docker run --rm -v "<PS4 folder>:/work" ps4-goldhen-build bash /work/Shared/tests/host/run.sh [prx]
# The default PRX is Beat Saber CUSA12878 patch 2.04 (the function addresses in hook_test.c).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
prx="${1:-/work/GameDump/CUSA12878-patch0/Media/Modules/Il2cppUserAssemblies.prx}"
mkdir -p "$root/build"
clang -O1 -g -Wall -pthread -I"$here" -I"$root" -I"$GOLDHEN_SDK/include" -include "$here/log.h" \
    "$here/hook_test.c" "$root/bridge/hook.c" "$GOLDHEN_SDK/source/HDE64.c" -o "$root/build/hook_test"
"$root/build/hook_test" "$prx"
