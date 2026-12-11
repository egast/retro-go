#!/usr/bin/env bash
# Builds and runs the gpSP core test on the host (no device needed).
# Requires a C and a C++ compiler. The test program is built in tests/build/.
set -e
cd "$(dirname "$0")"

CORE=../components/gbsp-libretro
BUILD=build
CFLAGS="-O2 -w -DRETRO_GO -DROM_BUFFER_SIZE=8 -DOVERCLOCK_60FPS -Ihost -I$CORE -I$CORE/libretro/libretro-common/include"

mkdir -p "$BUILD"
python3 gen_test_rom.py "$BUILD/test.gba"

for src in $CORE/*.c test_host.c; do
    gcc -std=gnu11 $CFLAGS -c "$src" -o "$BUILD/$(basename "${src%.c}").o"
done
for src in $CORE/*.cpp; do
    g++ -std=gnu++17 -fno-exceptions -fno-rtti $CFLAGS -c "$src" -o "$BUILD/$(basename "${src%.cpp}").o"
done

g++ "$BUILD"/*.o -o "$BUILD/test_host"
"$BUILD/test_host" "$BUILD/test.gba"
