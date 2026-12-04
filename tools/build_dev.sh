#!/bin/sh
# Builds the development runner (Linux host) from the generated code and the runtime:
#   tools/build_dev.sh <lifted dir> <object dir> [jobs]
# <lifted dir> comes from: lift64_pe witcher3.exe --emit-dir <lifted dir>
set -e
LIFTED=$1
OBJ=$2
JOBS=${3:-$(nproc)}
HERE=$(cd "$(dirname "$0")/.." && pwd)
CXX=${CXX:-clang++}
OPT=${OPT:--O1}
mkdir -p "$OBJ"
# generated code: one object per file, skipped when up to date
ls "$LIFTED"/lifted_*.cpp | xargs -P "$JOBS" -I{} sh -c '
	o="'"$OBJ"'/$(basename {}).o"
	[ "$o" -nt {} ] || '"$CXX"' -std=c++17 '"$OPT"' -w -I'"$HERE"'/runtime -c {} -o "$o"'
for f in core64 dispatch64 imports64 loader64 kernel32_64 sync64 files64 misc64 user32_64 main_dev; do
	$CXX -std=c++17 -O1 -g -Wall -Wno-unused-function -c "$HERE/runtime/$f.cpp" -o "$OBJ/rt_$f.o"
done
$CXX -fuse-ld=lld -o "$OBJ/w3run" "$OBJ"/lifted_*.o "$OBJ"/rt_*.o -lpthread -latomic 2>/dev/null || \
$CXX -o "$OBJ/w3run" "$OBJ"/lifted_*.o "$OBJ"/rt_*.o -lpthread -latomic
echo "built $OBJ/w3run"
