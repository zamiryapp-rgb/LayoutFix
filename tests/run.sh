#!/bin/bash
# Тести набору в емуляторі: потрібні wine64, Xvfb і mingw-w64.
cd "$(dirname "$0")/.." && ./build.sh test || exit 1
x86_64-w64-mingw32-g++-posix -std=c++17 -O1 -w -DUNICODE tests/typing_test.cpp -static -o typing_test.exe || exit 1
P=$(mktemp -d); (Xvfb :77 -screen 0 1024x768x24 >/dev/null 2>&1 &); sleep 1
W="env -i PATH=/usr/bin:/bin HOME=$P WINEDEBUG=-all WINEPREFIX=$P/wine DISPLAY=:77 WINEDLLOVERRIDES=mscoree,mshtml="
timeout 200 $W wineboot -i
OK=0
for ini in "" "UndoKey=337"; do   # 337 = Ctrl+Q
    T=$(mktemp -d); cp lftest.exe "$T"; printf '[LayoutFix]\r\nRussian=1\r\nTypos=1\r\nWelcomed=1\r\n%s\r\n' "$ini" > "$T/settings.ini"
    (cd "$T" && exec $W wine lftest.exe) & sleep 20   # значок у треї спершу забирає фокус
    timeout 500 $W wine typing_test.exe ${ini:+ctrl} | tee typing_test.log
    $W wineserver -k; sleep 1
    grep -q '^BAD=0' typing_test.log || OK=1
done
exit $OK
