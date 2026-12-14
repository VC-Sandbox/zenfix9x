#!/bin/sh
# Build into build/:
#   ZENFIX9X.EXE   the patcher (Win32 console, PE subsystem 4.0, i586 without SSE/MMX, imports KERNEL32 only)
#   THUNKTST.EXE  the crash reproducer used for all tests (plain Win32)
#   z2hosttest    build-machine tool: runs the same patch code on a KERNEL32.DLL copy and prints the plan
# Needs i686-w64-mingw32-gcc (mingw-w64) and a host gcc.
set -e
cd "$(dirname "$0")"
mkdir -p build
i686-w64-mingw32-gcc -Os -march=i586 -mno-sse -mno-mmx -fno-builtin -fno-stack-protector -nostdlib -Wall \
  -Wl,--subsystem,console:4.0 -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
  -Wl,--disable-dynamicbase -Wl,--disable-nxcompat -e _start \
  -o build/ZENFIX9X.EXE src/zenfix9x.c src/z2core.c -lkernel32
if i686-w64-mingw32-objdump -d build/ZENFIX9X.EXE | grep -qE 'xmm|mm[0-7]'; then echo "SSE/MMX found" >&2; exit 1; fi
i686-w64-mingw32-objdump -p build/ZENFIX9X.EXE | grep "DLL Name"
i686-w64-mingw32-gcc -O1 -march=i686 -mno-sse -D__USE_MINGW_ANSI_STDIO=0 -Wall -std=gnu99 -fno-stack-protector \
  -fno-asynchronous-unwind-tables -Wl,--subsystem,console:4.0 -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
  -o build/THUNKTST.EXE test/thunktst.c -lkernel32 -luser32 -lgdi32
gcc -O1 -Wall -o build/z2hosttest src/hosttest.c src/z2core.c
ls -l build
