#!/bin/sh
# Builds the development runner (Linux host) from the generated code and the runtime:
#   tools/build_dev.sh <object dir> <lifted dir> [<lifted dir>...]
# Each <lifted dir> comes from lift64_pe <module> --emit-dir <dir> (witcher3.exe, PhysX3Common_x64.dll).
# JOBS (default: nproc), CXX (default clang++), OPT (default -O1) from the environment.
set -e
OBJ=$1
shift
JOBS=${JOBS:-$(nproc)}
HERE=$(cd "$(dirname "$0")/.." && pwd)
CXX=${CXX:-clang++}
OPT=${OPT:--O1}
mkdir -p "$OBJ"
LIFTEDOBJS=""
for LIFTED in "$@"; do
	SUB="$OBJ/$(basename "$LIFTED")"
	mkdir -p "$SUB"
	# one object per generated file, rebuilt only when the file is newer (lift64_pe rewrites only changed files)
	ls "$LIFTED"/lifted_*.cpp | xargs -P "$JOBS" -I{} sh -c '
		o="'"$SUB"'/$(basename {}).o"
		[ "$o" -nt {} ] || '"$CXX"' -std=c++17 '"$OPT"' -w -I'"$HERE"'/runtime -c {} -o "$o"'
	LIFTEDOBJS="$LIFTEDOBJS $SUB/*.o"
done
for f in core64 dispatch64 imports64 loader64 kernel32_64 sync64 files64 misc64 user32_64 sse42 hostcall64 d3d11_64 wsi_sdl64 audio64 profile64 settings64 gpustage64 shaderdump64 dxbcfix64 terrain64 passes64 start64 main_dev; do
	$CXX -std=c++17 -O1 -g -Wall -Wno-unused-function -c "$HERE/runtime/$f.cpp" -o "$OBJ/rt_$f.o"
done
# shellcheck disable=SC2086
$CXX -o "$OBJ/w3run" $LIFTEDOBJS "$OBJ"/rt_*.o -lpthread -latomic -ldl -lSDL2
echo "built $OBJ/w3run"
