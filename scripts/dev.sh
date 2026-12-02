#!/usr/bin/env bash
# Development loop: build, run unit tests, then the end-to-end test against a
# real Godot. Set XO_GODOT to the Godot 4.4+ executable to test with.
#
#   XO_GODOT=/Applications/Godot-47.app/Contents/MacOS/Godot scripts/dev.sh
#   XO_TEST_WINDOWED=1 scripts/dev.sh      # use a windowed editor
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD_DIR="${XO_BUILD_DIR:-build}"
CONFIG="${CMAKE_BUILD_TYPE:-Debug}"
# On Windows, python3 can be the Microsoft Store stub; use python there.
PYTHON=python3
if ! python3 -c "" 2>/dev/null; then
    PYTHON=python
fi
scripts/bootstrap.sh
# The generated protocol and catalog files are committed. Check them when PyYAML is here.
if "$PYTHON" -c "import yaml" 2>/dev/null; then
    "$PYTHON" tools/gen_protocol.py --check
    "$PYTHON" tools/gen_catalog.py --check
fi
cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$CONFIG" >/dev/null
cmake --build "$BUILD_DIR" --config "$CONFIG" -j "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 8)"
# A multi-config generator (Visual Studio on Windows) puts the programs in $CONFIG/.
UNIT_TESTS="$BUILD_DIR/xo_unit_tests"
if [ -d "$BUILD_DIR/$CONFIG" ] && [ ! -e "$UNIT_TESTS" ] && [ ! -e "$UNIT_TESTS.exe" ]; then
    UNIT_TESTS="$BUILD_DIR/$CONFIG/xo_unit_tests"
fi
"$UNIT_TESTS"
# test_basic.py first, then every other group. XO_TESTS="scene node" picks some.
status=0
for t in basic ${XO_TESTS:-$(ls tests/integration/test_*.py | sed 's|.*/test_||; s|\.py$||' | grep -v '^basic$')}; do
    echo "== test_$t"
    XO_BUILD_DIR="$BUILD_DIR" "$PYTHON" "tests/integration/test_$t.py" || status=1
done
exit $status
