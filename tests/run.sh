#!/bin/bash
# Тести набору в емуляторі: потрібні wine64, Xvfb і mingw-w64.
cd "$(dirname "$0")/.." && ./build.sh test || exit 1
x86_64-w64-mingw32-g++-posix -std=c++17 -O1 -w -DUNICODE tests/typing_test.cpp -static -o typing_test.exe || exit 1
P=$(mktemp -d); (Xvfb :77 -screen 0 1024x768x24 >/dev/null 2>&1 &); sleep 1
W="env -i PATH=/usr/bin:/bin HOME=$P WINEDEBUG=-all WINEPREFIX=$P/wine DISPLAY=:77 WINEDLLOVERRIDES=mscoree,mshtml="
timeout 200 $W wineboot -i
$W wine lftest.exe & sleep 20   # значок у треї спершу забирає фокус
timeout 400 $W wine typing_test.exe | tee typing_test.log
$W wineserver -k
grep -q '^BAD=0' typing_test.log
