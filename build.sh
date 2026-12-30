#!/bin/bash
# Збирання: потрібні лише g++-mingw-w64-x86-64 і binutils-mingw-w64-x86-64.
#   ./build.sh        робочий LayoutFix2.exe
#   ./build.sh test   ще й lftest.exe для runtest.sh
set -e
cd "$(dirname "$0")"
V=$(tr -d ' \r\n' < VERSION)
printf '#pragma once\n#define LF_VERSION "%s"\n#define LF_VERSION_W L"%s"\n#define LF_VERSION_RC %s,0\n' "$V" "$V" "${V//./,}" > version.h
x86_64-w64-mingw32-windres app.rc -O coff -o app.o
F="-O2 -std=c++17 -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE -municode -mwindows -static -s -Wall -include cmath -include algorithm"
L="app.o -limm32 -lsecur32 -lgdi32 -lshell32 -ladvapi32 -luser32 -lole32 -loleaut32 -luuid -lwinhttp -lbcrypt -lcomctl32"
x86_64-w64-mingw32-g++-posix $F main.cpp $L -o LayoutFix2.exe
if [ "$1" = test ]; then x86_64-w64-mingw32-g++-posix $F -DLF_TEST ${LF_URL:+-DLF_URL="L\"$LF_URL\""} main.cpp $L -o lftest.exe; fi
