#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of the ESP32-S31 board code and the math API. Needs g++ and Python 3.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out="$root/out/s31-tests"
mkdir -p "$out"
g++ -std=gnu++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined \
    -DARDUINO=10607 -DARDUINO_USB_MODE=1 -DARDUINO_USB_CDC_ON_BOOT=1 \
    -DNUMOS_BOARD_CALC_S31=1 \
    -I "$here/fakes" -I "$root/src" \
    "$here/board_test.cpp" \
    "$root/src/board/s31/Ili8961Panel.cpp" \
    "$root/src/board/s31/PowerManager.cpp" \
    "$root/src/board/s31/Tca8418.cpp" \
    "$root/src/drivers/Keyboard.cpp" \
    "$root/src/input/KeySemanticResolver.cpp" \
    "$root/src/input/KeyboardManager.cpp" \
    "$root/src/input/ProductionKeypadScanner.cpp" \
    -o "$out/board_test"
"$out/board_test" "$here/keys-9x6.csv"

g++ -std=gnu++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I "$here/fakes" -I "$root/src" \
    "$here/math_test.cpp" \
    "$root/src/apps/StatsEngine.cpp" \
    "$root/src/math/MathAnalysis.cpp" \
    -o "$out/math_test"
"$out/math_test"

python3 "$here/api_deps.py"

g++ -std=gnu++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DNUMOS_MATH_AST_TEST_ALLOCATOR -I "$here/fakes" -I "$root/src" \
    "$here/api_test.cpp" \
    "$root/src/math/api/MathApi.cpp" \
    "$root/src/math/api/NodeShape.cpp" \
    "$root/src/math/api/NumberBounds.cpp" \
    "$root/src/math/service/MathService.cpp" \
    "$root/src/math/MathAST.cpp" \
    "$root"/src/math/font/*.cpp \
    -pthread -o "$out/api_test"
"$out/api_test"
